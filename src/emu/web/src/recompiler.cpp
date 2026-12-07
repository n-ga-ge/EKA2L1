// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The recompiler's switch and counters for the page (web/recompiler.h).

#include <web/recompiler.h>

#include <cpu/dyncom/wasmjit/wasmjit.h>

#include <algorithm>
#include <string>
#include <vector>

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
                take("groupSpan", tune.group_span, 8, 2048);
                take("groupLeast", tune.group_least, 2, 64);
                take("copiedSpan", tune.copied_span, 8, 2048);
                for (const auto &[name, value] : { std::pair<const char *, bool *>{ "names", &tune.names },
                         std::pair<const char *, bool *>{ "keep", &tune.keep_modules },
                         std::pair<const char *, bool *>{ "countBlocks", &tune.count_blocks },
                         std::pair<const char *, bool *>{ "accessGroups", &tune.access_groups },
                         std::pair<const char *, bool *>{ "alignedTest", &tune.aligned_test },
                         std::pair<const char *, bool *>{ "branchHints", &tune.branch_hints },
                         std::pair<const char *, bool *>{ "standinReturns", &tune.standin_returns },
                         std::pair<const char *, bool *>{ "shortStandins", &tune.short_standins },
                         std::pair<const char *, bool *>{ "writtenOut", &tune.written_out },
                         std::pair<const char *, bool *>{ "shortShifts", &tune.short_shifts },
                         std::pair<const char *, bool *>{ "selectConditions", &tune.select_conditions },
                         std::pair<const char *, bool *>{ "selectLone", &tune.select_lone },
                         std::pair<const char *, bool *>{ "groupCopies", &tune.group_copies },
                         std::pair<const char *, bool *>{ "lateStores", &tune.late_stores },
                         std::pair<const char *, bool *>{ "selfLoops", &tune.self_loops },
                         std::pair<const char *, bool *>{ "directSteps", &tune.direct_steps } }) {
                    if (body[name].is_boolean()) {
                        *value = body[name].boolean();
                    } else if (body[name].is_number()) {
                        *value = body[name].number() != 0;
                    }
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

        if (!req.param("module").empty()) {
            // One kept module, as the host got it ("keep").
            std::uint32_t id = 0;
            try {
                id = static_cast<std::uint32_t>(std::stoul(req.param("module")));
            } catch (const std::exception &) {
                res = control::response::error(400, "bad_request", "\"module\" must be a number");
                return true;
            }
            std::string bytes(arm::wasmjit::kept_module(id, nullptr, 0), '\0');
            if (bytes.empty() || arm::wasmjit::kept_module(id, reinterpret_cast<std::uint8_t *>(bytes.data()), bytes.size()) != bytes.size()) {
                res = control::response::error(404, "not_found", "no such module is kept");
                return true;
            }
            res = control::response{ 200, "application/wasm", std::move(bytes), {} };
            return true;
        }

        control::json state = recompiler_state();
        {
            // The switches of the code generator as they are set, and the
            // one that only takes effect with a new generation as the
            // functions that run now have it.
            const arm::wasmjit::settings &tune = arm::wasmjit::tune();
            state["switches"] = control::json({
                { "accessGroups", tune.access_groups },
                { "groupSpan", static_cast<double>(tune.group_span) },
                { "groupLeast", static_cast<double>(tune.group_least) },
                { "copiedSpan", static_cast<double>(tune.copied_span) },
                { "alignedTest", tune.aligned_test },
                { "branchHints", tune.branch_hints },
                { "directSteps", tune.direct_steps },
                { "directStepsInUse", arm::wasmjit::direct_steps_in_use() },
                { "standinReturns", tune.standin_returns },
                { "shortStandins", tune.short_standins },
                { "writtenOut", tune.written_out },
                { "shortShifts", tune.short_shifts },
                { "selectConditions", tune.select_conditions },
                { "selectLone", tune.select_lone },
                { "groupCopies", tune.group_copies },
                { "lateStores", tune.late_stores },
                { "selfLoops", tune.self_loops },
                { "names", tune.names },
                { "keep", tune.keep_modules },
                { "countBlocks", tune.count_blocks },
            });
        }
        if (req.param("regions") == "1") {
            // What is kept ("keep"): a function each, by module.
            std::vector<arm::wasmjit::kept_region> list(arm::wasmjit::kept_regions(nullptr, 0) + 64);
            list.resize(std::min(list.size(), arm::wasmjit::kept_regions(list.data(), list.size())));
            control::json::array regions;
            for (const arm::wasmjit::kept_region &r : list) {
                regions.push_back(control::json({
                    { "module", static_cast<double>(r.module) },
                    { "index", static_cast<double>(r.index) },
                    { "key", control::hex(r.key) },
                    { "asid", static_cast<double>(r.asid) },
                    { "instructions", static_cast<double>(r.insts) },
                    { "blocks", static_cast<double>(r.blocks) },
                    { "bytes", static_cast<double>(r.bytes) },
                }));
            }
            state["regions"] = control::json(std::move(regions));
        }
        if (!req.param("blocks").empty()) {
            // The blocks that ran most ("countBlocks"), by instructions
            // executed: ?blocks=N for the first N, &zero=1 to start the
            // counts again after reading them.
            std::size_t most = 0;
            try {
                most = static_cast<std::size_t>(std::stoul(req.param("blocks")));
            } catch (const std::exception &) {
                res = control::response::error(400, "bad_request", "\"blocks\" must be a number");
                return true;
            }
            most = std::min<std::size_t>(most, 20000);
            std::vector<arm::wasmjit::block_run> list(most);
            const std::size_t ran = arm::wasmjit::block_runs(list.data(), list.size(), req.param("zero") == "1");
            list.resize(std::min(list.size(), ran));
            control::json::array blocks;
            for (const arm::wasmjit::block_run &b : list) {
                blocks.push_back(control::json({
                    { "key", control::hex(b.key) },
                    { "region", control::hex(b.region) },
                    { "instructions", static_cast<double>(b.insts) },
                    { "runs", static_cast<double>(b.runs) },
                }));
            }
            state["blocks"] = control::json(std::move(blocks));
            state["blocksRan"] = static_cast<double>(ran);
        }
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
