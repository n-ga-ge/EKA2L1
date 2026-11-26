// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

// Counters of the browser build's diagnostics (GET /v1/web/diag, section
// "speed"): how busy the emulated processor is: the scheduler, the timers, the interpreter.
//
// They are plain atomics so the code that counts never waits: a core file adds
// to one in a single line inside `#if EKA2L1_PLATFORM(WEB)`, and the web
// frontend (web/src/diag_speed.cpp) reads them. Totals since the page loaded;
// the page works out rates from two readings.
namespace eka2l1::webdiag {
    /// The clock every time in this file is taken on, in microseconds. Never 0,
    /// which the "since" fields below use for "not now".
    ///
    /// In the browser it is the page's own clock, read directly: the standard
    /// library's clocks read it too, but through WASI's clock_time_get (a 64-bit
    /// integer made from a BigInt, the heap's views looked at again), which
    /// took 1 microsecond a reading in Chrome; and the calls are timed by it
    /// hundreds of thousands of times a second (8% of the work of a game that
    /// asks for the time that often).
    inline std::uint64_t speed_clock_us() {
#ifdef __EMSCRIPTEN__
        return static_cast<std::uint64_t>(emscripten_get_now() * 1000.0) + 1;
#else
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count()) + 1;
#endif
    }

    /// One batch of `readings` readings of speed_clock_us(): nanoseconds a reading.
    inline std::uint64_t speed_clock_batch_ns(const int readings) {
        std::uint64_t sink = 0;
        const auto from = std::chrono::steady_clock::now();
        for (int i = 0; i < readings; i++) {
            sink += speed_clock_us();
        }
        const auto to = std::chrono::steady_clock::now();
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(to - from).count();
        return static_cast<std::uint64_t>(ns > 0 ? ns : 0) / readings + (sink == 0 ? 1 : 0);
    }

    inline constexpr int SPEED_CLOCK_READINGS = 400;
    inline std::atomic<std::uint64_t> speed_clock_cost{ 0 };

    /// What one reading of speed_clock_us() costs, in nanoseconds: measured
    /// in batches long enough to see past a coarse clock, and the cheapest
    /// batch taken, since the thread can be stopped in any of them (one
    /// measurement in a single batch said 66 microseconds). First measured
    /// at the first use, and again from time to time by
    /// speed_clock_cost_again().
    inline std::uint64_t speed_clock_cost_ns() {
        const std::uint64_t known = speed_clock_cost.load(std::memory_order_relaxed);
        if (known) {
            return known;
        }
        std::uint64_t least = ~0ULL;
        for (int batch = 0; batch < 24; batch++) {
            least = (std::min)(least, speed_clock_batch_ns(SPEED_CLOCK_READINGS));
        }
        least = (std::max<std::uint64_t>)(least, 1);
        speed_clock_cost.store(least, std::memory_order_relaxed);
        return least;
    }

    /// One more batch, on the thread that runs the guest, and the cheaper of
    /// it and what was known kept. A browser reads its clock through
    /// JavaScript that it compiles only once it has run for a while, so the
    /// first measurement, made before that, said 1 microsecond a reading in
    /// Chrome where it later costs some 130 ns (the profile of a game that
    /// reads the clock 750,000 times a second), and the readings taken out of
    /// the calls' time then took all of it.
    inline void speed_clock_cost_again() {
        const std::uint64_t now = (std::max<std::uint64_t>)(speed_clock_batch_ns(SPEED_CLOCK_READINGS), 1);
        if (now < speed_clock_cost_ns()) {
            speed_clock_cost.store(now, std::memory_order_relaxed);
        }
    }

    /// A time that is running: the total of the stretches that ended, and the
    /// start of the one in progress. One thread writes, any thread reads.
    ///
    /// The total and the start belong together: a reader that took one before
    /// the end of a stretch and the other after it would count the stretch
    /// twice or not at all, and its readings could go backwards. So the writer
    /// makes `version` odd while it changes them, and a reader takes them
    /// again when the version moved under it. Neither ever waits for a lock.
    struct speed_stopwatch {
        std::atomic<std::uint32_t> version{ 0 };
        std::atomic<std::uint64_t> total_us{ 0 };
        std::atomic<std::uint64_t> since_us{ 0 };
        std::atomic<std::uint64_t> count{ 0 };

        void begin() {
            version.fetch_add(1);
            since_us.store(speed_clock_us());
            version.fetch_add(1);
        }

        void end() {
            const std::uint64_t since = since_us.load();

            if (since) {
                const std::uint64_t now = speed_clock_us();

                version.fetch_add(1);
                since_us.store(0);
                total_us.fetch_add(now > since ? now - since : 0);
                count.fetch_add(1);
                version.fetch_add(1);
            }
        }

        /// The total as of `now_us`, with the stretch in progress.
        std::uint64_t read(const std::uint64_t now_us) const {
            std::uint64_t total = 0;
            std::uint64_t since = 0;

            // A change takes the writer a few instructions, so the first try
            // nearly always holds. The tries are counted so that a writer the
            // host put to sleep in the middle cannot hold the reader up; what
            // was read last is then off by one stretch at most.
            for (int tries = 0; tries < 1000; tries++) {
                const std::uint32_t before = version.load();

                total = total_us.load();
                since = since_us.load();

                if (!(before & 1) && (version.load() == before)) {
                    break;
                }
            }

            return total + (((since != 0) && (now_us > since)) ? (now_us - since) : 0);
        }
    };

    /// Timers that fired later than this many microseconds are counted, one
    /// counter per step. A game at 20 frames a second has 50 ms per frame, so
    /// the steps run from "not noticeable" to "two frames".
    inline constexpr std::uint64_t SPEED_TIMER_LATE_STEPS_US[] = { 1000, 5000, 20000, 100000 };
    inline constexpr std::size_t SPEED_TIMER_LATE_STEP_COUNT = sizeof(SPEED_TIMER_LATE_STEPS_US) / sizeof(SPEED_TIMER_LATE_STEPS_US[0]);

    struct speed_counters {
        // The scheduler (kernel/src/scheduler.cpp): the time the emulated
        // processor had no thread to run and waited for one. With the
        // `cpu_load_save` setting off it never waits, and this stays 0.
        speed_stopwatch idle;

        // The emulator paused (system/src/epoc.cpp): the thread that runs the
        // guest stands still, which is neither work nor waiting for work.
        speed_stopwatch paused;

        // The interpreter (system/src/epoc.cpp): ARM instructions executed, and
        // the number of runs they were executed in (a run ends when the thread
        // waits, is switched away from, or has used its time slice).
        std::atomic<std::uint64_t> instructions{ 0 };
        std::atomic<std::uint64_t> slices{ 0 };

        // The interpreter's calls out to the emulator (cpu/src/dyncom/armstate.cpp):
        // system calls, hooks and exceptions, and the time until they came
        // back. That time is the emulator's own work for the guest (drawing,
        // files, waiting for the picture before to be shown), not the guest's
        // code; a call still under way is not in it yet.
        std::atomic<std::uint64_t> calls{ 0 };
        std::atomic<std::uint64_t> call_us{ 0 };
        // What of call_us is the clock's own: a timed call holds one reading
        // of the clock, about a microsecond on the web, more than many calls
        // take. Glimmerati makes a million system calls a second, and without
        // this they added up to more time than there was (`own` 1.37). The
        // report gives call_us less this (diag_speed.cpp).
        std::atomic<std::uint64_t> call_clock_ns{ 0 };

        // What the thread that runs the guest is doing at this moment, for a
        // sampler on another thread (POST /v1/debug/profile): inside the
        // interpreter's main loop, and inside one of its calls out. A sample
        // taken with the first set and the second clear saw guest code run.
        std::atomic<std::uint32_t> interpreting{ 0 };
        std::atomic<std::uint32_t> in_call{ 0 };

        // The timers (kernel/src/timing.cpp): events that came due, and how
        // long after their time the timer thread woke up for them.
        std::atomic<std::uint64_t> timers_fired{ 0 };
        std::atomic<std::uint64_t> timers_late_us{ 0 };
        std::atomic<std::uint64_t> timers_max_late_us{ 0 };
        std::atomic<std::uint64_t> timers_late_over[SPEED_TIMER_LATE_STEP_COUNT]{};

        // The interpreter's translation cache (cpu/src/dyncom): bytes in use
        // after the last run, blocks of guest code translated, the times it
        // filled up and was emptied, and the times it was emptied on request
        // (the guest's code changed, or the system was reset).
        std::atomic<std::uint64_t> cache_bytes{ 0 };
        std::atomic<std::uint64_t> cache_blocks{ 0 };
        std::atomic<std::uint64_t> cache_flushes{ 0 };
        std::atomic<std::uint64_t> cache_clears{ 0 };

        void ran(const std::uint32_t instruction_count) {
            instructions.fetch_add(instruction_count, std::memory_order_relaxed);
            slices.fetch_add(1, std::memory_order_relaxed);
        }

        void timer_fired(const std::uint64_t late_us) {
            timers_fired.fetch_add(1, std::memory_order_relaxed);
            timers_late_us.fetch_add(late_us, std::memory_order_relaxed);

            // Only the timer thread writes the maximum.
            if (late_us > timers_max_late_us.load(std::memory_order_relaxed)) {
                timers_max_late_us.store(late_us, std::memory_order_relaxed);
            }

            for (std::size_t i = 0; (i < SPEED_TIMER_LATE_STEP_COUNT) && (late_us > SPEED_TIMER_LATE_STEPS_US[i]); i++) {
                timers_late_over[i].fetch_add(1, std::memory_order_relaxed);
            }
        }
    };

    inline speed_counters speed;

    // Timing a system call costs two readings of the clock, which in a browser
    // are two calls out of the WebAssembly module: more than many system calls
    // take themselves. A game that asks for its thread's data on every access
    // to a global makes hundreds of thousands of such calls a second, and the
    // readings were a tenth of its time.
    //
    // So calls are told apart by their number. Every call of a kind is timed
    // until SPEED_CALL_LEARN of them were; if those took less than
    // SPEED_CALL_QUICK_US on average the kind is quick, and from then on one
    // call in SPEED_CALL_SAMPLE of it, picked at random, is timed and counted
    // that many times. A quick kind of which a timed call takes longer than
    // SPEED_CALL_SLOW_US (it waited for something) is learned again. Calls
    // that wait, where nearly all of the time is, are thus always timed, and
    // the count of calls stays exact.
    inline constexpr std::uint32_t SPEED_CALL_KINDS = 1024;
    inline constexpr std::uint32_t SPEED_CALL_LEARN = 256;
    inline constexpr std::uint32_t SPEED_CALL_SAMPLE = 32;
    inline constexpr std::uint64_t SPEED_CALL_QUICK_US = 2;
    inline constexpr std::uint64_t SPEED_CALL_SLOW_US = 200;
    inline constexpr std::uint32_t SPEED_CLOCK_AGAIN = 4096;

    /// What is known of the system calls of one number. Only the thread that
    /// runs the guest touches it.
    struct speed_call_kind {
        std::uint32_t timed = 0;
        std::uint32_t timed_us = 0;
        bool quick = false;
        // For telling which calls are made most: the last number that came
        // here, and how many calls did (kept when the kind is learned again).
        // Read by the diagnostics' thread, hence atomics (relaxed: only this
        // thread writes them).
        std::atomic<std::uint32_t> number{ 0 };
        std::atomic<std::uint64_t> count{ 0 };
    };

    struct speed_call_kinds {
        speed_call_kind kinds[SPEED_CALL_KINDS];
        std::uint32_t random = 0x9E3779B9U;
        std::uint32_t timed = 0; // calls timed, for measuring the clock again every SPEED_CLOCK_AGAIN of them

        /// All of the number counts: its upper bits tell the classes of
        /// calls apart, the lower ones the calls of a class.
        speed_call_kind &of(const std::uint32_t number) {
            return kinds[(number * 0x9E3779B1U) >> 22];
        }

        /// One time in `one_in` (a power of two).
        bool pick(const std::uint32_t one_in = SPEED_CALL_SAMPLE) {
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            return ((random >> 8) & (one_in - 1)) == 0;
        }
    };

    inline speed_call_kinds speed_calls;

    /// The same for the interpreter's hooks, told apart by the hooked address.
    /// A table of their own: a hook that is hit tens of thousands of times a
    /// second must not teach "quick" to the slot of a system call that waits.
    inline speed_call_kinds speed_hooks;


    /// Lives for one system call: see above. `in_call` is kept for every call.
    struct speed_system_call_scope {
        speed_call_kinds &kinds;
        speed_call_kind &kind;
        bool timed = false;
        bool sampled = false; // timed one time in SPEED_CALL_SAMPLE, and counted that many times
        std::uint64_t started_us = 0;

        explicit speed_system_call_scope(const std::uint32_t number, speed_call_kinds &table = speed_calls)
            : kinds(table)
            , kind(table.of(number)) {
            // The flag first: reading the clock takes long enough for a
            // sampler to see, and it is not the guest's code that runs then.
            // Only this thread writes the flag and the counts, so they are
            // loaded and stored, not added to under a lock.
            speed.in_call.store(speed.in_call.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            kind.number.store(number, std::memory_order_relaxed);
            kind.count.store(kind.count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            sampled = kind.quick;
            timed = !sampled || kinds.pick();

            if (timed) {
                started_us = speed_clock_us();
            }
        }

        speed_system_call_scope(const speed_system_call_scope &) = delete;
        speed_system_call_scope &operator=(const speed_system_call_scope &) = delete;

        ~speed_system_call_scope() {
            if (timed) {
                const std::uint64_t now = speed_clock_us();
                const std::uint64_t took = now > started_us ? now - started_us : 0;

                // A call of a quick kind stands for all those not timed,
                // unless it waited for something: that is one call's time,
                // and says nothing about how long the kind takes when it does
                // not wait, so the kind is learned again.
                const bool waited = took > SPEED_CALL_SLOW_US;
                const std::uint64_t counted = (sampled && !waited) ? took * SPEED_CALL_SAMPLE : took;

                speed.call_us.store(speed.call_us.load(std::memory_order_relaxed) + counted, std::memory_order_relaxed);
                const std::uint64_t clock_ns = speed_clock_cost_ns() * ((sampled && !waited) ? SPEED_CALL_SAMPLE : 1);
                speed.call_clock_ns.store(speed.call_clock_ns.load(std::memory_order_relaxed) + clock_ns, std::memory_order_relaxed);

                if (++kinds.timed % SPEED_CLOCK_AGAIN == 0) {
                    speed_clock_cost_again();
                }

                if (waited) {
                    kind.timed = 0;
                    kind.timed_us = 0;
                    kind.quick = false;
                } else if (!kind.quick) {
                    kind.timed++;
                    kind.timed_us += static_cast<std::uint32_t>(took);

                    if (kind.timed >= SPEED_CALL_LEARN) {
                        kind.quick = kind.timed_us < SPEED_CALL_QUICK_US * SPEED_CALL_LEARN;
                        kind.timed = 0;
                        kind.timed_us = 0;
                    }
                }
            }

            speed.calls.store(speed.calls.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            speed.in_call.store(speed.in_call.load(std::memory_order_relaxed) - 1, std::memory_order_relaxed);
        }
    };

    /// Lives for one call of the interpreter out to the emulator.
    struct speed_call_scope {
        std::uint64_t started_us = 0;

        speed_call_scope() {
            // The flag first: reading the clock takes long enough for a
            // sampler to see, and it is not the guest's code that runs then.
            speed.in_call.fetch_add(1, std::memory_order_relaxed);
            started_us = speed_clock_us();
        }

        speed_call_scope(const speed_call_scope &) = delete;
        speed_call_scope &operator=(const speed_call_scope &) = delete;

        ~speed_call_scope() {
            const std::uint64_t now = speed_clock_us();

            speed.call_us.fetch_add(now > started_us ? now - started_us : 0, std::memory_order_relaxed);
            speed.call_clock_ns.fetch_add(speed_clock_cost_ns(), std::memory_order_relaxed);
            speed.calls.fetch_add(1, std::memory_order_relaxed);
            speed.in_call.fetch_sub(1, std::memory_order_relaxed);
        }
    };
}
