// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// GET and PATCH /v1/web/waits: the frame waits (web/waits.h), a test
// instrument. What is counted, and where, is in common/webdiag/waits.h; this
// file is the request.
//
//   PATCH { "wake": bool }   whether a draw command that returns something
//                            wakes the graphics thread between two animation
//                            frames (on), or is run at the next one (off)
//         { "late": bool }   whether only an update that is ahead of the
//                            emulated screen sleeps until its next refresh
//                            (on), or upstream's rules hold (off): every
//                            update of a window sleeps until the next
//                            refresh, and an update of the frame buffer does
//                            when it comes between one and two refreshes
//                            after the one before
//         { "readback": bool }  whether the screen is read back into the
//                            guest's frame buffer after the window server
//                            composed it, when it is at the guest's own size
//                            (on: upstream's behaviour; off, which is how it
//                            starts: never)
//         { "due": bool }    whether the game's thread, about to idle, runs
//                            the timer events that are due itself (on), or
//                            leaves every one to the timer thread (off)
//
// Both requests answer
//
//   wake, late, readback   the switches
//   commands       for each kind of command that returns something
//                  (newBitmap, newTexture, newBuffer, newOther, readBitmap,
//                  readFramebuffer): `count`, and `waitMs`, the time the
//                  guest's thread waited for them once they were in the
//                  queue. The sums are syncCommands and syncWaitMs of GET
//                  /v1/web/diag
//   wakes          `asked` (wake-ups asked of the graphics thread, by a
//                  thread that waits for a command and by the thread itself
//                  after a present), `runs` (times it ran for one), `lists`
//                  (command lists those runs executed), `stops` (runs that
//                  ended before a list that presents, which waits for the
//                  animation frame)
//   screenUpdate   screen updates of a game that draws into the frame buffer
//                  itself: `count`, those that put the thread to sleep
//                  (`sleeps`) and the time asked for (`sleepMs`)
//   windowUpdate   the same for updates of a window
//   readbacksLeftOut  times the screen was not read back because `readback`
//                  is off
//   after, timer   what the guest asked of the kernel's timers itself:
//                  User::After and a timer's After, `count` and the time
//                  until they were due (`ms`)
//
// The counters are totals since the page loaded. The request is answered on
// the dispatcher thread from atomics, like GET /v1/web/diag. A switch takes
// effect with the next command or frame.

#include <web/waits.h>

#include <common/webdiag/waits.h>

#include <atomic>
#include <string>
#include <vector>

namespace eka2l1::web {
    namespace {
        struct named_switch {
            const char *name;
            std::atomic<bool> &value;
        };

        const named_switch SWITCHES[] = {
            { "wake", webdiag::waits.wake },
            { "late", webdiag::waits.late },
            { "readback", webdiag::waits.readback },
            { "due", webdiag::waits.due },
        };

        double number(const std::atomic<std::uint64_t> &value) {
            return static_cast<double>(value.load(std::memory_order_relaxed));
        }

        control::json answer() {
            const webdiag::wait_counters &waits = webdiag::waits;
            control::json::object commands;

            control::json::object elsewhere;

            for (std::size_t i = 0; i < webdiag::WAIT_COMMAND_COUNT; i++) {
                commands.emplace(webdiag::WAIT_COMMAND_NAMES[i], control::json({
                    { "count", number(waits.commands[i].count) },
                    { "waitMs", number(waits.commands[i].us) / 1000.0 },
                }));
                elsewhere.emplace(webdiag::WAIT_COMMAND_NAMES[i], control::json({
                    { "count", number(waits.commands_elsewhere[i].count) },
                    { "waitMs", number(waits.commands_elsewhere[i].us) / 1000.0 },
                }));
            }

            const auto update = [](const std::atomic<std::uint64_t> &count, const webdiag::wait_tally &sleeps) {
                return control::json({
                    { "count", number(count) },
                    { "sleeps", number(sleeps.count) },
                    { "sleepMs", number(sleeps.us) / 1000.0 },
                });
            };

            const auto asked = [](const webdiag::wait_tally &tally) {
                return control::json({
                    { "count", number(tally.count) },
                    { "ms", number(tally.us) / 1000.0 },
                });
            };

            return control::json({
                { "wake", waits.wake.load(std::memory_order_relaxed) },
                { "late", waits.late.load(std::memory_order_relaxed) },
                { "readback", waits.readback.load(std::memory_order_relaxed) },
                { "due", waits.due.load(std::memory_order_relaxed) },
                { "dueRuns", number(waits.due_runs) },
                { "commands", control::json(std::move(commands)) },
                { "commandsElsewhere", control::json(std::move(elsewhere)) },
                { "wakes", control::json({
                    { "asked", number(waits.wakes_asked) },
                    { "runs", number(waits.wake_runs) },
                    { "lists", number(waits.wake_lists) },
                    { "stops", number(waits.wake_stops) },
                }) },
                { "screenUpdate", update(waits.screen_updates, waits.screen_update) },
                { "windowUpdate", update(waits.window_updates, waits.window_update) },
                { "readbacksLeftOut", number(waits.readbacks_left_out) },
                { "after", asked(waits.after) },
                { "timer", asked(waits.timer) },
            });
        }
    }

    bool waits_route(const control::request &req, control::response &res) {
        if (req.path != std::vector<std::string>{ "v1", "web", "waits" }) {
            return false;
        }

        if (req.method == "GET") {
            res = control::response::from_json(answer());
            return true;
        }

        if (req.method != "PATCH") {
            res = control::response::error(405, "method_not_allowed", "only GET and PATCH are supported");
            return true;
        }

        control::json body;
        try {
            body = req.data();
        } catch (const std::exception &) {
            res = control::response::error(400, "bad_request", "the body is not JSON");
            return true;
        }

        // Everything is checked before anything is changed.
        bool fine = body.is_object();

        if (fine) {
            for (const auto &[name, value] : body.members()) {
                bool known = false;
                for (const named_switch &entry : SWITCHES) {
                    known = known || (name == entry.name);
                }

                fine = fine && known && value.is_boolean();
            }
        }

        if (!fine) {
            res = control::response::error(400, "bad_request", "the body must be an object of booleans named wake, late, readback");
            return true;
        }

        for (const named_switch &entry : SWITCHES) {
            if (body.contains(entry.name)) {
                entry.value.store(body[entry.name].boolean(), std::memory_order_relaxed);
            }
        }

        res = control::response::from_json(answer());
        return true;
    }
}
