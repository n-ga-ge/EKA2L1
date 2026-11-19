// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <control/api.h>

namespace eka2l1::web {
    // The ARM to WebAssembly recompiler (cpu/src/dyncom/wasmjit) from the
    // page's side.
    //
    //   GET /v1/web/recompiler            what recompiler_state() gives
    //   PUT /v1/web/recompiler { "on": true | false }
    //                                     switch it; answers like GET
    //
    // The switch takes effect when the emulated processor starts its next time
    // slice; guest code that is not compiled, and all of it while the switch
    // is off, is interpreted. Like GET /v1/web/diag this is answered on the
    // dispatcher thread without the control lock.

    /// Answers the two requests above. Returns false for every other request.
    bool recompiler_route(const control::request &req, control::response &res);

    /// { "on", "available", ... }: the switch, whether this browser can run
    /// compiled code at all (false also when it was never tried), and the
    /// counters, which are totals since the page loaded:
    ///
    ///   regions, regionInstructions, moduleBytes   compiled so far: pieces of
    ///                     guest code, the guest instructions in them, and the
    ///                     bytes of WebAssembly made of them
    ///   live              compiled functions in use now
    ///   compileUs, compileMaxUs   time spent making them (translation and the
    ///                     browser's compiler), and the longest single one
    ///   refused           blocks of guest code that could not be compiled
    ///   failed            modules the browser rejected
    ///   deferred          compilations put off to the next time slice
    ///   flushes           times everything compiled was thrown away, with
    ///                     the interpreter's translations
    ///   entries           entries into compiled code from the interpreter
    ///   instructions      guest instructions run as compiled code; the rest
    ///                     of the speed section's `instructions` was interpreted
    control::json recompiler_state();
}
