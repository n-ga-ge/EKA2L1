// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <common/webdiag/speed.h>

#include <array>
#include <atomic>
#include <cstdint>

// The browser is the host that rests. Anywhere else, and in the test of the
// rule (EKA2L1_SPIN_TEST), the clock and the sleep are the test's.
#if defined(__EMSCRIPTEN__) && !defined(EKA2L1_SPIN_TEST)
#define EKA2L1_SPIN_IN_BROWSER 1
#include <emscripten/emscripten.h>
#include <emscripten/threading.h>
#include <pthread.h>
#else
#define EKA2L1_SPIN_IN_BROWSER 0
#endif

// The browser build's rest for a guest thread that waits by reading the
// clock in a loop (GET and PATCH /v1/web/waits, "spin").
//
// Some games wait for their next frame like this:
//
//     do { now = time(); } while (now - last < period);
//
// with time() one of the kernel's clocks (the time of day, the tick count,
// the nanokernel's tick count, the fast counter). On a phone that keeps the
// processor busy and nothing else; here it kept one core of the visitor's
// machine at full load, millions of system calls a second, to learn nothing:
// the guest's clocks are made from the page's clock, which is in whole
// milliseconds, so between two of its steps every reading gives the same
// answer.
//
// The rest: when a thread is in a loop that does nothing but read a clock,
// and no other thread is ready to run, then nothing the guest can observe
// changes before the clock moves. The thread that runs the guest then sleeps
// until just before the clock's next step (or until anything else touches
// the kernel: a timer, a key, a request that is completed), and the guest
// thread goes on where it was, in its loop, in time to see the step as it
// happens. For the guest this is a processor that was taken from the thread
// and given back, which a phone's kernel does to it whenever something more
// urgent is ready; its clocks, its timers and their rounding are untouched.
//
// That a loop does nothing but read the clock is proven each time, not
// guessed. A loop can look like a wait from outside and still work: a
// virtual machine that reads the tick count every so many instructions of
// its bytecode (Worms World Party's does, every sixteenth branch) turns the
// same few machine instructions whether the bytecode waits or counts, and
// what it counts is in memory. So:
//
//   - Readings that could be a wait are found cheaply: the same thread asks
//     the same clock again and again and gets the same answer, makes no
//     system call in between other than a clock or one that only reads the
//     thread's own data (kernel/src/libmanager.cpp), and the time slice
//     before was nothing but such readings, at no more than SPIN_MAX_BETWEEN
//     instructions each.
//   - Then one turn of the loop is watched. The processor is stopped and
//     goes on interpreting, with every store looked at (arm::core::
//     watch_stores: no compiled code, no stand-ins). At the first reading the
//     whole state of the processor is kept: the sixteen registers, the
//     flags, the floating-point registers. The proof is done at a later
//     reading where that state is the same again, every word of
//     memory that was stored to in between holds what it held before (a
//     loop writes its stack and leaves it as it found it), the answer was
//     the same throughout, no other system call, hook or fault came, and
//     no other thread used the kernel. Then the machine is where it was,
//     with the same memory, and from the same state with the same answers
//     it can only go the same way round again: nothing is lost by not
//     letting it.
//   - A proof holds for one answer of the clock. When the clock moves the
//     state changes, and the next rest needs a new proof; so does one after
//     another thread used the kernel. A loop that fails (memory was left
//     changed, or the state did not come round within SPIN_PROOF_READINGS
//     readings) is not tried again for SPIN_RETRY_START_US of its clock,
//     twice as long each time, up to SPIN_RETRY_MOST_US.
//   - The page's clock must step in whole milliseconds, as every browser's
//     does; with any other step nothing rests.
//
// What the proof takes for granted: that nothing but the guest's own code
// and its system calls changes the guest's memory without the kernel's lock.
// (The clocks' own stores into the guest's memory, the time and its offset,
// are watched like the guest's: arm::core::note_store.)
//
// The step itself is found, not assumed: the moment a reading changes while
// the thread is spinning is the step, on the page's fine clock, and the next
// ones follow it a millisecond apart. The thread is woken SPIN_GUARD_* before
// the next step and spins up to it for real, so the guest sees the step when
// it happens and not when the host's scheduler got round to it; a wake that
// came too late widens the guard. And a host that does not wake a thread
// when asked (a coarse system timer, a machine with no core to spare) is
// found out by the rests that ran past their step: after a few of them
// nothing rests for a while (SPIN_DISTRUST_*), longer every time.
//
// Plain atomics where another thread reads or writes; the rest belongs to
// the thread that runs the guest.
namespace eka2l1::webdiag {
    /// The clocks a guest can read, by how their answers are counted.
    enum spin_clock : std::uint32_t {
        spin_clock_time, ///< The time of day, in microseconds.
        spin_clock_tick, ///< The tick count, sixty-four a second.
        spin_clock_ntick, ///< The nanokernel's tick count.
        spin_clock_fast, ///< The fast counter.
        spin_clock_none, ///< No clock at all: a round through the active scheduler that takes a request it completed itself.
        SPIN_CLOCK_COUNT
    };

    inline constexpr const char *SPIN_CLOCK_NAMES[SPIN_CLOCK_COUNT] = { "time", "tick", "ntick", "fast", "none" };

    /// Other things a loop can ask that change with time, each with one
    /// answer the loop has seen last.
    enum spin_side : std::uint32_t {
        spin_side_inactivity, ///< The seconds since the user last did something.
        SPIN_SIDE_COUNT
    };

