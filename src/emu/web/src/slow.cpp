// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// GET and PATCH /v1/web/slow: the slowdown switch (web/slow.h), a test
// instrument. What it does is in common/webdiag/slow.h; this file is the
// request.
//
//   PATCH { "factor": F }   F from 1 (off) to 64, fractions allowed: the
//                           emulator behaves as on a processor F times slower
//         { "threads": { "emulation": bool, "graphics": bool, "audio": bool } }
//                           which threads are stretched (all three unless
//                           said otherwise; a thread left out keeps its state)
//
// Both requests answer
//
//   factor      the factor now; 1 is off
//   threads     for each of `emulation`, `graphics`, `audio`:
//     on        whether the thread is stretched while the factor is above 1
//     workUs    the thread's work that was stretched, in microseconds
//     waitUs    the waiting added for it. Over a stretch of play,
//               waitUs / workUs comes to factor - 1: the check that the
//               switch did what it says
//     waits     the number of waits
//
// The counters are totals since the page loaded and only move while the
// switch is on. The request is answered on the dispatcher thread from
// atomics, like GET /v1/web/diag. A change takes effect with the next
// stretch of work of each thread, and ends a wait that is under way.

#include <web/slow.h>

#include <common/webdiag/slow.h>

#include <atomic>
#include <cmath>
#include <string>
#include <vector>

namespace eka2l1::web {
    namespace {
        struct named_thread {
            const char *name;
            webdiag::slow_thread &thread;
        };

        const named_thread THREADS[] = {
            { "emulation", webdiag::slow.emulation },
            { "graphics", webdiag::slow.graphics },
            { "audio", webdiag::slow.audio },
        };

        control::json answer() {
            control::json::object threads;

            const auto number = [](const std::atomic<std::uint64_t> &value) {
                return static_cast<double>(value.load(std::memory_order_relaxed));
            };

            for (const named_thread &entry : THREADS) {
                control::json::object thread{
                    { "on", entry.thread.on.load(std::memory_order_relaxed) },
                    { "workUs", number(entry.thread.work_us) },
                    { "waitUs", number(entry.thread.wait_us) },
                    { "waits", number(entry.thread.waits) },
                };

                threads.emplace(entry.name, control::json(std::move(thread)));
            }

            return control::json({
                { "factor", webdiag::slow.factor.load(std::memory_order_relaxed) / 1000.0 },
                { "threads", control::json(std::move(threads)) },
            });
        }
    }

    bool slow_route(const control::request &req, control::response &res) {
        if (req.path != std::vector<std::string>{ "v1", "web", "slow" }) {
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

        if (!body.is_object()) {
            res = control::response::error(400, "bad_request", "the body must be an object");
            return true;
        }

        // Everything is checked before anything is changed.
        const double highest = webdiag::slow_switch::HIGHEST / 1000.0;
        const bool has_factor = body.contains("factor");
        const double factor = has_factor ? body["factor"].number(std::nan("")) : 1.0;

        if (has_factor && (!body["factor"].is_number() || !(factor >= 1.0) || !(factor <= highest))) {
            res = control::response::error(400, "bad_request", "factor must be a number from 1 (off) to 64");
            return true;
        }

        const bool has_threads = body.contains("threads");

        if (has_threads) {
            const control::json &threads = body["threads"];
            bool fine = threads.is_object();

            if (fine) {
                for (const auto &[name, value] : threads.members()) {
                    bool known = false;
                    for (const named_thread &entry : THREADS) {
                        known = known || (name == entry.name);
                    }

                    fine = fine && known && value.is_boolean();
                }
            }

            if (!fine) {
                res = control::response::error(400, "bad_request", "threads must be an object of booleans named emulation, graphics, audio");
                return true;
            }

            for (const named_thread &entry : THREADS) {
                if (threads.contains(entry.name)) {
                    entry.thread.on.store(threads[entry.name].boolean(), std::memory_order_relaxed);
                }
            }
        }

        if (has_factor) {
            webdiag::slow.factor.store(static_cast<std::uint32_t>(std::lround(factor * 1000.0)), std::memory_order_relaxed);
        }

        res = control::response::from_json(answer());
        return true;
    }
}
