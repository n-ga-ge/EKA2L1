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
    // For measurements, PUT also takes "threshold" (entries of a block before
    // its code is compiled), "regionInstructions" and "regionBlocks" (the
    // most one compiled piece may hold), "copiedInstructions" (how much of
    // called functions a piece may hold a copy of), "batchRegions" and
    // "batchBytes" (the most that goes into one module), "windowUs"
    // (microseconds of compiling allowed per sixtieth of a second), "link"
    // (false or 0: a compiled function returns to the runtime instead of
    // going on in the next one by a tail call), "registers" (0: in locals
    // for a whole function, written through; 1: the same, stored where the
    // function is left; 2, the default: in the state, loaded per block; 3:
    // 0 for a region with a loop, 2 for the others),
    // "systemCalls" (false or 0: a SWI goes back to the interpreter; it is
    // compiled with "registers" 0, 2 and 3), "splitTransfers" (false or 0:
    // a block transfer over a page boundary goes back to the interpreter),
    // "exclusive" (false or 0: LDREX and STREX go back to the interpreter),
    // "directState" (false or 0: the
    // state is addressed through a local), "pageTable" (false or
    // 0: a load or store looks its page up in the interpreter's TLB, not in
    // the recompiler's own page table), "again" (true: throw away
    // what is compiled, so that everything is compiled anew under the limits
    // just set) and "countExits"; with
    // countExits on, GET ...?exits=1 adds "exits": how often compiled code
    // went back to the interpreter, by the kind of instruction that sent it.
    //
    // For reading what was compiled (the arcade repository's
    // tools/re/jitcode.py): "names" (true: a module names each function
    // after the guest address it starts at, "j_<address>", which a
    // browser's profiler then shows, and a block's code begins with its
    // address as a dropped constant) and "keep" (true: the modules' bytes
    // are kept, the newest 64 MB, until everything is thrown away). With
    // "keep", GET ...?regions=1 adds "regions": one entry per kept function
    // (module, index in it, key, asid, instructions, blocks, bytes), and
    // GET ...?module=N answers that module's bytes (application/wasm).
    //
    // The recompiler is on from the start. The switch takes effect when the
    // emulated processor starts its next time slice; guest code that is not compiled, and all of it while the switch
    // is off, is interpreted. Like GET /v1/web/diag this is answered on the
    // dispatcher thread without the control lock.

    /// Answers the two requests above. Returns false for every other request.
    bool recompiler_route(const control::request &req, control::response &res);

    /// { "on", "available", ... }: whether the recompiler runs (switched on
    /// and not known to be unavailable), whether this browser can run compiled
    /// code (true until the first use has shown that it cannot: a browser is
    /// only asked when the switch is on and a game runs), and the counters,
    /// which are totals since the page loaded:
    ///
    ///   modules, regions, regionInstructions, moduleBytes   compiled so far:
    ///                     WebAssembly modules handed to the browser, the pieces
    ///                     of guest code in them (a function each), the guest
    ///                     instructions in those, and the modules' bytes
    ///   live              compiled functions in use now
    ///   compileUs, compileMaxUs   time spent making them (translation and the
    ///                     browser's compiler), and the longest single module
    ///   refused           blocks of guest code that could not be compiled
    ///   failed            modules the browser rejected
    ///   deferred          compilations put off because enough time had gone
    ///                     into compiling in that sixtieth of a second
    ///   flushes           times everything compiled was thrown away, with
    ///                     the interpreter's translations
    ///   entries           entries into compiled code from the interpreter
    ///   chained           steps from one compiled function straight to another
    ///   instructions      guest instructions run as compiled code; the rest
    ///                     of the speed section's `instructions` was interpreted
    control::json recompiler_state();
}