    /// Readings with the same answer before a loop is looked at.
    inline constexpr std::uint32_t SPIN_SAME = 4;
    /// Instructions the guest may run for each reading of a loop, counted
    /// over a time slice, and what a slice may run before its first and
    /// after its last one. The loops that wait run 60 to 960. More lets
    /// proofs begin in a game's work, where some read the time every few
    /// thousand instructions (Open C games, 5 December 2026: at 4,000 Metal
    /// Gear Solid Mobile, Resident Evil: Degeneration and The Sims 3 lost
    /// most of their rests): those proofs fail, and after a failure no loop
    /// of the thread is tried for a while, the one that waits included.
    inline constexpr std::uint64_t SPIN_MAX_BETWEEN = 1000;
    inline constexpr std::uint64_t SPIN_SLICE_SLACK = 1000;
    /// A proof is given up when the processor's state has not come round
    /// after this many readings, or this many time slices.
    inline constexpr std::uint32_t SPIN_PROOF_READINGS = 64;
    inline constexpr std::uint32_t SPIN_PROOF_SLICES = 4;
    /// A round through the active scheduler marks the turns of a loop only
    /// when this many of them went by without a reading of a clock: a loop
    /// that reads one is marked by its readings.
    inline constexpr std::uint32_t SPIN_ROUNDS_WITHOUT_CLOCK = 8;
    /// The longest rest of a loop that reads no clock, in milliseconds: it
    /// ends when another thread uses the kernel, and is looked at again
    /// this often all the same.
    inline constexpr double SPIN_IDLE_MOST_MS = 50.0;
    /// How long, on the loop's own clock, a loop that failed its proof is
    /// left alone: at first, and at most.
    inline constexpr std::uint64_t SPIN_RETRY_START_US = 50000;
    inline constexpr std::uint64_t SPIN_RETRY_MOST_US = 2000000;
    /// The page's clock steps this far at a time, or nothing rests.
    inline constexpr std::uint64_t SPIN_STEP_US = 1000;
    /// How long before a step the thread is woken: where it starts, how far
    /// a late wake can widen it and how far quiet steps narrow it again.
    inline constexpr double SPIN_GUARD_START_MS = 0.2;
    inline constexpr double SPIN_GUARD_MOST_MS = 0.6;
    inline constexpr double SPIN_GUARD_LEAST_MS = 0.1;
    /// A rest shorter than this is not worth a sleep.
    inline constexpr double SPIN_REST_LEAST_MS = 0.15;
    /// A step seen longer ago than this says nothing about the next one.
    inline constexpr double SPIN_STEP_KNOWN_MS = 200.0;
    /// Rests are judged SPIN_JUDGED at a time. When this many of them ended
    /// after their step, or this many ran this far past it, or one ran very
    /// far past it, nothing rests for SPIN_DISTRUST_START_MS, twice as long
    /// the next time, up to SPIN_DISTRUST_MOST_MS; a clean lot starts over.
    inline constexpr std::uint32_t SPIN_JUDGED = 64;
    inline constexpr std::uint32_t SPIN_LATE_MOST = 8;
    inline constexpr std::uint32_t SPIN_OVER_MOST = 3;
    inline constexpr double SPIN_OVER_MS = 0.5;
    inline constexpr double SPIN_OVER_ONCE_MS = 2.0;
    inline constexpr double SPIN_DISTRUST_START_MS = 1000.0;
    inline constexpr double SPIN_DISTRUST_MOST_MS = 30000.0;

    /// Why a rest ended.
    enum spin_end : std::uint32_t {
        spin_end_time, ///< It was time: the clock's step was near.
        spin_end_touched, ///< Another thread used the kernel.
        spin_end_skipped, ///< Another thread had used it before the sleep began.
        SPIN_END_COUNT
    };

    inline constexpr const char *SPIN_END_NAMES[SPIN_END_COUNT] = { "time", "touched", "skipped" };

    /// Why a proof was not completed.
    enum spin_fail : std::uint32_t {
        spin_fail_stored, ///< The processor's state came round, the memory never did: the loop works.
        spin_fail_no_return, ///< The processor's state did not come round: it counts, or the loop is long.
        spin_fail_touched, ///< Another thread used the kernel meanwhile.
        spin_fail_moved, ///< The clock moved meanwhile.
        spin_fail_left, ///< Another call, another thread or another clock: the loop was left.
        SPIN_FAIL_COUNT
    };

    inline constexpr const char *SPIN_FAIL_NAMES[SPIN_FAIL_COUNT] = { "stored", "noReturn", "touched", "clockMoved", "leftLoop" };

    /// What made a proof fail as `left`, where it was no system call with a
    /// number of its own (numbers of system calls stay below these).
    inline constexpr std::uint32_t SPIN_LEFT_BY_UNNAMED = 0xF0000000; ///< Not said.
    inline constexpr std::uint32_t SPIN_LEFT_BY_EXCEPTION = 0xF1000000; ///< An exception of the processor; its kind in the low bits.
    inline constexpr std::uint32_t SPIN_LEFT_BY_HOOK = 0xF2000000; ///< A hook on the guest's code.
    inline constexpr std::uint32_t SPIN_LEFT_BY_WAIT = 0xF3000000; ///< The thread waited for a request and none was there.
    inline constexpr std::uint32_t SPIN_LEFT_BY_OTHERS_REQUEST = 0xF4000000; ///< It completed a request of another thread.
    inline constexpr std::uint32_t SPIN_LEFT_BY_SLICE = 0xF5000000; ///< A time slice with more in it than readings.
    inline constexpr std::uint32_t SPIN_LEFT_BY_READER = 0xF6000000; ///< Another thread or another clock read.

