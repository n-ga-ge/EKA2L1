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
        std::uint32_t threshold = 60; // entries of a block before its region is compiled
        std::uint32_t max_region_insts = 600;
        std::uint32_t max_region_blocks = 96;
        std::uint32_t max_block_insts = 96;
        std::uint32_t slice_bytes = 48 * 1024; // module bytes compiled per time slice at most
        bool count_exits = false; // count, per instruction kind, what sends compiled code back
    };

    // The values the next compiled region uses. Changing them is for tests and
    // measurements.
    settings &tune();

    // The switch. It may be called from any thread and takes effect when the
    // core starts its next time slice.
    void set_enabled(bool on);
    bool enabled();

    // False when the host cannot run generated code (no WebAssembly compiler
    // off the main thread, a function table that cannot grow, an interpreter
    // whose decoder this recompiler does not recognise). Known after the first
    // time slice with the switch on.
    bool available();

    struct counters {
        std::uint64_t regions = 0; // compiled since the start
        std::uint64_t region_insts = 0;
        std::uint64_t module_bytes = 0;
        std::uint64_t compile_us = 0; // translation and the host's compilation
        std::uint64_t compile_us_max = 0; // the longest single region
        std::uint64_t refused = 0; // blocks nothing could be compiled for
        std::uint64_t failed = 0; // modules the host rejected
        std::uint64_t deferred = 0; // compilations put off to a later slice
        std::uint64_t flushes = 0;
        std::uint64_t live = 0; // functions in the table now
        std::uint64_t calls = 0; // entries from the interpreter
        std::uint64_t insts = 0; // guest instructions run in compiled code
    };

    counters totals();

    // Entries of exit_counts(): the interpreter's decoder indices, then these.
    constexpr std::size_t EXIT_SLOTS = 320;
    const std::uint32_t *exit_counts();

    struct state;

    void slice_begin(ARMul_State *cpu);
    void slice_end(ARMul_State *cpu);
    void destroy(ARMul_State *cpu);

    bool hot(ARMul_State *cpu, block_header *h, std::uint32_t &num_instrs);
    bool run(ARMul_State *cpu, block_header *h, std::uint32_t &num_instrs);

    extern std::uint32_t g_threshold;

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
            return false;
        }
        return hot(cpu, h, num_instrs);
    }
}

#endif
