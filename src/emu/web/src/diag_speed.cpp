// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The "speed" section of GET /v1/web/diag (web/diag.h): whether the emulated
// processor keeps up with the game. All times are microseconds and, like the
// counts, totals since the page loaded: the page takes two readings and works
// with the differences.
//
//   clockUs       when this reading was taken, on the clock the times below
//                 are measured with. The page divides by the difference of
//                 two of these, not by its own clock.
//   idleCounted   false when the `cpu_load_save` setting is off: the emulated
//                 processor then spins instead of waiting, and idleUs says
//                 nothing.
//   idleUs        the emulated processor had no thread to run and waited for
//                 one (a timer, a key press, the end of a wait for the screen).
//                 What is left of a stretch of time after idleUs and pausedUs
//                 is the time it was busy: running the guest's ARM code and
//                 the emulator's own work for it.
//   idles         the number of such waits.
//   pausedUs      the emulator was paused. Neither busy nor idle.
//   instructions  ARM instructions executed.
//   slices        runs of the interpreter they were executed in.
//   calls         times the interpreter called out to the emulator: system
//                 calls, hooks, exceptions.
//   callUs        time until those calls came back: the emulator's own work
//                 for the guest (drawing, files, waiting for the picture
//                 before to be shown). A call still under way is not in it.
//                 What is left of the busy time after callUs is the time the
//                 guest's own code was interpreted. The calls are timed by
//                 sample (common/webdiag/speed.h), and the readings of the
//                 clock they hold are taken out again; with the stand-ins'
//                 time, which counts here too.
//   clockNs       what one reading of that clock costs, in nanoseconds.
//   slowFactor    the slowdown switch (PATCH /v1/web/slow, a test
//                 instrument): 1 unless a test made the emulator behave as on
//                 a processor that many times slower. The waiting it adds is
//                 not idle time: its share for the emulator's own work is in
//                 callUs, the rest counts as the guest's code, so a report
//                 made under it reads as one from a slow device and says so.
//   timers        events of the emulator's timer thread that came due:
//                 `fired` of them, `lateUs` the sum of how long after their
//                 time the thread woke up for them, `maxLateUs` the longest
//                 (a pause holds the timers back, so this one can be the
//                 length of a pause), `lateOver` how many were later than 1,
//                 5, 20 and 100 ms. It is the lateness of the thread's
//                 wake-up, taken once for all the events that are due then:
//                 the time an event then spends behind the callbacks of the
//                 ones before it is the guest's own doing and is left out
//                 (counted in, a game on an idle machine had 3.6% of its
//                 timers more than 20 ms late). An event that was asked for
//                 with a time already past counts as late by that much.
//   recompiler    the ARM to WebAssembly recompiler: whether it is `on` and
//                 `available` in this browser, and its counters (web/recompiler.h).
//                 `instructions` of it are the guest instructions that ran as
//                 compiled code; the rest of `instructions` above was
//                 interpreted.
//   cache         the interpreter's translation cache: `bytes` in use of
//                 `sizeBytes`, `blocks` of guest code translated, `flushes`
//                 (emptied because it was full) and `clears` (emptied on
//                 request: the guest's code changed, as when a program or
//                 library is loaded, or the system was reset).
//
//   standins      host code that does the work of guest routines the
//                 interpreter would otherwise run instruction by instruction
//                 (cpu/dyncom/standin.h): `enabled` (the switch, PATCH
//                 /v1/debug/standins), the `calls` they did, the calls they
//                 `declined` (the guest's own code ran), and the guest
//                 `instructions` the calls they did stood in for. Those are
//                 part of `instructions` above; the page takes them off where
//                 it works out how fast the device interprets.
//
// And, when the emulator can be looked into (see system_access) and has a
// screen:
//
//   guestFps      screen updates the guest made in the last second it was
//                 counted in. It is counted only when an update arrives, so it
//                 goes stale when the guest stops drawing.
//   frameLimit    the most screen updates a second the emulator lets the guest
//                 make (GET /v1/session/frame-limit; 0 for no limit). A guest
//                 that draws faster is put to sleep, which shows as idle time.

#include <web/diag.h>

#include <algorithm>
#include <web/recompiler.h>
#include <web/state.h>

#include <common/webdiag/slow.h>
#include <common/webdiag/speed.h>
#include <cpu/dyncom/armstate.h>
#include <cpu/dyncom/standin.h>
#include <kernel/kernel.h>
#include <kernel/libmanager.h>
#include <services/window/screen.h>
#include <services/window/window.h>

