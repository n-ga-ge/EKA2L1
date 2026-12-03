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
    // its code is compiled), "rewrittenThreshold" (the same for a block in a
    // page whose code an IMB_Range changed), "regionInstructions" and "regionBlocks" (the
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
    // the recompiler's own page table), "forgetMost" (bytes: a range of
    // guest code that changes or goes takes only its own translations with
    // it up to this size, and everything above; 65536 was the rule until
    // December 2026), "share" (false or 0: compiled code of the ROM and of
    // loaded programs serves only the process it was compiled in), "adopt"
    // (false or 0: a block the interpreter translates is not given the
    // compiled code its address already has until it is hot), "keepCompiled"
    // (false or 0: a full translation cache of the interpreter takes the
    // compiled functions with it), "again" (true: throw away
    // what is compiled, so that everything is compiled anew under the limits
    // just set) and "countExits"; with
    // countExits on, GET ...?exits=1 adds "exits": how often compiled code
    // went back to the interpreter, by the kind of instruction that sent it.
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
    ///   forgotten         functions thrown away because the guest code they
    ///                     were made from changed or went
    ///   shared            of `regions`: those made of code every process
    ///                     maps alike (the ROM, loaded programs), which are
    ///                     kept once and serve all processes
    ///   adopted           blocks given the compiled code their address had
    ///                     when the interpreter translated them
    ///   kept              times the interpreter's translation cache was full
    ///                     and started again while the functions stayed
    ///   eager             blocks translated in a page of code that was
    ///                     rewritten, which ask to be compiled sooner
    ///   entries           entries into compiled code from the interpreter
    ///   chained           steps from one compiled function straight to another
    ///   instructions      guest instructions run as compiled code; the rest
    ///                     of the speed section's `instructions` was interpreted
    control::json recompiler_state();
}