    /// The whole state of the guest's processor, as a context switch keeps
    /// it: the registers with the program counter, the flags, the
    /// floating-point registers and their status, the thread's own word.
    struct spin_context {
        std::array<std::uint32_t, 16> registers{};
        std::uint32_t flags = 0;
        std::array<std::uint32_t, 64> floating{};
        std::uint32_t floating_status = 0;
        std::uint32_t thread_word = 0;
        /// And what the kernel keeps for the thread that the calls allowed
        /// in a loop can change: the requests completed and not yet taken,
        /// and its newest trap frame.
        std::array<std::uint32_t, 2> kernel{};

        bool operator==(const spin_context &other) const {
            return (registers == other.registers) && (flags == other.flags) && (floating == other.floating)
                && (floating_status == other.floating_status) && (thread_word == other.thread_word) && (kernel == other.kernel);
        }

        /// Where this state first differs from `other`: 0 to 15 a register,
        /// 16 the flags, 17 to 80 a floating-point register, 81 their
        /// status, 82 the thread's word, 83 the requests not yet taken, 84
        /// the trap frame; with what each holds there.
        std::uint32_t first_difference(const spin_context &other, std::uint32_t &here, std::uint32_t &there) const {
            for (std::uint32_t i = 0; i < 16; i++) {
                if (registers[i] != other.registers[i]) {
                    here = registers[i];
                    there = other.registers[i];
                    return i;
                }
            }
            if (flags != other.flags) {
                here = flags;
                there = other.flags;
                return 16;
            }
            for (std::uint32_t i = 0; i < 64; i++) {
                if (floating[i] != other.floating[i]) {
                    here = floating[i];
                    there = other.floating[i];
                    return 17 + i;
                }
            }
            if (floating_status != other.floating_status) {
                here = floating_status;
                there = other.floating_status;
                return 81;
            }
            if (thread_word != other.thread_word) {
                here = thread_word;
                there = other.thread_word;
                return 82;
            }
            const std::uint32_t which = (kernel[0] != other.kernel[0]) ? 0 : 1;
            here = kernel[which];
            there = other.kernel[which];
            return 83 + which;
        }
    };

    /// What the kernel does after a reading.
    enum spin_step : std::uint32_t {
        spin_step_none,
        spin_step_prove, ///< Look whether the thread is alone, then proof_asked(), and stop the processor.
        spin_step_rest, ///< Proven: look whether it is alone and how far the clock has to go, plan(), ask(), stop.
        spin_step_stop ///< A proof ended without a rest: stop the processor, so that it stops watching.
    };

    struct spin_state {
        // The switch: off means the loops spin as they always did.
        std::atomic<bool> on{ true };

        // What other threads read (the report) or write (the wake).
        std::atomic<std::uint64_t> rests{ 0 };
        std::atomic<std::uint64_t> rested_us{ 0 };
        std::atomic<std::uint64_t> ended[SPIN_END_COUNT]{};
        std::atomic<std::uint64_t> late{ 0 }; ///< Rests after which the step had already come.
        std::atomic<std::uint64_t> late_us_most{ 0 }; ///< The longest a rest ran past its step.
        std::atomic<std::uint64_t> distrusts{ 0 }; ///< Times the host's wakes were found too late to rest by.
        std::atomic<bool> distrusted{ false }; ///< ... and nothing rests for that reason now.
        std::atomic<std::uint64_t> steps_seen{ 0 }; ///< Steps of the clock seen as they happened.
        std::atomic<std::uint64_t> spun_us[SPIN_CLOCK_COUNT]{}; ///< The guest's time that went into loops, by clock.
        std::atomic<std::uint64_t> readings[SPIN_CLOCK_COUNT]{}; ///< Readings that could be a turn of a waiting loop.
        // Why the others could not: another call came in between, the slice
        // before was not all readings, another thread or clock. And the
        // slices that were all readings, with what they ran.
        std::atomic<std::uint64_t> not_quiet{ 0 };
        std::atomic<std::uint64_t> not_tight{ 0 };
        std::atomic<std::uint64_t> not_same{ 0 };
        std::atomic<std::uint64_t> reading_slices{ 0 };
        std::atomic<std::uint64_t> reading_slice_readings{ 0 };
        std::atomic<std::uint64_t> reading_slice_instructions{ 0 };
        // The proofs: begun, completed, and not completed by reason.
        std::atomic<std::uint64_t> proofs{ 0 };
        std::atomic<std::uint64_t> proven_count{ 0 };
        std::atomic<std::uint64_t> failed[SPIN_FAIL_COUNT]{};
        std::atomic<std::uint64_t> proof_readings_sum{ 0 }; ///< Readings the completed proofs took.
        // The last proof that failed because memory was left changed: the
        // first changed word (0: not known which), what it held and holds,
        // and where the loop reads its clock from (the return address).
        std::atomic<std::uint32_t> stored_address{ 0 };
        std::atomic<std::uint32_t> stored_was{ 0 };
        std::atomic<std::uint32_t> stored_now{ 0 };
        std::atomic<std::uint32_t> stored_reader{ 0 };
        /// What ended the last proof that failed as `left`: a system call's
        /// number, or one of SPIN_LEFT_BY.
        std::atomic<std::uint32_t> left_by{ 0 };
        /// Of the last time slice of a proof that was more than readings:
        /// its instructions, and its readings (the top bit: another call).
        std::atomic<std::uint32_t> left_slice_instructions{ 0 };
        std::atomic<std::uint32_t> left_slice_readings{ 0 };
        // The last proof in which the processor's state did not come round:
        // at its last reading, where the state first differed from the one
        // kept (spin_context::first_difference), what it was and what the
        // kept one was, the readings and time slices the proof had taken,
        // and the caller of the clock.
        std::atomic<std::uint32_t> no_return_where{ 0 };
        std::atomic<std::uint32_t> no_return_now{ 0 };
        std::atomic<std::uint32_t> no_return_kept{ 0 };
        std::atomic<std::uint32_t> no_return_readings{ 0 };
        std::atomic<std::uint32_t> no_return_slices{ 0 };
        std::atomic<std::uint32_t> no_return_reader{ 0 };
        std::atomic<std::uint64_t> alone_no{ 0 }; ///< Proofs and rests not taken because another thread was ready.
        std::atomic<std::uint64_t> step_unknown{ 0 }; ///< Rests not taken because the clock's step was not known.
        std::atomic<std::uint32_t> guard_us{ static_cast<std::uint32_t>(SPIN_GUARD_START_MS * 1000.0) };
        std::atomic<bool> step_odd{ false }; ///< The page's clock did not step in whole milliseconds.

