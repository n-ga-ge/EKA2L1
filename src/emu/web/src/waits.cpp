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
//         { "spin": bool }   whether a guest thread that only reads the
//                            clock in a loop rests until the clock moves
//                            (on), or spins as it always did (off);
//                            common/webdiag/spin.h has the rule
//
// Both requests answer
//
//   wake, late, readback, spin   the switches
//   spinning       the loops on the clock and the rests
//                  (common/webdiag/spin.h): `rests` and `restMs` (rests
//                  taken and their time, which is also in the idle time of
//                  GET /v1/web/diag), `ended` (why each ended: `time`, it
//                  was time; `touched`, another thread used the kernel
//                  meanwhile; `skipped`, one had before the sleep began),
//                  `late` (rests after which the clock had already stepped)
//                  and `lateMostMs` (the longest a rest ran past its step),
//                  `distrusts` (times the host woke the thread too late too
//                  often and the rests were given up for a while) and
//                  `distrusted` (now), `stepsSeen` (steps of the page's
//                  clock seen as they happened), `guardMs` (how long before
//                  a step a rest ends now), `proofs` (the proofs that a
//                  loop changes nothing: `begun`, `proven`, the `readings`
//                  the proven ones took, and those not completed by reason:
//                  `stored`, a store changed memory; `noReturn`, the
//                  processor's state did not come round; `touched`, another
//                  thread used the kernel; `clockMoved`; `leftLoop`, with
//                  `lastLeftBy`, what ended the last such proof: a system
//                  call's number, or from 0xF0000000 one of SPIN_LEFT_BY
//                  in webdiag/spin.h (an exception, a hook, a wait with no
//                  request there, another thread's request completed, a
//                  time slice with more in it than readings, and then
//                  `lastLeftSlice` has that slice's `instructions`,
//                  `readings` and whether it had an `otherCall`); and
//                  `lastStored`, of the last proof that failed as `stored`:
//                  the `address` of the first word left changed (0: not
//                  known), what it held (`was`) and holds (`now`), and the
//                  `reader`, the return address of the clock's caller; and
//                  `lastNoReturn`, of the last that failed as `noReturn`:
//                  at its last reading, `where` the state first differed
//                  from the one kept (0 to 15 a register, 16 the flags, 17
//                  to 80 a floating-point register, 81 their status, 82
//                  the thread's word, 83 the thread's completed requests
//                  not yet taken, 84 its newest trap frame), what was there
//                  `now` and what was
//                  `kept`, the `readings` and time `slices` it had taken,
//                  and the `reader`),
//                  `notAlone` and `stepUnknown` (proofs and rests not taken
//                  because another thread was ready, or the clock's step was
//                  not known), `oddStep` (the clock once moved by something
//                  else than whole milliseconds), `notLoop` (readings that
//                  could be no turn of a waiting loop, by reason:
//                  `otherCall` came in between, `sliceNotReadings`: the time
//                  slice before was not all readings, `otherThreadOrClock`),
//                  `readingSlices` (time slices with readings and no other
//                  call: `count`, their `readings` and `instructions`), and
//                  for each clock (`time`, `tick`, `ntick`, `fast`, and
//                  `none`: a loop through the active scheduler that reads
//                  no clock and is marked by its rounds) the
//                  `readings` that could be a turn of a waiting loop and the
//                  guest's time that went into such loops (`loopMs`)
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

