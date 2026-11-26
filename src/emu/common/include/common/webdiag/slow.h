// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <common/webdiag/graphics.h>
#include <common/webdiag/speed.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

// The browser build's slowdown switch (GET and PATCH /v1/web/slow, answered
// by web/src/slow.cpp): a test instrument that makes the emulator behave as
// on a processor `factor` times slower. It is off unless a test switches it
// on, and nothing in the player's page does.
//
// How: a thread that does the emulator's work waits, after each stretch of
// work, (factor - 1) times as long as the stretch took. The time that passes
// for the guest is the wall clock's (the timers keep their pace), so the
// guest gets a factor'th of the work done per second of its own time, which
// is what a slower processor gives it.
//
// Three threads are stretched:
//
//   emulation  the thread that runs the guest: the interpreter and the
//              emulator's own work for the guest (system calls, the
//              scheduler). Nearly all of the cost, and exact: every
//              microsecond between two runs of the interpreter is either
//              idle (the scheduler waited for a thread to run), paused, a
//              wait for the graphics thread, or work, and the work is what
//              is stretched. The wait comes right after the run, before the
//              scheduler looks for the next thread, so that it is taken out
//              of the idle time that follows, as on a slow device: a game
//              that waits for its timer still meets it while the work fits.
//   graphics   the graphics thread, per command list it executes.
//   audio      the mixer thread, per wake-up.
//
// Not stretched: the timer thread (its callbacks are short), the browser's
// own work (the page's thread, compositing, the GPU, the audio worklet) and
// storage.
//
// What the diagnostics see (GET /v1/web/diag, "speed"): the added wait is
// not idle time, so the processor reads as busy as a slow one would. The
// part of the wait that stretches the emulator's own work is added to
// `callUs`, the rest falls to the guest's code, so both shares grow by the
// factor and the instructions per second of code fall by it.
namespace eka2l1::webdiag {
    /// One stretched thread. `on` and the counters are read by the frontend;
    /// `owed_us` belongs to the thread itself.
    struct slow_thread {
        /// How the thread waits: reading the clock in a loop, or asleep.
        /// The thread that runs the guest spins. A core whose thread sleeps
        /// most of the time is clocked down by the host and loses its
        /// caches, and the interpreter then runs slower between the waits
        /// than it does flat out (9% slower in Shadowkey at a factor of 4),
        /// which a slow device does not do to it.
        explicit slow_thread(const bool spins)
            : spins(spins) {
        }

        const bool spins;
        std::atomic<bool> on{ true };

        // Totals since the page loaded, counted only while the switch is on:
        // the work that was stretched, the waiting added for it, the waits.
        std::atomic<std::uint64_t> work_us{ 0 };
        std::atomic<std::uint64_t> wait_us{ 0 };
        std::atomic<std::uint64_t> waits{ 0 };

        // What the thread still has to wait. A wait is never exactly as long
        // as asked for (a sleep least of all), so what it really took is
        // taken off and the rest is carried: the sum comes out right. A wait
        // that overshot leaves a credit (a negative amount), with a limit.
        double owed_us = 0;

        /// The longest single wait. A stretch of work that is longer than
        /// this over (factor - 1) is not stretched in full: a loading screen
        /// should not hold a test up for minutes.
        static constexpr double LONGEST_WAIT_US = 5000000.0;
        /// Debts under this are carried to the next stretch: a sleep cannot
        /// be that short, and a spin is not worth starting for less.
        static constexpr double SHORTEST_SLEEP_US = 100.0;
        static constexpr double SHORTEST_SPIN_US = 20.0;
        static constexpr double LARGEST_CREDIT_US = 20000.0;

        /// A sleeping wait looks at the switch this often.
        static constexpr std::uint64_t LONGEST_SLEEP_US = 50000;

        /// The thread worked for `us` microseconds: wait for it. `factor` is
        /// in thousandths, `live` the switch it was read from. Returns when
        /// the wait is over, or as soon as the switch is set to something
        /// else: a wait under way must not outlast the factor it was for.
        void worked(const std::uint64_t us, const std::uint32_t factor, const std::atomic<std::uint32_t> &live) {
            work_us.fetch_add(us, std::memory_order_relaxed);
            owed_us = (std::min)(owed_us + (static_cast<double>(us) * (factor - 1000)) / 1000.0, LONGEST_WAIT_US);

            if (owed_us < (spins ? SHORTEST_SPIN_US : SHORTEST_SLEEP_US)) {
                return;
            }

            const std::uint64_t before = speed_clock_us();
            const std::uint64_t until = before + static_cast<std::uint64_t>(owed_us);
            std::uint64_t now = before;
            bool same = true;

            while ((now < until) && same) {
                if (!spins) {
                    std::this_thread::sleep_for(std::chrono::microseconds((std::min)(until - now, LONGEST_SLEEP_US)));
                }

                now = speed_clock_us();
                same = (live.load(std::memory_order_relaxed) == factor);
            }

            const std::uint64_t waited = now - before;

            // What is left of a wait that the switch ended is not owed.
            owed_us = same ? (std::max)(owed_us - static_cast<double>(waited), -LARGEST_CREDIT_US) : 0;
            wait_us.fetch_add(waited, std::memory_order_relaxed);
            waits.fetch_add(1, std::memory_order_relaxed);
        }
    };