namespace eka2l1::web {
    namespace {
        // The system calls made most since the start, by number (a kind
        // shared by two numbers shows the last one): which call to make
        // cheaper when `own` is large and `calls` many.
        control::json busiest_calls(emulator &state) {
            constexpr std::size_t SHOWN = 8;
            std::vector<std::pair<std::uint64_t, std::uint32_t>> seen;
            for (const webdiag::speed_call_kind &kind : webdiag::speed_calls.kinds) {
                const std::uint64_t count = kind.count.load(std::memory_order_relaxed);
                if (count) {
                    seen.emplace_back(count, kind.number.load(std::memory_order_relaxed));
                }
            }
            std::sort(seen.begin(), seen.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
            // Their names, when the emulator can be looked into: a number
            // means another call on another phone.
            const system_access access{ state };
            hle::lib_manager *libs = (access && access.sys->get_kernel_system()) ? access.sys->get_kernel_system()->get_lib_manager() : nullptr;

            control::json::array list;
            for (std::size_t i = 0; i < seen.size() && i < SHOWN; i++) {
                control::json::object call{ { "number", static_cast<double>(seen[i].second) }, { "count", static_cast<double>(seen[i].first) } };
                if (libs) {
                    const auto found = libs->svc_funcs_.find(seen[i].second);
                    if (found != libs->svc_funcs_.end()) {
                        call.emplace("name", found->second.name);
                    }
                }
                list.push_back(control::json(std::move(call)));
            }
            return control::json(std::move(list));
        }
    }

    control::json diag_speed(emulator &state) {
        const webdiag::speed_counters &counters = webdiag::speed;
        const std::uint64_t now = webdiag::speed_clock_us();

        const auto number = [](const std::atomic<std::uint64_t> &value) {
            return static_cast<double>(value.load(std::memory_order_relaxed));
        };

        control::json::object late_over;
        for (std::size_t i = 0; i < webdiag::SPEED_TIMER_LATE_STEP_COUNT; i++) {
            late_over.emplace(std::to_string(webdiag::SPEED_TIMER_LATE_STEPS_US[i] / 1000) + "ms",
                number(counters.timers_late_over[i]));
        }

        double standin_calls = 0;
        double standin_declined = 0;
        double standin_instructions = 0;
        for (std::size_t n = 0; n < arm::standin::count(); n++) {
            const arm::standin::counters &counted = arm::standin::counters_at(n);
            standin_calls += static_cast<double>(counted.calls.load());
            standin_declined += static_cast<double>(counted.declined.load());
            standin_instructions += static_cast<double>(counted.instructions.load());
        }

        control::json::object speed{
            { "clockUs", static_cast<double>(now) },
            { "idleCounted", state.conf.cpu_load_save },
            { "idleUs", static_cast<double>(counters.idle.read(now)) },
            { "idles", number(counters.idle.count) },
            { "pausedUs", static_cast<double>(counters.paused.read(now)) },
            { "instructions", number(counters.instructions) },
            { "slices", number(counters.slices) },
            { "calls", number(counters.calls) },
            // Less what reading the clock took (webdiag::speed::call_clock_ns).
            { "callUs", std::max(0.0, number(counters.call_us) - number(counters.call_clock_ns) / 1000.0) },
            { "clockNs", static_cast<double>(webdiag::speed_clock_cost_ns()) },
            { "busiestCalls", busiest_calls(state) },
            { "slowFactor", webdiag::slow.factor.load(std::memory_order_relaxed) / 1000.0 },
            { "timers", control::json({ { "fired", number(counters.timers_fired) },
                            { "lateUs", number(counters.timers_late_us) },
                            { "maxLateUs", number(counters.timers_max_late_us) },
                            { "lateOver", late_over } }) },
            { "recompiler", recompiler_state() },
            { "cache", control::json({ { "bytes", number(counters.cache_bytes) },
                           { "sizeBytes", static_cast<double>(TRANS_CACHE_SIZE) },
                           { "blocks", number(counters.cache_blocks) },
                           { "flushes", number(counters.cache_flushes) },
                           { "clears", number(counters.cache_clears) } }) },
            { "standins", control::json({ { "enabled", arm::standin::enabled() },
                              { "calls", standin_calls },
                              { "declined", standin_declined },
                              { "instructions", standin_instructions } }) },
        };

        // The screen belongs to the guest's window server. Its numbers are
        // plain fields the guest's thread writes; they are read as the desktop
        // frontend reads them for its status bar, without stopping the guest.
        if (const system_access access{ state }) {
            if (epoc::screen *scr = state.winserv ? state.winserv->get_screens() : nullptr) {
                speed.emplace("guestFps", static_cast<double>(scr->last_fps));
                // As GET /v1/session/frame-limit (control/src/native.cpp) gives it.
                speed.emplace("frameLimit", scr->refresh_rate > 60 ? 0 : static_cast<int>(scr->refresh_rate));
            }
        }

        return control::json(std::move(speed));
    }
}