#include <common/webdiag/spin.h>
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
            { "spin", webdiag::spin.on },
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

            const webdiag::spin_state &spin = webdiag::spin;
            control::json::object spin_ended;
            for (std::size_t i = 0; i < webdiag::SPIN_END_COUNT; i++) {
                spin_ended.emplace(webdiag::SPIN_END_NAMES[i], number(spin.ended[i]));
            }
            control::json::object spin_proofs{
                { "begun", number(spin.proofs) },
                { "proven", number(spin.proven_count) },
                { "readings", number(spin.proof_readings_sum) },
            };
            for (std::size_t i = 0; i < webdiag::SPIN_FAIL_COUNT; i++) {
                spin_proofs.emplace(webdiag::SPIN_FAIL_NAMES[i], number(spin.failed[i]));
            }
            spin_proofs.emplace("lastNoReturn", control::json({
                { "where", static_cast<double>(spin.no_return_where.load(std::memory_order_relaxed)) },
                { "now", static_cast<double>(spin.no_return_now.load(std::memory_order_relaxed)) },
                { "kept", static_cast<double>(spin.no_return_kept.load(std::memory_order_relaxed)) },
                { "readings", static_cast<double>(spin.no_return_readings.load(std::memory_order_relaxed)) },
                { "slices", static_cast<double>(spin.no_return_slices.load(std::memory_order_relaxed)) },
                { "reader", static_cast<double>(spin.no_return_reader.load(std::memory_order_relaxed)) },
            }));
            spin_proofs.emplace("lastLeftBy", static_cast<double>(spin.left_by.load(std::memory_order_relaxed)));
            spin_proofs.emplace("lastLeftSlice", control::json({
                { "instructions", static_cast<double>(spin.left_slice_instructions.load(std::memory_order_relaxed)) },
                { "readings", static_cast<double>(spin.left_slice_readings.load(std::memory_order_relaxed) & 0x7FFFFFFFU) },
                { "otherCall", (spin.left_slice_readings.load(std::memory_order_relaxed) & 0x80000000U) != 0 },
            }));
            spin_proofs.emplace("lastStored", control::json({
                { "address", static_cast<double>(spin.stored_address.load(std::memory_order_relaxed)) },
                { "was", static_cast<double>(spin.stored_was.load(std::memory_order_relaxed)) },
                { "now", static_cast<double>(spin.stored_now.load(std::memory_order_relaxed)) },
                { "reader", static_cast<double>(spin.stored_reader.load(std::memory_order_relaxed)) },
            }));
            control::json::object spin_clocks;
            for (std::size_t i = 0; i < webdiag::SPIN_CLOCK_COUNT; i++) {
                spin_clocks.emplace(webdiag::SPIN_CLOCK_NAMES[i], control::json({
                    { "readings", number(spin.readings[i]) },
                    { "loopMs", number(spin.spun_us[i]) / 1000.0 },
                }));
            }

            return control::json({
                { "wake", waits.wake.load(std::memory_order_relaxed) },
                { "late", waits.late.load(std::memory_order_relaxed) },
                { "readback", waits.readback.load(std::memory_order_relaxed) },
                { "spin", spin.on.load(std::memory_order_relaxed) },
                { "spinning", control::json({
                    { "rests", number(spin.rests) },
                    { "restMs", number(spin.rested_us) / 1000.0 },
                    { "ended", control::json(std::move(spin_ended)) },
                    { "late", number(spin.late) },
                    { "lateMostMs", number(spin.late_us_most) / 1000.0 },
                    { "distrusts", number(spin.distrusts) },
                    { "distrusted", spin.distrusted.load(std::memory_order_relaxed) },
                    { "stepsSeen", number(spin.steps_seen) },
                    { "guardMs", spin.guard_us.load(std::memory_order_relaxed) / 1000.0 },
                    { "proofs", control::json(std::move(spin_proofs)) },
                    { "notAlone", number(spin.alone_no) },
                    { "stepUnknown", number(spin.step_unknown) },
                    { "oddStep", spin.step_odd.load(std::memory_order_relaxed) },
                    { "notLoop", control::json({
                        { "otherCall", number(spin.not_quiet) },
                        { "sliceNotReadings", number(spin.not_tight) },
                        { "otherThreadOrClock", number(spin.not_same) },
                    }) },
                    { "readingSlices", control::json({
                        { "count", number(spin.reading_slices) },
                        { "readings", number(spin.reading_slice_readings) },
                        { "instructions", number(spin.reading_slice_instructions) },
                    }) },
                    { "clocks", control::json(std::move(spin_clocks)) },
                }) },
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
            res = control::response::error(400, "bad_request", "the body must be an object of booleans named wake, late, readback, spin");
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