        // The rest that was asked for and not taken yet, and its waker.
        std::atomic<bool> pending{ false };
        std::atomic<bool> touched{ false };
        std::atomic<std::uint32_t> sleeping{ 0 };
        /// Another thread's use of the kernel matters now: a rest is asked
        /// for, a proof is under way, or one is relied on.
        std::atomic<bool> alert{ false };
#if EKA2L1_SPIN_IN_BROWSER
        std::atomic<pthread_t> owner{};
#endif

        // The rest belongs to the thread that runs the guest.
        bool other = true; ///< A call that is no clock came since the last reading.
        bool slice_other = false; ///< ... or since the time slice began.
        std::uint64_t slice_readings = 0; ///< Readings in the time slice under way.
        bool tight = false; ///< The time slice before was nothing but readings.
        bool apart = true; ///< Since the reading before, a time slice ended or the processor watched: the two are not a moment apart.

        const void *thread = nullptr;
        std::uint32_t clock = SPIN_CLOCK_COUNT;
        std::uint64_t answer = 0;
        std::uint64_t answer_us = 0; ///< The same in microseconds.
        std::uint32_t same = 0;
        bool in_loop = false; ///< A reading was made, and `thread`, `clock` and `answer` are its.

        // The proof. `watch`: asked for, the processor has yet to begin
        // watching its stores. `proving`: the state at the first watched
        // reading is kept, and the next readings are held against it.
        enum { phase_idle, phase_watch, phase_proving } phase = phase_idle;
        spin_context kept{};
        std::uint32_t proof_readings = 0;
        std::uint32_t proof_slices = 0;
        bool proof_stored = false; ///< The state came round in this proof with memory changed.
        std::uint32_t differs_where = 0; ///< At the proof's last reading whose state was another: where, and the two values.
        std::uint32_t differs_now = 0;
        std::uint32_t differs_kept = 0;
        bool proven = false; ///< For the answer the clock gives now, until another thread uses the kernel.
        std::uint64_t retry_from_us = 0; ///< On the loop's clock: no proof is begun before.
        std::uint64_t retry_us = SPIN_RETRY_START_US;

        double step_ms = 0.0; ///< A step of the page's clock seen as it happened, on the fine clock.
        bool step_known = false;
        double guard_ms = SPIN_GUARD_START_MS;
        bool woke = false; ///< A rest ended and no reading came since.
        bool woke_in_time = false; ///< ... and it ended because it was time.
        std::uint32_t hold = 0; ///< Readings to let pass before a rest is thought of again.
        double rest_until_ms = 0.0;
        double rest_step_ms = 0.0; ///< The step the rest under way ends before.
        bool rest_idle = false; ///< ... or it ends before no step: the loop reads no clock.

        std::uint64_t slice_carried = 0; ///< Instructions of slices before this one that were too short to hold a reading.
        std::uint32_t rounds_since_clock = SPIN_ROUNDS_WITHOUT_CLOCK; ///< Rounds through the active scheduler since a clock was read.
        std::uint64_t side_answers[SPIN_SIDE_COUNT]{}; ///< The last answer of each thing that changes with time.
        bool side_known[SPIN_SIDE_COUNT]{};
        /// A rest must be over before this (the kernel's time in
        /// microseconds; 0: no such moment): then an answer changes that the
        /// loop, or another thread, may ask for and no clock's step tells of.
        std::uint64_t rest_before_us = 0;

        std::uint32_t judged = 0; ///< Rests since the last judgement, those found late and those that overran.
        std::uint32_t judged_late = 0;
        std::uint32_t judged_over = 0;
        double distrust_until_ms = 0.0;
        double distrust_for_ms = SPIN_DISTRUST_START_MS;

        // The host's part: its fine clock, the sleep and the wake. Outside
        // the browser the clock and the sleep are a test's (the arcade
        // repository's tools/web/spinrule.cpp): it moves `test_now_ms`
        // itself, says how coarse the fine clock reads, by how much a sleep
        // overruns and after how long another thread touches the kernel.
#if EKA2L1_SPIN_IN_BROWSER
        static double fine_ms() {
            return emscripten_get_now();
        }

        void sleep_for(const double ms) {
            sleeping.store(1, std::memory_order_release);
            // Asked again after the flag is up: a wake that came between the
            // two would otherwise be slept through.
            if (!touched.load(std::memory_order_acquire)) {
                emscripten_futex_wait(&sleeping, 1, ms);
            }
            sleeping.store(0, std::memory_order_release);
        }

