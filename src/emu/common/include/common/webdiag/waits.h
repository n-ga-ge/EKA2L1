// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <common/webdiag/graphics.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

// The browser build's account of the time the thread that runs the guest
// spends waiting inside a frame without computing anything (GET and PATCH
// /v1/web/waits, answered by web/src/waits.cpp): a test instrument, like the
// slowdown switch. It says where the waits are, and its switches put each of
// the build's cures back to what it replaced, so that both can be measured
// in one session, a minute apart.
//
// Plain atomics, as in the other files here: a core file adds to one in a
// single line inside `#if EKA2L1_PLATFORM(WEB)` and nobody waits for a lock.
// Totals since the page loaded.
namespace eka2l1::webdiag {
    /// A number of waits and their time in microseconds.
    struct wait_tally {
        std::atomic<std::uint64_t> count{ 0 };
        std::atomic<std::uint64_t> us{ 0 };

        void add(const std::uint64_t microseconds) {
            count.fetch_add(1, std::memory_order_relaxed);
            us.fetch_add(microseconds, std::memory_order_relaxed);
        }

        /// A wait from `now` until `deadline`, both on one clock; none when
        /// the deadline has passed.
        void add_until(const std::uint64_t deadline, const std::uint64_t now) {
            add(deadline > now ? deadline - now : 0);
        }
    };

    /// The draw commands that return something, by what they return. The
    /// guest's thread stands still until the graphics thread has run one
    /// (drivers/src/itc.cpp).
    enum wait_command : std::size_t {
        wait_command_new_bitmap, ///< A bitmap to draw into: a window's, the screen's, a guest bitmap's copy.
        wait_command_new_texture,
        wait_command_new_buffer,
        wait_command_new_other, ///< A shader, a program, a vertex layout, a render or frame buffer.
        wait_command_read_bitmap, ///< The pixels of a bitmap, read back.
        wait_command_read_framebuffer,
        WAIT_COMMAND_COUNT
    };

    inline constexpr const char *WAIT_COMMAND_NAMES[WAIT_COMMAND_COUNT] = {
        "newBitmap", "newTexture", "newBuffer", "newOther", "readBitmap", "readFramebuffer"
    };

    struct wait_counters {
        // The switches. Each is on unless a test switches it off, and off
        // means the behaviour the cure replaced.
        //
        // `wake`: a command that returns something wakes the graphics thread
        // between two animation frames (ogl_graphics_driver, web only).
        // Without it the command is run at the next animation frame, up to
        // a sixtieth of a second later.
        std::atomic<bool> wake{ true };

        // `late`: only an update that is ahead of the emulated screen puts
        // its thread to sleep until the screen's next refresh (see the two
        // places below). Without it a window's update always does, and an
        // update of the frame buffer does when it comes between one and two
        // refreshes after the one before: upstream's rules.
        std::atomic<bool> late{ true };

        // `readback`: after the window server has composed the screen, the
        // screen is read back into the guest's frame buffer when it is at
        // the guest's own size (screen::sync_screen_buffer_data, which EKA1
        // guests get upstream). On the web it is at that size only while a
        // scaling filter is chosen, so what a game found in its frame buffer
        // depended on a display option, and the read, once a frame on the
        // timer thread with the kernel's lock held, was a wait of its own.
        // Off unless a test switches it on: the screen is not read back, as
        // it never was at the default display settings, with which every
        // game of the catalogue was tried.
        std::atomic<bool> readback{ false };

        // `due`: when the game's thread has nothing left to run it looks for
        // timer events that are due and runs them itself, before it waits to
        // be woken (kernel/src/scheduler.cpp). A wait of zero, which
        // Shadowkey asks for 80 times a second and Call of Duty 45 times,
        // otherwise takes two wake-ups of host threads: the timer thread's,
        // to find the event due at once, and this thread's in turn, about a
        // millisecond together on a busy machine. Threads that are ready
        // still run first, as before: only the idle wait is cut short.
        // `due_runs` counts the idle waits it was looked for at.
        std::atomic<bool> due{ true };
        std::atomic<std::uint64_t> due_runs{ 0 };

        // The commands the guest's thread waited for, by kind, and the time
        // from when each was in the queue until it had run. Then the same
        // for every other thread. The timer thread is the one that counts
        // there: it draws the windows onto the screen and, on EKA1, reads
        // the screen back into the guest's frame buffer, holding the
        // kernel's lock while it waits, so the guest's next system call
        // waits with it. (A screenshot for the page is in it too.)
        wait_tally commands[WAIT_COMMAND_COUNT];
        wait_tally commands_elsewhere[WAIT_COMMAND_COUNT];

        // The graphics thread's wake-ups: asked for (by a thread that waits
        // for a command, and by the graphics thread itself after a present,
        // for what is queued behind it), those the thread ran for (one run
        // answers every request made meanwhile), the command lists they
        // executed, and the runs that stopped before a list that presents,
        // which is left to the next animation frame.
        std::atomic<std::uint64_t> wakes_asked{ 0 };
        std::atomic<std::uint64_t> wake_runs{ 0 };
        std::atomic<std::uint64_t> wake_lists{ 0 };
        std::atomic<std::uint64_t> wake_stops{ 0 };

        // The two places where a thread that has drawn is put to sleep until
        // a refresh of the emulated screen: a screen update of a game that
        // draws into the frame buffer itself (dispatch/src/screen.cpp, by
        // screen::vsync), and an update of a window (canvas_base::
        // schedule_update). Counted are the sleeps and the time asked for.
        wait_tally screen_update;
        wait_tally window_update;
        // Updates of each kind in all, with those that did not sleep.
        std::atomic<std::uint64_t> screen_updates{ 0 };
        std::atomic<std::uint64_t> window_updates{ 0 };

        // Times the screen was not read back into the guest's frame buffer
        // because `readback` is off (the reads that were made are among
        // `commands_elsewhere`).
        std::atomic<std::uint64_t> readbacks_left_out{ 0 };

        // What the guest asks of the kernel's timers itself, for comparison:
        // User::After, and a timer object's After (the time until the
        // deadline the kernel worked out, which on EKA1 is the next tick of
        // a sixty-fourth of a second at the earliest). This is the game's
        // own pacing and no fault of the emulator.
        wait_tally after;
        wait_tally timer;

        /// One update of the screen or of a window, which asked its thread
        /// to sleep for `sleep_us` (0: it did not).
        static void updated(std::atomic<std::uint64_t> &updates, wait_tally &sleeps, const std::uint64_t sleep_us) {
            updates.fetch_add(1, std::memory_order_relaxed);

            if (sleep_us) {
                sleeps.add(sleep_us);
            }
        }
    };

    inline wait_counters waits;

    /// Times the wait for one command that returns something, from its
    /// making to its end: one line in drivers/src/itc.cpp. The guest's
    /// thread's waits also go to the diagnostics' total (graphics.h).
    struct command_wait {
        explicit command_wait(const wait_command kind)
            : kind_(kind)
            , started_(std::chrono::steady_clock::now()) {
        }

        ~command_wait() {
            const auto waited = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started_).count());

            if (guest_thread) {
                graphics.sync_wait_us.fetch_add(waited, std::memory_order_relaxed);
                waits.commands[kind_].add(waited);
            } else {
                waits.commands_elsewhere[kind_].add(waited);
            }
        }

        command_wait(const command_wait &) = delete;
        command_wait &operator=(const command_wait &) = delete;

    private:
        wait_command kind_;
        std::chrono::steady_clock::time_point started_;
    };
}