    struct slow_switch {
        /// The factor in thousandths; 1000 is off.
        static constexpr std::uint32_t OFF = 1000;
        static constexpr std::uint32_t HIGHEST = 64000;
        std::atomic<std::uint32_t> factor{ OFF };

        slow_thread emulation{ true };
        slow_thread graphics{ false };
        slow_thread audio{ false };

        // Time the guest's thread waited for the frame before to be
        // presented (web/src/state.cpp), which is no work of its own. The
        // other two waits for the graphics thread are in graphics.h.
        std::atomic<std::uint64_t> guest_present_wait_us{ 0 };

        /// The factor for a thread, or 0 when it is not stretched now.
        std::uint32_t factor_for(const slow_thread &thread) const {
            const std::uint32_t now = factor.load(std::memory_order_relaxed);
            return ((now > OFF) && thread.on.load(std::memory_order_relaxed)) ? now : 0;
        }

        /// The interpreter has run (system::loop), on the thread that runs
        /// the guest. Everything since the last call that was not waiting is
        /// this thread's work, and is waited for here.
        void ran() {
            const std::uint32_t now_factor = factor_for(emulation);

            if (!now_factor) {
                // One load of an atomic per run of the interpreter is all
                // the switch costs while it is off.
                mark_.at_us = 0;
                emulation.owed_us = 0;
                return;
            }

            const mark now = read();

            if (mark_.at_us) {
                const std::uint64_t elapsed = since(now.at_us, mark_.at_us);
                const std::uint64_t waiting = since(now.graphics_us, mark_.graphics_us);
                const std::uint64_t standing = waiting + since(now.idle_us, mark_.idle_us) + since(now.paused_us, mark_.paused_us);
                const std::uint64_t work = since(elapsed, standing);

                // The emulator's own work in it: the calls out of the
                // interpreter, less the waits for the graphics thread, which
                // happen inside such calls. Its share of the wait is counted
                // as the emulator's own work too.
                const std::uint64_t own = (std::min)(since(since(now.call_us, mark_.call_us), waiting), work);
                speed.call_us.fetch_add((own * (now_factor - OFF)) / OFF, std::memory_order_relaxed);

                emulation.worked(work, now_factor, factor);
            }

            mark_ = read();
        }

        /// A stretch of work on another thread that began at `started`: wait
        /// for it. One line for the graphics thread and the mixer.
        void stretch(slow_thread &thread, const std::chrono::steady_clock::time_point started) {
            const std::uint32_t now_factor = factor_for(thread);

            if (!now_factor) {
                thread.owed_us = 0;
                return;
            }

            const auto took = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
            thread.worked(took > 0 ? static_cast<std::uint64_t>(took) : 0, now_factor, factor);
        }

    private:
        // The clock and the totals of everything that is not work, as the
        // guest's thread reads them between two runs.
        struct mark {
            std::uint64_t at_us = 0;
            std::uint64_t idle_us = 0;
            std::uint64_t paused_us = 0;
            std::uint64_t graphics_us = 0;
            std::uint64_t call_us = 0;
        };

        mark mark_;

        static std::uint64_t since(const std::uint64_t now, const std::uint64_t then) {
            return now > then ? now - then : 0;
        }

        mark read() const {
            mark now;
            now.at_us = speed_clock_us();
            // This thread is the one that idles, so no wait is in progress.
            now.idle_us = speed.idle.total_us.load(std::memory_order_relaxed);
            now.paused_us = speed.paused.read(now.at_us);
            now.graphics_us = webdiag::graphics.sync_wait_us.load(std::memory_order_relaxed)
                + webdiag::graphics.submit_wait_us.load(std::memory_order_relaxed) + guest_present_wait_us.load(std::memory_order_relaxed);
            now.call_us = speed.call_us.load(std::memory_order_relaxed);
            return now;
        }
    };

    inline slow_switch slow;
}
