// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The recompiler's switch and counters for the page (web/recompiler.h).

#include <web/recompiler.h>

#include <cpu/dyncom/wasmjit/wasmjit.h>

namespace eka2l1::web {
    control::json recompiler_state() {
        const arm::wasmjit::counters c = arm::wasmjit::totals();
        const auto number = [](const std::uint64_t value) {
            return static_cast<double>(value);
        };

        return control::json({
            { "on", arm::wasmjit::enabled() },
            { "available", arm::wasmjit::available() },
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
            { "entries", number(c.calls) },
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
                if (!body["on"].is_boolean()) {
                    res = control::response::error(400, "bad_request", "\"on\" must be true or false");
                    return true;
                }
                arm::wasmjit::set_enabled(body["on"].boolean());
            } catch (const std::exception &error) {
                res = control::response::error(400, "bad_request", error.what());
                return true;
            }
        } else if (req.method != "GET") {
            res = control::response::error(405, "method_not_allowed", "only GET and PUT are supported");
            return true;
        }

        res = control::response::from_json(recompiler_state());
        return true;
    }
}
