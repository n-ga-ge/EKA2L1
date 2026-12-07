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
    // the recompiler's own page table), "accessGroups" (false or 0: every
    // load and store looks its page up for itself; otherwise those of a
    // block that go through one base register with offsets within
    // "groupSpan" bytes of each other, 256 by default, look it up once,
    // when there are at least "groupLeast" of them, 3 by default),
    // "alignedTest" (false or 0: an access of two or four bytes always makes
    // the two tests, page known and access inside it, not one test first
    // that an aligned access passes), "branchHints" (false or 0: no
    // "metadata.code.branch_hint" section, which says which branches are
    // rare), "directSteps" (false or 0: a function reads the room the slice
    // has left and the flags from the state where it starts and writes the
    // flags there before it goes on in the next one, instead of taking and
    // handing them on as arguments; it takes effect with the next "again"
    // or flush, since all functions that go on in one another must agree),
    // "standinReturns" (false or 0: after a stand-in that was called from
    // inside a function, compiled code leaves the function and comes back
    // through the block map instead of going on at the caller),
    // "selectConditions" (false or 0: an instruction on the carry that
    // works on registers alone is a branch over its code, not a select
    // between its result and the register's own value), "selectLone" (true
    // or 1, with "selectConditions" on: instructions on every other
    // condition are selects as well; alone it changes nothing),
    // "groupCopies" (false or 0: a block's access groups are each looked up
    // in front of their first access and every access of a group asks
    // whether its page was found, instead of the block being compiled twice,
    // with plain loads and stores where the groups it looks up at its start
    // found their pages; it takes effect with the next "again" or flush),
    // "copiedSpan" (8 to 2048, 2048 by default: the most bytes a group looked
    // up at a block's start may cover; "groupSpan" is the others'),
    // "shortShifts" (true or 1; an experiment that gained nothing and is
    // off: a shift by a register whose carry nobody asks for is done in 32
    // bits with a select, not through 64 bits),
    // "writtenOut" (false or 0: compiled code calls the stand-in of the ARM
    // runtime's division instead of doing the division with code of the
    // function's own),
    // "shortStandins" (true or 1: compiled code calls the stand-in of a
    // routine marked as short too, as it did before, instead of running
    // the routine's own code),
    // "lateStores" and "selfLoops" (true or 1; two experiments that gained
    // nothing and are off: a register that instructions working on
    // registers alone write goes to the state once, in front of the next
    // instruction that may leave the block, instead of at every write;
    // and, with that, a block that branches to itself is a loop of its
    // own with its registers in locals, instead of going round the
    // function's jump table),
    // "forgetMost" (bytes: a range of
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
    // For reading what was compiled (the arcade repository's
    // tools/re/jitcode.py): "names" (true: a module names each function
    // after the guest address it starts at, "j_<address>", which a
    // browser's profiler then shows, and a block's code begins with a store
    // of its address to a word nobody reads, which the browser's machine
    // code keeps), "keep" (true: the modules' bytes
    // are kept, the newest 64 MB, until everything is thrown away) and
    // "countBlocks" (true: a block compiled from now on counts how often it
    // runs; GET ...?blocks=N adds "blocks", the N blocks with the most
    // instructions executed (key, region: the function it is in,
    // instructions, runs) and "blocksRan", how many ran at all; &zero=1
    // starts the counts again after the answer). With
    // "keep", GET ...?regions=1 adds "regions": one entry per kept function
    // (module, index in it, key, asid, instructions, blocks, bytes; a
    // function thrown away since because its code changed is still listed,
    // so an address may be there twice: the later entry is the one that
    // runs), and GET ...?module=N answers that module's bytes
    // (application/wasm).
    //
    // The answer of this route (not the speed section of /v1/web/diag) also
    // has "switches": the code generator's switches as they are set, and
    // "directStepsInUse", which is "directSteps" as the functions that run
    // now were compiled with it.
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
