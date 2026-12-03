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

#pragma once

#include <cpu/dyncom/wasmjit/wasmjit.h>

#if EKA2L1_DYNCOM_WASMJIT

#include "emitter.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace eka2l1::arm::wasmjit {
    // Where generated code finds the processor: absolute addresses in the
    // emulator's own memory, fixed for the life of a core.
    struct layout {
        std::uint32_t cpu; // the ARMul_State, first argument of the helper
        std::uint32_t reg; // Reg[0]
        std::uint32_t nflag, zflag, cflag, vflag, tflag;
        std::uint32_t cpsr;
        std::uint32_t num_to_execute; // NumInstrsToExecute, 64 bits
        std::uint32_t tlb; // the data TLB's first entry
        std::uint32_t page_bits;
        std::uint32_t exit_counts; // settings::count_exits: EXIT_SLOTS words

        // The runtime's page table (settings::page_table), or 0: for every
        // page of the guest's address space two words, for reading and for
        // writing. An even word is what to add to a guest address in the
        // page to have the host's; an odd one says to ask the helper.
        std::uint32_t pages;

        // For going from one function straight to the next (settings::link):
        // the runtime's table of blocks that have code (16 bytes an entry:
        // key, address space, table slot, block number), how many there are,
        // and three words: the address space, what it
        // contributes to an entry's index, and a count of such steps. `map`
        // is 0 where that cannot be done (a host without tail calls).
        std::uint32_t map;
        std::uint32_t map_bits; // 1 << map_bits entries
        std::uint32_t asid;
        std::uint32_t asid_mix;
        std::uint32_t linked;
    };

    struct region {
        module_function function;

        struct entry {
            std::uint32_t key; // the block's address, bit 0 set for Thumb
            std::uint32_t blk;
        };
        // The blocks execution may start at, the region's first one included.
        std::vector<entry> entries;
        std::uint32_t entry_blk = 0;
        std::uint32_t insts = 0;
        std::uint32_t blocks = 0;
        // The 4 KB pages of guest code it was made from, and the stretches
        // of it (first byte, byte after), merged.
        std::vector<std::uint32_t> pages;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> spans;
    };

    // Compiles the region that starts at the block `key` (its address, with
    // bit 0 set when it is Thumb code) in the processor's current address
    // space. False when not even the first instruction can be compiled.
    // `compiled` says whether the block with a key has code already: the
    // region then ends there and leaves to that code, so that guest code is
    // compiled once and not again in every region that reaches it.
    bool compile_region(ARMul_State *cpu, std::uint32_t key, const layout &where, const settings &limits,
        const std::function<bool(std::uint32_t)> &compiled, region &out);

    // Whether the interpreter's decoder still numbers instructions the way
    // this recompiler assumes.
    bool decoder_matches();

    // In arm_dyncom_interpreter.cpp: whether the interpreter puts its bulk
    // loop step in front of a Thumb block that starts at `pc`.
    bool interpreter_accelerates(ARMul_State *cpu, std::uint32_t pc);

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
        MIX_FLAGS = 317 // times C and V were worked out because a block ended
    };
}

#endif
