/*
 * Copyright (c) 2026 EKA2L1 Team.
 *
 * This file is part of EKA2L1 project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

// The ARM to WebAssembly recompiler of the dyncom interpreter. It exists in
// WebAssembly builds only (EKA2L1_DYNCOM_WASMJIT, set in armstate.h).
//
// The interpreter counts how often it enters each block it translated. A block
// entered often enough is the start of a region: the guest code reachable from
// it through direct branches, within limits. A region is compiled into one
// WebAssembly function, which the host compiles to machine code, and from then
// on the interpreter calls that function instead of interpreting the block.
// Whatever a region cannot do (a system call, an instruction it does not know,
// a memory access that would fault, the end of the time slice) it leaves to
// the interpreter by returning with the guest state exactly as it was before
// that instruction.

#pragma once

#include <cpu/dyncom/armstate.h>

#if EKA2L1_DYNCOM_WASMJIT

#include <cstddef>
#include <cstdint>

namespace eka2l1::arm::wasmjit {
    // Eight bytes in front of every block in the interpreter's translation
    // cache. `fn` counts entries until the block is compiled; then it holds
    // the function's slot in the function table, and `blk` the block's number
    // inside that function.
    struct block_header {
        std::uint32_t fn;
        std::uint32_t blk;
    };

    constexpr std::uint32_t HEADER_COMPILED = 0x80000000U; // | table slot
    constexpr std::uint32_t HEADER_NEVER = 0xFFFFFFFFU; // nothing here can be compiled

    struct settings {
        // Entries of a block before its region is compiled. A region costs
        // half a millisecond to make and saves some 90 ns each time one of
        // its blocks runs, so code that runs a few hundred times never pays
        // for it, and a phone's start is mostly such code: at 60, which this
        // was until December 2026, an N-Gage 2.0 game's start compiled
        // 3,300 regions and took longer than with the recompiler off.
        std::uint32_t threshold = 2000;
        // The same for a block in a page whose code was changed (an
        // IMB_Range of up to 64 KB, which forgets the blocks of its pages
        // and of the page before): a game that writes code for itself and
        // says so hundreds of times a second (Crash Nitro Kart) has those
        // blocks translated again each time, so they never come to
        // `threshold`, and 7% of its instructions stayed interpreted. Such
        // a block starts this far from `threshold` when it is translated.
        std::uint32_t rewritten_threshold = 60;
        std::uint32_t max_region_insts = 600;
        std::uint32_t max_region_blocks = 96;
        std::uint32_t max_block_insts = 96;
        // A region ends where another region's code begins, except that a
        // function it calls is compiled into it once more, up to this many
        // instructions of such copies: then call and return stay inside one
        // compiled function. 0: never copy.
        std::uint32_t max_copied_insts = 200;
        // A module is expensive to hand to the host whatever its size, so the
        // region of a block that got hot travels with those of the blocks
        // that are about to: at most this many regions, and module bytes.
        // Measured in Chrome and Firefox: 0.1 ms per kilobyte on top of 0.4 ms
        // per module, so 20 KB keeps a module near 3 ms.
        std::uint32_t batch_regions = 12;
        std::uint32_t batch_bytes = 20 * 1024;
        // Microseconds of compiling after which no further region is started
        // in the same sixtieth of a second, so that a burst of newly hot code
        // costs a frame a few milliseconds and not all of them.
        std::uint32_t window_us = 4000;
        // Compile nothing for a while after translations were thrown away
        // twice within two seconds, and for longer each time that goes on.
        // Off in the differential test, which throws them away per case.
        bool hold_after_flushes = true;
        // For tests: of every so many compilations asked for, only the first
        // is done and the others are put off, as when the time for
        // compiling is used up, but by count instead of by the clock. 0: off.
        std::uint32_t defer_all_but_one_in = 0;
        // A function that is left for a block another function has goes there
        // itself, by a tail call, where the host has them; otherwise, and
        // with this off, it returns and the runtime looks the block up.
        bool link = true;
        // A load or store finds its page in the runtime's page table (one
        // load) instead of the interpreter's TLB (a tag, a comparison and
        // the base).
        bool page_table = true;
        // Where the guest's registers are while a function runs.
        //   0  in locals for the length of the function: the ones it reads
        //      are loaded at entry, and every write goes to the state too
        //   1  the same, but a write goes to the state only where the
        //      function is left
        //   2  in the state: a block loads a register the first time it
        //      reads it and writes every new value through, and nothing is
        //      carried in locals from one block to the next
        //   3  per region: 0 for a region with a loop in it, 2 otherwise
        std::uint32_t registers = 2;
        // The processor state is addressed by a constant, not through a
        // local that holds its address.
        bool direct_state = true;
        // A system call is made from compiled code, through the same call
        // the interpreter makes, and compiled code goes on where the call
        // left the program counter (with settings::registers 2 only).
        bool system_calls = true;
        // A block transfer over a page boundary is compiled (both pages
        // looked up first), not left to the interpreter.
        bool split_transfers = true;
        // LDREX and STREX are compiled, as calls of the exclusive monitor.
        bool exclusive = true;
        // Loads and stores of one block that go through one register's
        // value with offsets close together (a function's variables in its
        // stack frame, an object's fields) find their page once: in front
        // of the first of them the page of the lowest address is looked up
        // and checked to hold them all, and each access is then one load or
        // store. Where that check fails (the page is not known yet, or they
        // lie in two pages) each looks its page up as without this.
        // `group_span`: the most bytes such a group may cover; the wider,
        // the more often it lies in two pages. `group_least`: the fewest
        // accesses that make a group (the lookup in front costs about what
        // one access and a half cost alone).
        bool access_groups = true;
        std::uint32_t group_span = 256;
        std::uint32_t group_least = 3;
        // A block whose groups go through registers it has not written
        // before them looks all those groups up at its start, and is
        // compiled twice: once with each of their loads and stores one
        // plain load or store, which runs when every one of their pages was
        // found, and once as without those groups, which runs when one was
        // not. Without this each access of a group first asks whether its
        // group's page was found: a test and a branch each, and the group's
        // address kept alive to its last access, often in the host's stack
        // frame.
        bool group_copies = true;
        // The most bytes a group looked up at a block's start may cover. One
        // that lies in two pages costs a run of the copy without groups, not
        // a question in front of every access, so it may be wider than
        // group_span: half a page makes Ducati Moto's stack frame of 1.2 KB
        // one group instead of three, one lookup and one address kept.
        std::uint32_t copied_span = 2048;
        // A load or store of two or four bytes first asks one thing: are
        // the low bits of the page's word and of the address all clear? An
        // address that is a multiple of the access's size cannot run into
        // the next page, so that one test stands for "the page is known"
        // and "the access stays in it". An address that is not aligned
        // goes on to the two tests as before.
        bool aligned_test = true;
        // A module says which of its branches are rarely taken (the custom
        // section "metadata.code.branch_hint" of the branch hinting
        // proposal): the ways out to the interpreter, a page that has to be
        // asked for, a slice that is over. A host that knows the section
        // moves that code out of the way and keeps the common way's values
        // in registers across it; one that does not ignores the section.
        bool branch_hints = true;
        // A function hands the next one what it would otherwise read back
        // from the state: the room the slice has left and the flags, as
        // arguments of the tail call. The flags and the program counter then
        // reach the state only where compiled code is left for good, and a
        // way out to an address known when the function was compiled comes
        // with the block's key already made. Fixed for
        // all functions of one generation of translations (runtime.cpp): a
        // function that passes its flags on must not go on in one that
        // reads them from the state.
        bool direct_steps = true;
        // Two experiments of the fifth round that gained nothing a session
        // could resolve, kept as settings for tests like `registers` 3
        // (off; the differential test runs them). `late_stores`: where the
        // registers are kept in the state (`registers` 2), a register that
        // instructions working on registers alone write goes to the state
        // once, in front of the next instruction that may leave the block
        // or ends it, instead of at every write. `self_loops` (needs
        // late_stores): a block whose last instruction branches to its
        // first is a loop of its own in the function; the registers it
        // names are loaded in front of the loop and stay in locals while
        // it goes round, without the function's jump table.
        bool late_stores = false;
        bool self_loops = false;
        // A stand-in (cpu/dyncom/standin.h) that was called from inside the
        // function goes on at its caller's next instruction inside the
        // function, where it otherwise leaves it and comes back through
        // the block map. Needs direct_steps (without it the flags are not
        // in the function's locals after the stand-in) and the registers
        // in the state (`registers` 2).
        bool standin_returns = true;
        // Compiled code calls the stand-in of a routine that is marked as
        // short too (standin::routine::short_one), as it did until the
        // fifth round, instead of running the routine's own code.
        bool short_standins = false;
        // A routine the stand-ins' table marks as written out
        // (standin::routine::written_out: the ARM runtime's division) is
        // done by code of the function's own where the function would call
        // its stand-in: a divide instruction and what the routine leaves
        // beside the quotient, without the call. Like standin_returns it
        // needs direct_steps and the registers in the state.
        bool written_out = true;
        // An experiment of the sixth round that gained two percent at most,
        // inside the noise, and is off (a setting for tests; the
        // differential test runs it): a shift by a register whose carry
        // nobody asks for as a 32-bit shift and a select (six machine
        // instructions) instead of the 64-bit form that keeps the bit that
        // falls out (ten or eleven).
        bool short_shifts = false;
        // An instruction on the carry (HS or LO) that works on registers
        // alone and sets no flags is compiled without a branch: its result
        // is worked out whatever the condition, and a select keeps the
        // register's own value where the condition does not hold. Those
        // are the steps of a division by shifting and subtracting, which
        // no branch predictor foresees. `select_lone`, with
        // `select_conditions` on: every condition, not only those two (a
        // setting for tests: slower where conditional instructions are
        // clamps). Without `select_conditions` it does nothing.
        bool select_conditions = true;
        bool select_lone = false;
        bool count_exits = false; // count, per instruction kind, what sends compiled code back
        // For reading generated code. `names`: a module names its functions
        // after the guest address they start at ("j_<address>", an odd
        // address for Thumb code), which a host's profiler then shows
        // instead of a number, and a block's code starts with its address
        // stored to a word nobody reads (the store is still there in the
        // host's machine code, which a constant that is dropped is not).
        // `keep_modules`: the modules' bytes
        // are kept (kept_regions(), kept_module()), the newest 64 MB of
        // them, until the next flush. A function that was thrown away
        // meanwhile because its code changed stays on the list.
        bool names = false;
        bool keep_modules = false;
        // Every block counts how often it ran (block_runs()), for finding
        // the hot blocks of a hot function.
        bool count_blocks = false;
        // Guest code of this many bytes and fewer that changes or goes (an
        // IMB_Range, a code chunk that is destroyed) takes the translations
        // made from those bytes with it and leaves the rest; a larger range
        // takes everything. Everything goes by the page or by the block,
        // whichever is fewer, so the size costs nothing: the limit is for
        // tests of the old behaviour (64 KB, under which the end of any
        // process threw away the code of all the others). What a process
        // that ended ran outside its code chunk now stays until the
        // interpreter's translation cache is full: its blocks, and the
        // functions of code it wrote for itself. An address space's number
        // is not given out again in the memory model that has shared
        // ranges, so nothing can come to run them.
        std::uint32_t forget_most = 0xFFFFFFFFU;
        // A function made only of code that every address space maps alike
        // (ARMul_State::shared_code: the ROM and the programs and libraries
        // loaded into memory) serves every process, not only the one it was
        // compiled in. Off, every process has its code compiled for itself.
        bool share = true;
        // A block the interpreter translates is given the compiled code its
        // address already has, at once instead of when it has been entered
        // often enough to ask (another process's code that is this one's
        // too, or a block inside a region that is entered from elsewhere).
        bool adopt = true;
        // When the interpreter's translation cache is full and starts again,
        // the compiled functions stay: the guest's code did not change, and
        // a block that is translated again finds its function (hot(), or
        // at once with settings::adopt).
        bool keep_compiled = true;
    };

    // The values the next compiled region uses. Changing them is for tests and
    // measurements.
    settings &tune();

    /// settings::direct_steps as the functions that run now were compiled
    /// with it: it is taken over from tune() when a generation begins.
    bool direct_steps_in_use();

    /// Has everything compiled thrown away at the processor's next time
    /// slice, with the interpreter's translations, so that what runs from
    /// then on was compiled under the limits as they are now. For
    /// measurements that compare two settings within one session.
    void retune();

    // The switch, on from the start. It may be called from any thread and
    // takes effect when the core starts its next time slice.
    void set_enabled(bool on);
    bool wanted(); // what set_enabled() was last given
    bool enabled(); // wanted, and not known to be unavailable

    // False once it is known that the host cannot run generated code (no
    // WebAssembly compiler off the main thread, a function table that cannot
    // grow, an interpreter whose decoder this recompiler does not recognise),
    // which the first time slice with the switch on finds out; true before.
    bool available();

    struct counters {
        std::uint64_t modules = 0; // handed to the host since the start
        std::uint64_t regions = 0; // compiled since the start, one function each
        std::uint64_t region_insts = 0;
        std::uint64_t module_bytes = 0;
        std::uint64_t compile_us = 0; // translation and the host's compilation
        std::uint64_t compile_us_max = 0; // the longest single module
        std::uint64_t refused = 0; // blocks nothing could be compiled for
        std::uint64_t failed = 0; // modules the host rejected
        std::uint64_t deferred = 0; // compilations put off because enough time went into compiling just then
        std::uint64_t flushes = 0;
        std::uint64_t live = 0; // functions in the table now
        std::uint64_t forgotten = 0; // functions thrown away because the code they came from changed
        std::uint64_t shared = 0; // of `regions`: made of code every process maps alike, and kept once for all of them
        std::uint64_t adopted = 0; // blocks given compiled code as the interpreter translated them
        std::uint64_t kept = 0; // times the interpreter's translations started again and the functions stayed
        std::uint64_t eager = 0; // blocks translated in a page of rewritten code, which ask sooner (settings::rewritten_threshold)
        // For the differential test, which must have come this way:
        std::uint64_t aliased = 0; // blocks of the common space entered under a process's own
        std::uint64_t unhooked = 0; // interpreter blocks that were kept and taken off a function that went
        std::uint64_t calls = 0; // entries from the interpreter
        std::uint64_t chained = 0; // steps from one compiled function straight to the next
        std::uint64_t insts = 0; // guest instructions run in compiled code
    };

    counters totals();

    // What was compiled while settings::keep_modules was on, for reading it.
    // May be called from any thread.
    struct kept_region {
        std::uint32_t module; // the number kept_module() takes
        std::uint32_t index; // of its function in that module, imports not counted
        std::uint32_t key; // the guest address it starts at, bit 0 set for Thumb
        std::uint32_t asid;
        std::uint32_t insts;
        std::uint32_t blocks;
        std::uint32_t bytes; // of its body
    };
    std::size_t kept_regions(kept_region *out, std::size_t most);
    std::size_t kept_module(std::uint32_t module, std::uint8_t *out, std::size_t most);

    // Entries of exit_counts(): the interpreter's decoder indices, then these.
    constexpr std::size_t EXIT_SLOTS = 332;
    const std::uint32_t *exit_counts();

    // Slots of exit_counts() beyond the decoder's indices.
    enum : std::uint32_t {
        EXIT_THUMB_BRANCH = 300, // + 0..4: B, Bcc, BL prefix, BL suffix, BLX suffix
        EXIT_UNDECODED = 310, // a hook, unreadable code, or an undefined instruction
        EXIT_FAULT = 311, // a memory access the TLB could not serve
        EXIT_PAGE_CROSS = 312, // a block transfer over a page boundary

        // Not exits: what compiled code did, for deciding what to make cheaper.
        MIX_ACCESS = 313, // single loads and stores executed
        MIX_ACCESS_AGAIN = 314, // of them: through a base register an earlier access of the block went through
        MIX_TRANSFER = 315, // block transfers executed
        MIX_BLOCK = 316, // blocks entered
        MIX_FLAGS = 317, // times C and V were worked out because a block ended
        MIX_GROUPED = 318, // single loads and stores that took their page from their group
        MIX_GROUP = 319, // access groups looked up
        MIX_GROUP_MISS = 320, // loads and stores of a group that had to find their page themselves (a group looked up in front of its first access)
        MIX_BACK = 321, // branches to an earlier block of the same function (round its loop)
        MIX_SELF = 322, // of them: a block to itself
        MIX_OUT_KNOWN = 323, // times a function was left for an address known when it was compiled
        MIX_OUT_COMPUTED = 324, // and for one that was not (a return, a jump through a register)
        MIX_STANDIN = 325, // stand-ins called from compiled code
        MIX_MARK = 326, // not a count: the word settings::names stores a block's key to
        MIX_STANDIN_BACK = 327, // stand-ins after which compiled code went on at the caller inside the function
        MIX_LOOP = 328, // of MIX_SELF: turns of a block's own loop (settings::self_loops)
        MIX_WRITTEN_OUT = 329, // routines done by code written out in place of their stand-in's call
        MIX_SECOND_COPY = 330 // blocks that ran their copy without groups, a group's page not found (settings::group_copies)
    };

    // settings::count_blocks: the blocks that ran, those with the most
    // instructions executed first (runs times length), and with `zero` the
    // counts start again. May be called from any thread while the code
    // runs: a count may be a few runs behind.
    struct block_run {
        std::uint32_t key; // the block's address, bit 0 set for Thumb
        std::uint32_t region; // the function it is in, by the key of its first block
        std::uint32_t insts;
        std::uint32_t runs;
    };
    std::size_t block_runs(block_run *out, std::size_t most, bool zero);

    struct state;

    void slice_begin(ARMul_State *cpu);

    // Guest code from `address` on, `size` bytes, changed: every compiled
    // function made from an instruction there goes, the rest stays, and the
    // generation the interpreter is about to move on by one is taken as
    // seen. Called before the interpreter forgets its blocks in those pages
    // and the page before (which this relies on: the blocks it takes off a
    // function that goes are those of other pages) and moves its generation on. False when it could not (called from
    // another thread than the one that compiled, or with every function about
    // to be thrown away already): the next generation then throws all of them
    // away, and the caller must forget every block as well, or the blocks it
    // keeps go on pointing at functions that are gone.
    bool forget_code(ARMul_State *cpu, std::uint32_t address, std::uint64_t size);

    // The interpreter's data TLB changed: a page was put in, one was taken
    // out, or all were. The recompiler keeps a table of its own of the pages
    // the TLB was told of (runtime.cpp, "The page table"); these keep it
    // true. Called after the TLB itself was changed.
    void page_added(ARMul_State *cpu, std::uint32_t address);
    void page_dropped(ARMul_State *cpu, std::uint32_t address);
    void pages_dropped(ARMul_State *cpu);
    void slice_end(ARMul_State *cpu);
    void destroy(ARMul_State *cpu);

    // The interpreter threw its translated blocks away for room, not because
    // guest code changed, and moved its generation on by one: called right
    // after. The compiled functions stay when they were in step with the
    // generation before (settings::keep_compiled).
    void translations_restarted(ARMul_State *cpu);

    bool hot(ARMul_State *cpu, block_header *h, std::uint32_t &num_instrs);
    void warm(ARMul_State *cpu, block_header *h);

    // Called when the interpreter has translated the block at Reg[15], with
    // the recompiler on: when compiled code exists for that address already,
    // the block's header is pointed at it (settings::adopt).
    void translated(ARMul_State *cpu, std::size_t ptr);
    bool run(ARMul_State *cpu, block_header *h, std::uint32_t &num_instrs);

    extern std::uint32_t g_threshold;
    extern std::uint32_t g_warm; // entries after which a block is remembered as soon to be hot

    // Reserves the header of the block the interpreter is about to translate.
    inline void put_header(ARMul_State *cpu) {
        block_header *h = reinterpret_cast<block_header *>(&cpu->trans_cache_buf[cpu->trans_cache_buf_top]);
        h->fn = 0;
        h->blk = 0;
        cpu->trans_cache_buf_top += sizeof(block_header);
    }

    // Called where the interpreter is about to run the block at `ptr`, with
    // Reg[15] at its first instruction. True when compiled code ran instead:
    // the guest state has moved on and the interpreter must look up the block
    // at the new Reg[15].
    inline bool enter(ARMul_State *cpu, const std::size_t ptr, std::uint32_t &num_instrs) {
        block_header *h = reinterpret_cast<block_header *>(&cpu->trans_cache_buf[ptr - sizeof(block_header)]);
        const std::uint32_t f = h->fn;
        if (f & HEADER_COMPILED) {
            if (f == HEADER_NEVER) {
                return false;
            }
            return run(cpu, h, num_instrs);
        }
        h->fn = f + 1;
        if (f + 1 < g_threshold) {
            if (f + 1 == g_warm) {
                warm(cpu, h);
            }
            return false;
        }
        return hot(cpu, h, num_instrs);
    }
}

#endif
