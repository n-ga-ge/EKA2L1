// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The recompiler's switch and counters for the page (web/recompiler.h).

#include <web/recompiler.h>

#include <cpu/dyncom/wasmjit/wasmjit.h>

#include <algorithm>
#include <string>

namespace eka2l1::web {
    control::json recompiler_state() {
        const arm::wasmjit::counters c = arm::wasmjit::totals();
        const auto number = [](const std::uint64_t value) {
            return static_cast<double>(value);
        };

        return control::json({
            { "on", arm::wasmjit::enabled() },
            { "available", arm::wasmjit::available() },
            { "modules", number(c.modules) },
            { "regions", number(c.regions) },
            { "regionInstructions", number(c.region_insts) },
            { "moduleBytes", number(c.module_bytes) },
            { "live", number(c.live) },
            { "compileUs", number(c.compile_us) },
            { "compileMaxUs", number(c.compile_us_max) },
            { "refused", number(c.refused) },
            { "failed", number(c.failed) },
            { "deferred", number(c.deferred) },
            { "flushes", number(c.flushes) },
            { "forgotten", number(c.forgotten) },
            { "shared", number(c.shared) },
            { "adopted", number(c.adopted) },
            { "kept", number(c.kept) },
            { "eager", number(c.eager) },
            { "entries", number(c.calls) },
            { "chained", number(c.chained) },
            { "instructions", number(c.insts) },
        });
    }

    bool recompiler_route(const control::request &req, control::response &res) {
        if (req.path != std::vector<std::string>{ "v1", "web", "recompiler" }) {
            return false;
        }

        if (req.method == "PUT" || req.method == "PATCH") {
            try {
                const control::json body = req.data();
                if (body.contains("on")) {
                    if (!body["on"].is_boolean()) {
                        res = control::response::error(400, "bad_request", "\"on\" must be true or false");
                        return true;
                    }
                    arm::wasmjit::set_enabled(body["on"].boolean());
                }

                // For measurements: what the next compiled region goes by.
                arm::wasmjit::settings &tune = arm::wasmjit::tune();
                const auto take = [&body](const char *name, std::uint32_t &value, const double least, const double most) {
                    if (body[name].is_number()) {
                        value = static_cast<std::uint32_t>(std::min(most, std::max(least, body[name].number())));
                    }
                };
                take("threshold", tune.threshold, 1, 1000000);
                take("rewrittenThreshold", tune.rewritten_threshold, 1, 1000000);
                take("regionInstructions", tune.max_region_insts, 1, 20000);
                take("regionBlocks", tune.max_region_blocks, 1, 2000);
                take("windowUs", tune.window_us, 0, 1000000);
                take("copiedInstructions", tune.max_copied_insts, 0, 20000);
                take("batchRegions", tune.batch_regions, 1, 64);
                take("batchBytes", tune.batch_bytes, 1, 1 << 24);
                // Numbers too, so that ?jitset=link:0,countExits:1 can set them.
                if (body["countExits"].is_boolean()) {
                    tune.count_exits = body["countExits"].boolean();
                } else if (body["countExits"].is_number()) {
                    tune.count_exits = body["countExits"].number() != 0;
                }
                if (body["link"].is_boolean()) {
                    tune.link = body["link"].boolean();
                } else if (body["link"].is_number()) {
                    tune.link = body["link"].number() != 0;
                }
                take("registers", tune.registers, 0, 3);
                if (body["exclusive"].is_boolean()) {
                    tune.exclusive = body["exclusive"].boolean();
                } else if (body["exclusive"].is_number()) {
                    tune.exclusive = body["exclusive"].number() != 0;
                }
                if (body["splitTransfers"].is_boolean()) {
                    tune.split_transfers = body["splitTransfers"].boolean();
                } else if (body["splitTransfers"].is_number()) {
                    tune.split_transfers = body["splitTransfers"].number() != 0;
                }
                if (body["systemCalls"].is_boolean()) {
                    tune.system_calls = body["systemCalls"].boolean();
                } else if (body["systemCalls"].is_number()) {
                    tune.system_calls = body["systemCalls"].number() != 0;
                }
                if (body["directState"].is_boolean()) {
                    tune.direct_state = body["directState"].boolean();
                } else if (body["directState"].is_number()) {
                    tune.direct_state = body["directState"].number() != 0;
                }
                if (body["pageTable"].is_boolean()) {
                    tune.page_table = body["pageTable"].boolean();
                } else if (body["pageTable"].is_number()) {
                    tune.page_table = body["pageTable"].number() != 0;
                }
                take("forgetMost", tune.forget_most, 0, 4294967295.0);
                if (body["share"].is_boolean()) {
                    tune.share = body["share"].boolean();
                } else if (body["share"].is_number()) {
                    tune.share = body["share"].number() != 0;
                }
                if (body["keepCompiled"].is_boolean()) {
                    tune.keep_compiled = body["keepCompiled"].boolean();
                } else if (body["keepCompiled"].is_number()) {
                    tune.keep_compiled = body["keepCompiled"].number() != 0;
                }
                if (body["adopt"].is_boolean()) {
                    tune.adopt = body["adopt"].boolean();
                } else if (body["adopt"].is_number()) {
                    tune.adopt = body["adopt"].number() != 0;
                }
                // "again": true has everything compiled anew under the limits
                // as they are now, so that two settings can be compared
                // within one session.
                if (body["again"].is_boolean() && body["again"].boolean()) {
                    arm::wasmjit::retune();
                }
            } catch (const std::exception &error) {
                res = control::response::error(400, "bad_request", error.what());
                return true;
            }
        } else if (req.method != "GET") {
            res = control::response::error(405, "method_not_allowed", "only GET and PUT are supported");
            return true;
        }

        control::json state = recompiler_state();
        if (req.param("exits") == "1") {
            // What sent compiled code back to the interpreter, by the
            // interpreter's instruction index (and compiler.h's extra ones),
            // counted in regions compiled while "countExits" was on.
            control::json::object exits;
            const std::uint32_t *counts = arm::wasmjit::exit_counts();
            for (std::size_t i = 0; i < arm::wasmjit::EXIT_SLOTS; i++) {
                if (counts[i]) {
                    exits.emplace(std::to_string(i), static_cast<double>(counts[i]));
                }
            }
            state["exits"] = control::json(std::move(exits));
        }
        res = control::response::from_json(state);
        return true;
    }
}