        void wake_sleeper() {
            if (sleeping.exchange(0, std::memory_order_acq_rel) == 1) {
                emscripten_futex_wake(&sleeping, 1);
            }
        }

        void own() {
            owner.store(pthread_self(), std::memory_order_relaxed);
        }

        bool mine() const {
            return pthread_equal(pthread_self(), owner.load(std::memory_order_relaxed));
        }
#else
        static inline double test_now_ms = 0.0;
        static inline double test_grain_ms = 0.0;
        static inline double test_overrun_ms = 0.0;
        static inline double test_touch_in_ms = -1.0;

        static double fine_ms() {
            if (test_grain_ms > 0.0) {
                return static_cast<double>(static_cast<std::uint64_t>(test_now_ms / test_grain_ms)) * test_grain_ms;
            }
            return test_now_ms;
        }

        void sleep_for(const double ms) {
            if ((test_touch_in_ms >= 0.0) && (test_touch_in_ms < ms)) {
                test_now_ms += test_touch_in_ms;
                touched.store(true, std::memory_order_release);
                return;
            }
            test_now_ms += ms + test_overrun_ms;
        }

        void wake_sleeper() {
        }

        void own() {
        }

        bool mine() const {
            return false;
        }
#endif

        void set_alert() {
            alert.store(pending.load(std::memory_order_relaxed) || (phase != phase_idle) || proven, std::memory_order_release);
        }

        /// A proof ends without being completed.
        void fail(const spin_fail why, const std::uint64_t now_us) {
            failed[why].store(failed[why].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            if (why == spin_fail_no_return) {
                no_return_where.store(differs_where, std::memory_order_relaxed);
                no_return_now.store(differs_now, std::memory_order_relaxed);
                no_return_kept.store(differs_kept, std::memory_order_relaxed);
                no_return_readings.store(proof_readings, std::memory_order_relaxed);
                no_return_slices.store(proof_slices, std::memory_order_relaxed);
                no_return_reader.store(kept.registers[14], std::memory_order_relaxed);
            }
            phase = phase_idle;
            proven = false;
            if ((why == spin_fail_stored) || (why == spin_fail_no_return)) {
                // The loop does more than wait: it is left alone for a while.
                retry_from_us = now_us + retry_us;
                retry_us = (retry_us * 2 > SPIN_RETRY_MOST_US) ? SPIN_RETRY_MOST_US : retry_us * 2;
            }
            same = 0;
            // After another thread's use of the kernel the next proof waits
            // a little: a thread that uses it all the time would have one
            // begun after the other.
            hold = (why == spin_fail_touched) ? 64 : 0;
            set_alert();
        }

        /// Whether the processor should be watching its stores now: asked
        /// after every time slice by the thread that runs the guest, which
        /// tells the processor.
        bool wants_watch() const {
            return phase != phase_idle;
        }

        /// Whether the loop looked at now reads no clock and goes round its
        /// active scheduler: then the calls of a round are allowed in it
        /// (spin_quiet in kernel/src/libmanager.cpp). In a loop on a clock
        /// they end it as any other call does.
        bool round_loop() const {
            return in_loop && (clock == spin_clock_none);
        }

        /// A system call that is no clock and tells the thread something, a
        /// hook or a fault. True when that ended a proof: the caller stops
        /// the processor if it can, so that it stops watching (it stops by
        /// the end of the time slice anyway).
        bool other_call(const std::uint32_t by = SPIN_LEFT_BY_UNNAMED) {
            other = true;
            slice_other = true;
            proven = false;
            if (phase != phase_idle) {
                left_by.store(by, std::memory_order_relaxed);
                fail(spin_fail_left, 0);
                return true;
            }
            return false;
        }

        /// A time slice of the thread `runner` ended after `instructions`:
        /// was it nothing but readings of a clock?
        void slice_ran(const std::uint64_t instructions, const void *runner = nullptr) {
            if ((slice_readings != 0) && !slice_other) {
                reading_slices.store(reading_slices.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                reading_slice_readings.store(reading_slice_readings.load(std::memory_order_relaxed) + slice_readings, std::memory_order_relaxed);
                reading_slice_instructions.store(reading_slice_instructions.load(std::memory_order_relaxed) + instructions, std::memory_order_relaxed);
            }
            if ((slice_readings == 0) && !slice_other && ((runner == nullptr) || (runner == thread))
                && (slice_carried + instructions <= SPIN_MAX_BETWEEN)) {
                // Too short a slice of the reading thread for one turn of a
                // loop, the rest of its time after the processor was
                // stopped for a proof for instance: it says nothing of the
                // loop. Its instructions count with the next slice's.
                slice_carried += instructions;
                apart = true;
                if ((phase != phase_idle) && (++proof_slices > SPIN_PROOF_SLICES)) {
                    fail(proof_stored ? spin_fail_stored : spin_fail_no_return, answer_us);
                }
                return;
            }
            tight = (slice_readings != 0) && !slice_other && (slice_carried + instructions <= slice_readings * SPIN_MAX_BETWEEN + SPIN_SLICE_SLACK);
            slice_carried = 0;
            if (!tight && (phase != phase_idle)) {
                // The proof ends at the next reading: what the slice was.
                left_slice_instructions.store(static_cast<std::uint32_t>(instructions), std::memory_order_relaxed);
                left_slice_readings.store(slice_readings | (slice_other ? 0x80000000U : 0), std::memory_order_relaxed);
            }
            slice_readings = 0;
            slice_other = false;
            apart = true;

            // A proof that goes on for slices is no proof of a short loop.
            if ((phase != phase_idle) && (++proof_slices > SPIN_PROOF_SLICES)) {
                fail(proof_stored ? spin_fail_stored : spin_fail_no_return, answer_us);
            }
        }

        /// One reading of a clock by `reader`: its answer and what one count
        /// of the answer is in microseconds. Three questions to the
        /// processor, asked only while a proof is under way: `watching()`,
        /// whether it looks at its stores now; `stored(again)`, whether
        /// memory it stored to holds something else than before, counted
        /// from when the watch began or this was last asked with `again`,
        /// and, given a place for three words, where: the first such
        /// address, what it held and holds; `state(context)`, its whole
        /// state.
        /// The answer says what the kernel does next (spin_step).
        /// `time_us` is the kernel's time, for a loop that reads no clock.
        template <typename W, typename S, typename C>
        spin_step reading(const spin_clock which, const void *reader, const std::uint64_t now_answer, const std::uint64_t unit_us, const std::uint64_t time_us,
            W &&watching, S &&stored, C &&state) {
            // A round through the active scheduler marks a turn only in a
            // loop that reads no clock; in one that does it is a call like
            // any other that is allowed there.
            if (which == spin_clock_none) {
                if (rounds_since_clock < SPIN_ROUNDS_WITHOUT_CLOCK) {
                    rounds_since_clock++;
                    return spin_step_none;
                }
            } else {
                rounds_since_clock = 0;
            }

            const bool could = in_loop && tight && !other && (reader == thread) && (which == clock);
            const bool was_quiet = in_loop && !other;
            const std::uint64_t before = answer;
            const std::uint64_t before_us = answer_us;
            // Whether the reading before was made a moment ago, at full
            // speed: only then does a changed answer say when the clock
            // stepped.
            const bool close = !apart && (phase == phase_idle);
            apart = (phase != phase_idle);

            slice_readings++;
            other = false;
            thread = reader;
            clock = which;
            answer = now_answer;
            answer_us = (which == spin_clock_none) ? time_us : (now_answer * unit_us);
            in_loop = true;

            if (!could) {
                std::atomic<std::uint64_t> &why = !was_quiet ? not_quiet : !tight ? not_tight : not_same;
                why.store(why.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                const bool proving_was = (phase != phase_idle);
                if (proving_was) {
                    left_by.store(!was_quiet ? SPIN_LEFT_BY_UNNAMED : !tight ? SPIN_LEFT_BY_SLICE : SPIN_LEFT_BY_READER, std::memory_order_relaxed);
                    fail(spin_fail_left, answer_us);
                }
                proven = false;
                same = 0;
                hold = 0;
                woke = false;
                set_alert();
                return proving_was ? spin_step_stop : spin_step_none;
            }

            readings[which].store(readings[which].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            if ((which == spin_clock_none) && (answer_us > before_us) && (answer_us - before_us <= 1000000)) {
                // No answer of a clock says how long such a loop went on:
                // the kernel's time from one round to the next does.
                spun_us[which].store(spun_us[which].load(std::memory_order_relaxed) + (answer_us - before_us), std::memory_order_relaxed);
            }

            if (now_answer != before) {
                // The clock moved: what was proven was proven for the answer
                // before.
                changed(which, (now_answer > before) ? (now_answer - before) * unit_us : 0, unit_us == 1, close);
                const bool proving_was = (phase != phase_idle);
                if (proving_was) {
                    fail(spin_fail_moved, answer_us);
                }
                proven = false;
                same = 0;
                hold = 0;
                set_alert();
                return proving_was ? spin_step_stop : spin_step_none;
            }

            woke = false;

            if (phase == phase_watch) {
                if (!watching()) {
                    // The processor has not come round to it yet.
                    return spin_step_none;
                }
                // The first watched reading: the state every later one is
                // held against. Under the kernel's lock, so no other thread
                // is in the middle of anything.
                state(kept);
                stored(true, nullptr);
                rest_before_us = 0;
                touched.store(false, std::memory_order_release);
                phase = phase_proving;
                proof_readings = 0;
                proof_stored = false;
                differs_where = differs_now = differs_kept = 0;
                return spin_step_none;
            }

            if (phase == phase_proving) {
                if (touched.load(std::memory_order_acquire)) {
                    fail(spin_fail_touched, answer_us);
                    return spin_step_stop;
                }
                proof_readings++;
                spin_context now_state;
                state(now_state);
                // The same state of the processor is not yet the same
                // machine: a loop may read the clock twice in a turn with
                // the same registers and another stack below them. The turn
                // is over when the memory is back as well.
                std::uint32_t where[3] = { 0, 0, 0 };
                const bool round = (now_state == kept);
                const bool back = round && !stored(false, where);
                if (round && !back) {
                    proof_stored = true;
                    stored_address.store(where[0], std::memory_order_relaxed);
                    stored_was.store(where[1], std::memory_order_relaxed);
                    stored_now.store(where[2], std::memory_order_relaxed);
                    stored_reader.store(kept.registers[14], std::memory_order_relaxed);
                }
                if (!round) {
                    std::uint32_t here = 0;
                    std::uint32_t there = 0;
                    differs_where = now_state.first_difference(kept, here, there);
                    differs_now = here;
                    differs_kept = there;
                }
                if (!back) {
                    if (proof_readings >= SPIN_PROOF_READINGS) {
                        fail(proof_stored ? spin_fail_stored : spin_fail_no_return, answer_us);
                        return spin_step_stop;
                    }
                    return spin_step_none;
                }

                // Where it was, with the memory it had: the loop only waits.
                phase = phase_idle;
                proven = true;
                retry_us = SPIN_RETRY_START_US;
                proven_count.store(proven_count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                proof_readings_sum.store(proof_readings_sum.load(std::memory_order_relaxed) + proof_readings, std::memory_order_relaxed);
                set_alert();
                return on.load(std::memory_order_relaxed) ? spin_step_rest : spin_step_stop;
            }

            if (++same < SPIN_SAME) {
                return spin_step_none;
            }

            if (hold) {
                hold--;
                return spin_step_none;
            }

            if (!on.load(std::memory_order_relaxed)) {
                return spin_step_none;
            }

            if (proven) {
                if (!touched.load(std::memory_order_acquire)) {
                    return spin_step_rest;
                }
                // Another thread used the kernel since: memory may not be
                // what it was.
                proven = false;
                set_alert();
            }

            if (answer_us < retry_from_us) {
                return spin_step_none;
            }

            // No proof for a rest that cannot be taken: the clock's step
            // must be known (the thread spins through the next one and
            // sees it), and the host trusted to wake the thread on time. A
            // loop that reads no clock waits for no step.
            if (which != spin_clock_none) {
                if (!step_known) {
                    step_unknown.store(step_unknown.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                    hold = 64;
                    return spin_step_none;
                }
                if (fine_ms() < distrust_until_ms) {
                    hold = 1024;
                    return spin_step_none;
                }
            }

            return spin_step_prove;
        }

        /// Something else that changes with time gave the thread `value`
        /// (spin_side). A new answer is a new input: nothing is proven for
        /// it. True when that ended a proof under way (the caller stops the
        /// processor).
        bool side(const spin_side which, const std::uint64_t value) {
            if (side_known[which] && (side_answers[which] == value)) {
                return false;
            }
            side_known[which] = true;
            side_answers[which] = value;
            proven = false;
            if (phase != phase_idle) {
                fail(spin_fail_moved, answer_us);
                return true;
            }
            set_alert();
            return false;
        }

        /// An answer that no clock's step tells of changes at `until_us` of
        /// the kernel's time: a rest ends before.
        void rest_before(const std::uint64_t until_us) {
            rest_before_us = until_us;
        }

        /// The thread is alone and its loop shall be proven: the caller
        /// stops the processor, which watches its stores from its next run.
        void proof_asked() {
            own();
            phase = phase_watch;
            proof_slices = 0;
            proofs.store(proofs.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            touched.store(false, std::memory_order_release);
            set_alert();
        }

        /// The thread is not alone: it spins on, and is not asked again for
        /// a while.
        void not_alone() {
            alone_no.store(alone_no.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            hold = 256;
        }

        /// Works out the rest for a thread that is alone, when the answer of
        /// its clock changes once the page's clock has gone `to_change_us`
        /// further (0: at its next step). False when there is none to take.
        /// (A loop on a clock that asks for the idle seconds is no loop to
        /// the rule: those calls end it, so nothing here waits for them.)
        bool plan(const std::uint64_t to_change_us) {
            rest_idle = false;
            if (!step_known) {
                step_unknown.store(step_unknown.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                hold = 64;
                return false;
            }

            const double now = fine_ms();
            if (now < distrust_until_ms) {
                hold = 1024;
                return false;
            }
            distrusted.store(false, std::memory_order_relaxed);
            if ((now < step_ms) || (now - step_ms > SPIN_STEP_KNOWN_MS)) {
                // Too long ago: spin through the next one to see it.
                step_known = false;
                return false;
            }

            // The page's clock steps at step_ms + n milliseconds. The answer
            // changes at the step that takes the clock `to_change_us` on.
            const double step = static_cast<double>(SPIN_STEP_US) / 1000.0;
            const double steps_since = static_cast<double>(static_cast<std::uint64_t>((now - step_ms) / step));
            const double next = step_ms + (steps_since + 1.0) * step;
            const std::uint64_t more = (to_change_us > SPIN_STEP_US) ? ((to_change_us - 1) / SPIN_STEP_US) : 0;
            const double at = next + static_cast<double>(more) * step;

            if (at - guard_ms - now < SPIN_REST_LEAST_MS) {
                // Nothing worth a sleep is left of this step.
                hold = ~0U;
                return false;
            }

            rest_until_ms = at - guard_ms;
            rest_step_ms = at;
            return true;
        }

        /// Works out the rest for a thread that is alone in a loop that reads
        /// no clock: until another thread uses the kernel, SPIN_IDLE_MOST_MS
        /// at a time.
        bool plan_idle(const std::uint64_t now_us) {
            double most = SPIN_IDLE_MOST_MS;
            if (rest_before_us) {
                if (rest_before_us <= now_us + 2 * SPIN_STEP_US) {
                    hold = 64;
                    return false;
                }
                const double left = static_cast<double>(rest_before_us - now_us - SPIN_STEP_US) / 1000.0;
                most = (left < most) ? left : most;
            }
            rest_idle = true;
            rest_until_ms = fine_ms() + most;
            rest_step_ms = rest_until_ms;
            return true;
        }

        /// The host woke the thread too late too often: no rests for a while.
        void distrust(const double now) {
            distrust_until_ms = now + distrust_for_ms;
            distrust_for_ms = (distrust_for_ms * 2.0 > SPIN_DISTRUST_MOST_MS) ? SPIN_DISTRUST_MOST_MS : distrust_for_ms * 2.0;
            distrusts.store(distrusts.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            distrusted.store(true, std::memory_order_relaxed);
            step_known = false;
            guard_ms = SPIN_GUARD_START_MS;
            judged = judged_late = judged_over = 0;
        }

        /// The answer of the loop's clock changed: time went into the loop,
        /// and, when the thread was spinning, the page's clock stepped now.
        /// `micro`: the answer counts the page's clock in microseconds.
        /// `close`: the reading before was made a moment ago.
        void changed(const spin_clock which, const std::uint64_t went_us, const bool micro, const bool close) {
            if (went_us <= 1000000) {
                spun_us[which].store(spun_us[which].load(std::memory_order_relaxed) + went_us, std::memory_order_relaxed);
            }

            if (micro && (went_us % SPIN_STEP_US != 0)) {
                // Not a step of the clock this was made for (the guest's
                // time was set, say): what was known of the steps is not.
                step_odd.store(true, std::memory_order_relaxed);
                step_known = false;
                woke = false;
                return;
            }

            if (woke) {
                // The first reading after a rest, and the step has come. A
                // rest that ran its time was too long, by how much nobody
                // knows: the guard widens.
                woke = false;
                if (woke_in_time) {
                    judged_late++;
                    late.store(late.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                    guard_ms = (guard_ms * 2.0 > SPIN_GUARD_MOST_MS) ? SPIN_GUARD_MOST_MS : guard_ms * 2.0;
                    guard_us.store(static_cast<std::uint32_t>(guard_ms * 1000.0), std::memory_order_relaxed);
                    if (guard_ms >= SPIN_GUARD_MOST_MS) {
                        step_known = false;
                    }
                }
                return;
            }

            if ((same != 0) && close) {
                // The reading before this one was made a moment ago and had
                // the old answer: the step is now.
                step_ms = fine_ms();
                step_known = true;
                steps_seen.store(steps_seen.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                if (guard_ms > SPIN_GUARD_LEAST_MS) {
                    guard_ms -= 0.001;
                    guard_us.store(static_cast<std::uint32_t>(guard_ms * 1000.0), std::memory_order_relaxed);
                }
            }
        }

        /// The thread is alone and shall rest: called with the kernel's lock
        /// held, by the thread that runs the guest, which then stops its
        /// processor and comes to rest() once the lock is released.
        void ask() {
            own();
            touched.store(false, std::memory_order_relaxed);
            pending.store(true, std::memory_order_release);
            set_alert();
        }

        /// A thread is about to release the kernel's lock while a rest is
        /// asked for or under way, or a proof is under way or relied on:
        /// when it is another thread than the guest's, whatever it did, the
        /// guest may go and look, and nothing is proven any more. Called
        /// before the lock is released, so that the guest's thread, which
        /// takes the lock for its next reading, cannot miss it.
        void touch() {
            if (!mine()) {
                wake();
            }
        }

        /// Ends a rest from any thread.
        void wake() {
            touched.store(true, std::memory_order_release);
            wake_sleeper();
        }

        /// The rest, taken by the thread that runs the guest with no lock
        /// held. Counted as time the processor waited (speed.idle).
        void rest() {
            if (!pending.load(std::memory_order_acquire)) {
                return;
            }

            const double from = fine_ms();
            const double left = rest_until_ms - from;
            spin_end why = spin_end_time;

            if (touched.load(std::memory_order_acquire)) {
                why = spin_end_skipped;
            } else if (left > 0.0) {
                speed.idle.begin();
                sleep_for(left);
                speed.idle.end();

                const double to = fine_ms();
                if (touched.load(std::memory_order_acquire)) {
                    why = spin_end_touched;
                }
                rests.fetch_add(1, std::memory_order_relaxed);
                rested_us.fetch_add(static_cast<std::uint64_t>((to > from ? to - from : 0.0) * 1000.0), std::memory_order_relaxed);

                // How the host kept the time: a rest that ended by itself
                // after its step held the guest up by that much.
                const double over_ms = ((why == spin_end_time) && !rest_idle) ? (to - rest_step_ms) : 0.0;
                if (over_ms > 0.0) {
                    const std::uint64_t over = static_cast<std::uint64_t>(over_ms * 1000.0);
                    if (over > late_us_most.load(std::memory_order_relaxed)) {
                        late_us_most.store(over, std::memory_order_relaxed);
                    }
                    if (over_ms > SPIN_OVER_MS) {
                        judged_over++;
                    }
                }
                if (rest_idle) {
                    // No step was waited for: the host is not judged.
                } else if ((over_ms > SPIN_OVER_ONCE_MS) || (judged_over >= SPIN_OVER_MOST) || (judged_late >= SPIN_LATE_MOST)) {
                    distrust(to);
                } else if (++judged >= SPIN_JUDGED) {
                    if (!judged_late && !judged_over) {
                        distrust_for_ms = SPIN_DISTRUST_START_MS;
                    }
                    judged = judged_late = judged_over = 0;
                }
            }

            // After a rest that ran its time the thread spins up to the
            // step; after one that was cut short it may rest again, and so
            // may a loop that waits for no step.
            woke = !rest_idle;
            woke_in_time = (why == spin_end_time);
            hold = rest_idle ? 0 : (woke_in_time ? ~0U : 32);
            ended[why].fetch_add(1, std::memory_order_relaxed);
            pending.store(false, std::memory_order_release);
            set_alert();
        }
    };

    inline spin_state spin;
}
