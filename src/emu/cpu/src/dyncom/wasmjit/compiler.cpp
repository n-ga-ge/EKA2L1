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

// From guest code to one WebAssembly function.
//
// Every instruction does here what its handler in arm_dyncom_interpreter.cpp
// does, quirks included: the interpreter is the reference, and
// tools/wasm-spike/difftest holds the two against each other. An instruction
// is classified by the interpreter's own decoder (decode_arm_instruction, and
// TranslateThumbInstruction for Thumb), so both always agree on what a word
// is; only the fields are read here again.
//
// The shape of a function, for a region of N blocks sorted by address:
//
//   (func (param $n i32) (param $blk i32) (result i32)
//     read the slice's budget; load the registers and flags the region reads
//     block $link block $exit
//       loop $head
//         block $bN-1 ... block $b1 block $b0
//           br_table $b0 $b1 ... (local.get $blk)
//         end                       ;; $b0
//         code of block 0
//         end                       ;; $b1
//         code of block 1
//         ...
//       end
//     end
//     store the registers written, Reg[15] and the flags
//     end                           ;; $link
//     go on in the function that has the block at Reg[15], or return $n)
//
// A branch to a later block is a `br` to that block's label. A branch to an
// earlier block (or to itself) sets $blk and goes round $head; before it does,
// it reads the slice's budget again, which is also how a stop asked for by
// another thread is seen. $n is the number of guest instructions run in the
// slice, as the interpreter counts them; a block starts by checking that the
// budget has room for all of it, and leaves to the interpreter when not, so a
// slice ends at the same instruction as it does interpreted. Registers live
// in locals for the length of the function: the ones it reads or writes are
// loaded at entry, and the ones it writes are stored at the one way out
// ($exit), with Reg[15] and the flags. Nothing reads the state in between: a
// memory access that the TLB cannot serve asks the helper, which needs no
// register, and a stand-in, which works on the state, gets every register
// stored in front of its call.
//
// Flags: N and Z are two locals (N is the sign of one, Z is set when the other
// is zero), so setting them costs nothing. C and V are computed when something
// reads them or the block ends; until then the code generator only remembers,
// per block, which instruction they come from and keeps that instruction's
// operands in locals. A compare followed by a conditional instruction in the
// same block therefore becomes one comparison. (Leaving them owed across the
// end of a block, with a local that said from what, was tried and gained
// nothing: a host keeps what crosses a block's end in its stack frame, and
// the two operands and that local cost there what C and V cost.)
//
// Memory: a load or store finds its page in the runtime's page table
// (push_host_ptr). Two things make that cheaper where they apply. An access
// of two or four bytes asks one question first, whether the low bits of the
// page's word and of the address are all clear (settings::aligned_test). And
// the accesses of a block that go through one value of a base register with
// offsets close together, a function's variables in its stack frame or an
// object's fields, look the page up once (plan_groups, gen_group): in front
// of the first of them the group's local gets the host address of its lowest
// byte, and each access is then a load or store at an offset from that.
//
// What is rare is said to be rare (settings::branch_hints): the ways out to
// the interpreter, a page that has to be asked for, a slice that is over get
// a hint in the module's "metadata.code.branch_hint" section, and a host
// that reads it moves them out of the way.

#include "compiler.h"

#if EKA2L1_DYNCOM_WASMJIT

#include <cpu/arm_interface.h>
#include <cpu/dyncom/arm_dyncom_dec.h>
#include <cpu/dyncom/arm_dyncom_thumb.h>
#include <cpu/dyncom/standin.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <unordered_map>

namespace eka2l1::arm::wasmjit {
    namespace {
        using u32 = std::uint32_t;

        // Indices the interpreter's decoder gives (the order of its table).
        enum : int {
            IDX_BLX_IMM = 35,
            IDX_PLD = 37,
            IDX_STREX = 53,
            IDX_STREXB = 54,
            IDX_LDREX = 105,
            IDX_LDREXB = 109,
            IDX_LDREXH = 188,
            IDX_STREXH = 189,
            IDX_SXTB = 42,
            IDX_UXTB = 43,
            IDX_SXTH = 44,
            IDX_UXTH = 46,
            IDX_CPY = 48,
            IDX_BXJ = 95,
            IDX_CLZ = 96,
            IDX_BX = 98,
            IDX_BLX_REG = 100,
            IDX_CMP = 130,
            IDX_TST = 131,
            IDX_TEQ = 132,
            IDX_CMN = 133,
            IDX_SMULL = 134,
            IDX_UMULL = 135,
            IDX_UMLAL = 136,
            IDX_SMLAL = 137,
            IDX_MUL = 138,
            IDX_MLA = 139,
            IDX_MRS = 142,
            IDX_MSR = 143,
            IDX_AND = 144,
            IDX_BIC = 145,
            IDX_EOR = 147,
            IDX_ADD = 148,
            IDX_RSB = 149,
            IDX_RSC = 150,
            IDX_SBC = 151,
            IDX_ADC = 152,
            IDX_SUB = 153,
            IDX_ORR = 154,
            IDX_MVN = 155,
            IDX_MOV = 156,
            IDX_LDRSH = 159,
            IDX_STM = 160,
            IDX_LDM = 161,
            IDX_LDRSB = 162,
            IDX_LDRH = 164,
            IDX_STRH = 165,
            IDX_MSR_FIRST_IMM = 173, // five more rows of the decoder's table, all MSR
            IDX_MSR_LAST_IMM = 177,
            IDX_LDRB = 178,
            IDX_STRB = 179,
            IDX_LDR = 180,
            IDX_LDRCOND = 181,
            IDX_STR = 182,
            IDX_SWI = 195,
            IDX_BBL = 196,

            // Thumb branches, which the interpreter translates by hand.
            IDX_T_B = EXIT_THUMB_BRANCH,
            IDX_T_BCOND,
            IDX_T_BL1,
            IDX_T_BL2,
            IDX_T_BLX1,
            IDX_NONE = EXIT_UNDECODED
        };

        struct dinst {
            u32 pc;
            u32 w; // the ARM word, a Thumb instruction's ARM equivalent, or a raw Thumb branch
            std::uint16_t idx;
            std::uint8_t size;
            bool thumb; // the instruction set it is decoded in
            bool adr; // Thumb "ADD Rd, PC, #imm": reads the word-aligned PC
            bool ends; // the scan ended a block here
        };

        struct flow {
            bool ends = false;
            bool has_target = false; // a known target in the same instruction set
            bool falls = false; // may go on at the next instruction
            bool call = false; // execution is likely to come back to the next instruction
            u32 target = 0; // a block key: the address, with bit 0 set for Thumb
        };

        // A block's key: its address and, in bit 0, its instruction set. A
        // region may hold both; ARM code that calls Thumb code and gets
        // called back is the ordinary case on this phone.
        u32 key_of(const u32 pc, const bool thumb) {
            return thumb ? ((pc & ~1U) | 1U) : (pc & ~3U);
        }

        // Where a jump to `address` goes when its bit 0 chooses the
        // instruction set (BX and what loads R15), as a key.
        u32 key_of_interworking(const u32 address) {
            return key_of(address, address & 1);
        }

        u32 rotr32(const u32 v, u32 n) {
            n &= 31;
            return n ? ((v >> n) | (v << (32 - n))) : v;
        }

        u32 simm24(const u32 w) {
            return (w & 0x800000) ? ((0xFF000000U | (w & 0xFFFFFF)) << 2) : ((w & 0x7FFFFF) << 2);
        }

        u32 t_b_imm(const u32 t) {
            return ((t & 0x3FF) << 1) | ((t & 0x400) ? 0xFFFFF800U : 0);
        }

        u32 t_bcond_imm(const u32 t) {
            return ((t & 0x7F) << 1) | ((t & 0x80) ? 0xFFFFFF00U : 0);
        }

        u32 t_bl1_imm(const u32 t) {
            return ((t & 0x7FF) << 12) | ((t & 0x400) ? 0xFF800000U : 0);
        }

        u32 t_bl2_imm(const u32 t) {
            return (t & 0x7FF) << 1;
        }

        bool is_compare(const int idx) {
            return idx == IDX_CMP || idx == IDX_CMN || idx == IDX_TST || idx == IDX_TEQ;
        }

        // Data processing with a destination register.
        bool is_dp_rd(const int idx) {
            switch (idx) {
            case IDX_AND:
            case IDX_BIC:
            case IDX_EOR:
            case IDX_ADD:
            case IDX_RSB:
            case IDX_RSC:
            case IDX_SBC:
            case IDX_ADC:
            case IDX_SUB:
            case IDX_ORR:
            case IDX_MVN:
            case IDX_MOV:
            case IDX_CPY:
                return true;
            default:
                return false;
            }
        }

        bool is_msr(const int idx) {
            return idx == IDX_MSR || (idx >= IDX_MSR_FIRST_IMM && idx <= IDX_MSR_LAST_IMM);
        }

        // Whether gen_body() has code for instructions of this kind at all
        // (it may still refuse a form of them).
        bool has_code_for(const int idx);

        bool is_multiply(const int idx) {
            return idx >= IDX_SMULL && idx <= IDX_MLA;
        }

        flow classify(const dinst &d, const dinst *prev) {
            flow f;
            const u32 w = d.w;
            const bool conditional = (w >> 28) < 14;
            const bool pair = prev && prev->idx == IDX_T_BL1 && prev->pc + 2 == d.pc;

            switch (d.idx) {
            case IDX_T_B:
                f.ends = f.has_target = true;
                f.target = key_of(d.pc + 4 + t_b_imm(w), true);
                break;
            case IDX_T_BCOND:
                f.ends = f.has_target = f.falls = true;
                f.target = key_of(d.pc + 4 + t_bcond_imm(w), true);
                break;
            case IDX_T_BL2:
                f.ends = f.call = true;
                if (pair) {
                    f.has_target = true;
                    f.target = key_of(prev->pc + 4 + t_bl1_imm(prev->w) + t_bl2_imm(w), true);
                }
                break;
            case IDX_T_BLX1:
                f.ends = f.call = true;
                if (pair) {
                    f.has_target = true;
                    f.target = key_of(prev->pc + 4 + t_bl1_imm(prev->w) + t_bl2_imm(w), false);
                }
                break;
            case IDX_BLX_IMM:
                f.ends = f.call = true;
                if (!d.thumb) {
                    f.has_target = true;
                    f.target = key_of(d.pc + 8 + simm24(w) + (((w >> 24) & 1) << 1), true);
                }
                break;
            case IDX_NONE:
                f.ends = true;
                break;
            case IDX_BBL:
                f.ends = true;
                if (!d.thumb) {
                    f.has_target = true;
                    f.target = key_of(d.pc + 8 + simm24(w), false);
                }
                f.falls = conditional;
                f.call = (w >> 24) & 1;
                break;
            case IDX_BX:
            case IDX_BXJ:
                f.ends = true;
                f.falls = conditional;
                if ((w & 15) == 15) {
                    // "bx pc": to ARM, two instructions on.
                    f.has_target = true;
                    f.target = key_of_interworking(d.pc + 2 * d.size);
                }
                break;
            case IDX_BLX_REG:
                f.ends = f.call = true;
                f.falls = conditional;
                break;
            case IDX_SWI:
                f.ends = f.falls = true;
                break;
            case IDX_LDM:
                if (w & 0x8000) {
                    f.ends = true;
                    f.falls = conditional;
                }
                break;
            case IDX_LDR:
            case IDX_LDRCOND:
                if (((w >> 12) & 15) == 15) {
                    f.ends = true;
                    f.falls = conditional;
                }
                break;
            default:
                if (is_dp_rd(d.idx) && ((w >> 12) & 15) == 15) {
                    f.ends = true;
                    f.falls = conditional;
                }
                break;
            }

            return f;
        }

        // Whether an instruction's code never leaves the block where it is:
        // one that works on registers and flags alone and does not end the
        // block. (When the recompiler turns out to have no code for one,
        // the block ends in front of it like in front of any other.)
        bool stays_inside(const dinst &d) {
            if (d.ends) {
                return false;
            }
            switch (d.idx) {
            case IDX_CLZ:
            case IDX_SXTB:
            case IDX_SXTH:
            case IDX_UXTB:
            case IDX_UXTH:
                return true;
            default:
                return is_dp_rd(d.idx) || is_compare(d.idx) || is_multiply(d.idx);
            }
        }

        // The registers an instruction may write, as a mask. One this does
        // not know writes any of them.
        u32 writes_of(const dinst &d) {
            const u32 w = d.w;
            const int idx = d.idx;
            const int rd = (w >> 12) & 15;
            const int rn = (w >> 16) & 15;

            if (idx == IDX_NONE) {
                return 0xFFFF;
            }
            if (idx >= IDX_T_B) {
                return (idx == IDX_T_B || idx == IDX_T_BCOND) ? 0 : (1U << 14);
            }
            if (is_compare(idx) || is_msr(idx) || idx == IDX_PLD || idx == IDX_BX || idx == IDX_BXJ) {
                return 0;
            }
            if (is_dp_rd(idx)) {
                return 1U << rd;
            }
            if (is_multiply(idx)) {
                return (1U << rn) | ((idx == IDX_MUL || idx == IDX_MLA) ? 0 : (1U << rd));
            }
            switch (idx) {
            case IDX_LDR:
            case IDX_LDRCOND:
            case IDX_LDRB:
            case IDX_STR:
            case IDX_STRB: {
                const bool load = idx != IDX_STR && idx != IDX_STRB;
                const bool offset_only = (((w >> 24) & 15) == 5 || ((w >> 24) & 15) == 7) && !((w >> 21) & 1);
                return (load ? (1U << rd) : 0) | (offset_only ? 0 : (1U << rn));
            }
            case IDX_LDRH:
            case IDX_STRH:
            case IDX_LDRSB:
            case IDX_LDRSH: {
                const bool offset_only = ((w >> 24) & 15) == 1 && !((w >> 21) & 1);
                return (idx != IDX_STRH ? (1U << rd) : 0) | (offset_only ? 0 : (1U << rn));
            }
            case IDX_LDM:
            case IDX_STM:
                return (idx == IDX_LDM ? (w & 0xFFFF) : 0) | (((w >> 21) & 1) ? (1U << rn) : 0);
            case IDX_BBL:
            case IDX_BLX_REG:
            case IDX_BLX_IMM:
                return 1U << 14;
            case IDX_MRS:
            case IDX_CLZ:
            case IDX_SXTB:
            case IDX_SXTH:
            case IDX_UXTB:
            case IDX_UXTH:
                return 1U << rd;
            default:
                return 0xFFFF;
            }
        }

        // A load or store of the form [Rn, #offset] with nothing written
        // back, through a register other than R15: the base, the offset,
        // the bytes and the direction.
        bool simple_access(const dinst &d, int &rn, std::int32_t &offset, u32 &size, bool &write) {
            const u32 w = d.w;
            const int idx = d.idx;
            u32 imm = 0;

            switch (idx) {
            case IDX_LDR:
            case IDX_LDRCOND:
            case IDX_STR:
            case IDX_LDRB:
            case IDX_STRB:
                if (((w >> 24) & 15) != 5 || ((w >> 21) & 1)) {
                    return false;
                }
                imm = w & 0xFFF;
                break;
            case IDX_LDRH:
            case IDX_STRH:
            case IDX_LDRSB:
            case IDX_LDRSH:
                if (((w >> 24) & 15) != 1 || ((w >> 21) & 3) != 2) {
                    return false;
                }
                imm = ((w >> 4) & 0xF0) | (w & 15);
                break;
            default:
                return false;
            }

            rn = (w >> 16) & 15;
            const int rd = (w >> 12) & 15;
            if (rn == 15 || (rd == 15 && idx != IDX_LDR && idx != IDX_LDRCOND && idx != IDX_STR)) {
                return false;
            }
            offset = ((w >> 23) & 1) ? static_cast<std::int32_t>(imm) : -static_cast<std::int32_t>(imm);
            size = (idx == IDX_LDRB || idx == IDX_STRB || idx == IDX_LDRSB) ? 1 : (idx == IDX_LDRH || idx == IDX_STRH || idx == IDX_LDRSH) ? 2 : 4;
            write = idx == IDX_STR || idx == IDX_STRB || idx == IDX_STRH;
            return true;
        }

        // What registers hold as far as the block so far can tell: a constant
        // moved in, an address computed from R15, a word loaded from a place
        // known that way (read when the region is compiled). It is a guess,
        // made for one purpose: the target of a jump through a register or
        // through memory, which import stubs and calls between ARM and Thumb
        // are made of. The compiled jump compares the real target with the
        // guess, so a wrong guess costs a comparison and nothing else.
        struct known_regs {
            u32 valid = 0;
            u32 value[16] = {};

            bool has(const int r) const {
                return (valid >> r) & 1;
            }
        };

        enum result {
            R_OK,
            R_UNSUP, // not compiled: the interpreter takes this instruction
            R_END, // control left the block
            R_END_FALLS // control left the block or goes on at the next instruction
        };

        // The most access groups one block may have (settings::access_groups).
        constexpr u32 GROUPS_MOST = 8;

        // Locals. The five parameters come first (emitter.h, REGION_PARAMS).
        enum : u32 {
            L_N = 0, // guest instructions executed in the slice so far
            L_BLK = 1, // the block to go to
            L_PREM = 2, // settings::direct_steps: the room the slice has left, as the caller knows it
            L_PF = 3, // and the flags: N in bit 31, C in bit 0, V in bit 1
            L_PFZ = 4, // and Z: set when this is zero
            L_R0 = REGION_PARAMS, // .. r14
            L_FN = L_R0 + 15, // N is its sign bit
            L_FZ, // Z is set when it is zero
            L_FC, // 0 or 1
            L_FV, // 0 or 1
            L_FA, // operands and result of the instruction C and V are owed from
            L_FB,
            L_FR,
            L_FS, // the value a shifter's carry is a bit of
            L_XPC, // Reg[15] at the exit
            L_A, // a guest address
            L_P, // a TLB entry's offset, then a host address
            L_T0,
            L_T1,
            L_T2,
            L_STATE, // the address of Reg[0]: the state's fields are short offsets from it
            L_REM, // instructions the slice still has room for
            L_REM0, // what that was when the function was entered
            L_V, // the value a store writes
            L_LK, // settings::direct_steps: 0, or 1 when the function is left for an address known when it was compiled
            L_KEY, // and then that address as a block's key
            L_CND, // settings::select_conditions: whether a conditional instruction's condition holds
            L_G0, // and the next: the host address of an access group's lowest byte, or 0
            L_I32_END = L_G0 + GROUPS_MOST,
            L_L0 = L_I32_END, // i64
            L_I64_END
        };

        // The module's functions: the two imported helpers (the one that
        // finds a page, the one that runs a stand-in), then the regions.
        constexpr u32 FUNC_HELPER = 0; // the host's address of a guest address that is read
        constexpr u32 FUNC_STANDIN = 1;
        constexpr u32 FUNC_HELPER_WRITE = 2; // and of one that is written
        constexpr u32 FUNC_SYSTEM_CALL = 3; // a system call: (cpu, number, executed) -> room left
        constexpr u32 FUNC_EXCLUSIVE_READ = 4; // LDREX: (cpu | size, address) -> value
        constexpr u32 FUNC_EXCLUSIVE_WRITE = 5; // STREX: (cpu | size, address, value) -> status

        enum : std::uint8_t {
            F_N = 1,
            F_Z = 2,
            F_C = 4,
            F_V = 8
        };

        // Where C and V are, while a block is generated.
        struct flag_state {
            enum : std::uint8_t {
                MAT, // in L_FC / L_FV
                SUB, // of L_FA - L_FB = L_FR
                ADD, // of L_FA + L_FB (+ carry) = L_FR; C only without carry in
                BIT // C: bit `cbit` of L_FS
            };
            std::uint8_t c = MAT;
            std::uint8_t cbit = 0;
            std::uint8_t v = MAT;
            bool cmp = false; // N, Z, C and V are all those of L_FA - L_FB
        };

        struct shifter_carry {
            enum kind {
                SAME, // the C flag is left alone
                CONST,
                BIT, // bit `v` of L_FS
                LOCAL // local `v`
            };
            kind k = SAME;
            u32 v = 0;
        };

        using op = code_writer;

        class compiler {
        public:
            compiler(ARMul_State *cpu, const layout &where, const settings &limits,
                const std::function<bool(u32)> &compiled)
                : cpu_(cpu)
                , at_(where)
                , limits_(limits)
                , compiled_(compiled) {
            }

            bool build(u32 entry_key, region &out);

        private:
            struct block {
                u32 pc = 0;
                bool thumb = false;
                std::size_t first = 0;
                std::size_t count = 0;
                int label = 0;
                std::size_t compiled = 0; // instructions that got code
                bool standin = false; // a stand-in is called in front of it
            };

            // Accesses of one block through one value of a base register,
            // close together (settings::access_groups).
            struct access_group {
                int first; // the block's instruction it is looked up in front of
                int rn;
                u32 lo; // the lowest offset from the base
                u32 span; // bytes from there to the end of the highest access
                bool reads;
                bool writes;
                u32 local; // the host address of base + lo, or 0 when the accesses must each ask
                bool hoisted = false; // looked up at the block's start (settings::group_copies)
            };

            // What a block's code knows of the state at a point, for
            // compiling the rest of the block a second time from there
            // (settings::group_copies). Unlike a snapshot it leaves the code
            // and what the region as a whole reads and sets alone.
            struct copy_point {
                known_regs known;
                flag_state fs;
                u32 blk_loaded;
                u32 blk_def;
                u32 blk_dirty;
                u32 acc_bases;
                int in_cond;
            };

            struct snapshot {
                std::size_t size;
                std::size_t hints;
                int depth;
                flag_state fs;
                u32 regs_read;
                u32 blk_loaded;
                u32 blk_def;
                u32 blk_dirty;
                std::uint8_t fl_used;
                std::uint8_t fl_set;
                int in_cond;
            };

            ARMul_State *cpu_;
            bool thumb_ = false; // the instruction set of the block being read or generated
            known_regs known_;
            const layout &at_;
            const settings &limits_;
            const std::function<bool(u32)> &compiled_;

            std::vector<dinst> insts_;
            std::vector<block> blocks_;
            std::unordered_map<u32, int> block_of_key_;
            u32 max_pass_ = 0;

            // The calls to a known address: where to, and where the callee
            // comes back to, both as keys.
            struct call_site {
                u32 target;
                u32 back;
            };
            std::vector<call_site> calls_;

            code_writer c;
            int link_label_ = 0;
            u32 mode_ = 2; // where the registers are (settings::registers), for this region
            int exit_label_ = 0;
            int head_label_ = 0;
            u32 region_key_ = 0; // the key the region was asked for
            int cur_block_ = 0;

            flag_state fs_;
            u32 regs_read_ = 0; // registers whose value at entry the code may read
            u32 regs_written_ = 0; // registers the code may write: stored at the exit
            int copy_ = 0; // settings::group_copies: 0 one copy, 1 the copy with plain loads and stores, 2 the copy without the groups
            u32 acc_bases_ = 0; // registers an access of this block went through, unchanged since
            std::vector<std::pair<u32, u32>> standin_spans_; // code the stand-ins called in front of blocks rely on
            bool has_standin_ = false; // a stand-in is called: it wants every register in the state
            u32 blk_def_ = 0; // registers the block has written on every path so far
            u32 blk_loaded_ = 0; // registers the block has loaded from the state (settings::registers 2)
            bool late_ = false; // settings::late_stores, for this region
            u32 blk_dirty_ = 0; // registers whose local is newer than the state (late_)
            int select_local_ = -1; // the local a register write is to depend on (settings::select_conditions), or -1
            u32 select_conds_ = 0; // the conditions whose instructions are done without a branch (settings::select_conditions)
            int self_label_ = -1; // the running block's own loop (settings::self_loops), or -1
            u32 self_regs_ = 0; // and the registers that loop has in their locals all the time
            std::uint8_t fl_used_ = 0;
            std::uint8_t fl_set_ = 0;
            int in_cond_ = 0;
            std::vector<access_group> groups_; // of the block being generated
            std::vector<int> group_of_; // by instruction of that block: its group, or -1
            std::vector<u32> group_delta_; // and its offset from the group's lowest byte

            // Scan
            bool read_code(u32 addr, u32 &out);
            void decode(u32 pc, dinst &d);
            bool scan(u32 entry_key);
            bool accelerated(u32 pc);
            bool predicted_target(const dinst &d, u32 &value, bool &interworking);
            void track(const dinst &d);
            void plan_groups(const block &b);
            void gen_group(const access_group &g, const dinst &d);

            // State access
            u32 pc_value(const dinst &d, bool word_aligned) const;
            void push_state(code_writer &w) const;
            void get_reg(int r, const dinst &d, bool word_aligned = false);
            void set_reg(int r);
            void flush_regs(bool keep);
            bool self_loop(const block &b, u32 &touched, u32 &written);
            void gen_block_code(block &b);
            void gen_block_insts(block &b);
            void store_tflag_const(u32 v);
            void store_tflag_bit0(u32 local);

            // Flags
            void push_c();
            void push_v();
            void mat_c();
            void mat_v();
            void mat();
            void set_nz(u32 local);
            void push_cond(u32 cond);

            // Leaving
            void add_n(int executed);
            void count_exit(u32 slot);
            void count_exit(code_writer &w, u32 slot) const;

            void exit_at(int k, u32 pc, u32 slot);
            void exit_dyn(int executed);
            void goto_key(u32 key, int executed);
            void goto_pc(u32 target, int executed);
            void goto_return(u32 value_local, bool interworking, const dinst &d, int executed);
            void goto_predicted(u32 value_local, const dinst &d, int executed);

            // Instructions
            snapshot save() const;
            void restore(const snapshot &s);
            bool sets_flags(const dinst &d) const;
            bool carry_into_capture(const dinst &d) const;
            bool push_shifter(const dinst &d, bool want_carry, shifter_carry &sc);
            void push_host_ptr(bool write, int k, const dinst &d, u32 size = 4);
            result gen_inst(const dinst &d, int k, const dinst *prev);
            result gen_body(const dinst &d, int k);
            result gen_dp(const dinst &d, int k);
            result gen_multiply(const dinst &d);
            result gen_single(const dinst &d, int k);
            result gen_multiple(const dinst &d, int k);
            result gen_branch(const dinst &d, int k);
            result gen_extend(const dinst &d);
            result gen_status(const dinst &d, int k);
            void push_cpsr();
            int standin_at(u32 pc);
            void gen_standin(const block &b, int standin);
            void gen_division(const block &b, int standin);
            result gen_system_call(const dinst &d, int k);
            result gen_exclusive(const dinst &d);
            void gen_block(int index);
        };

        // ---------------------------------------------------------------
        // Scan: which instructions, and which of them start a block
        // ---------------------------------------------------------------

        bool compiler::read_code(const u32 addr, u32 &out) {
            if (const std::uint8_t *p = cpu_->mem_cache_->lookup(addr)) {
                std::memcpy(&out, p, sizeof(out));
                return true;
            }

            // Unlike ARMul_State::ReadCode this raises nothing: code that is
            // not there is not compiled, and the interpreter faults on it when
            // execution really gets there.
            core *parent = cpu_->parent();
            return parent && parent->read_code && parent->read_code(addr, &out);
        }

        void compiler::decode(const u32 pc, dinst &d) {
            d.pc = pc;
            d.w = 0;
            d.idx = IDX_NONE;
            d.size = thumb_ ? 2 : 4;
            d.thumb = thumb_;
            d.adr = false;
            d.ends = false;

            // The interpreter puts a hook instruction in front of a hooked
            // address. Such an address ends compiled code, so the hook runs
            // there as it always did.
            if (!cpu_->hook_addrs.empty() && std::binary_search(cpu_->hook_addrs.begin(), cpu_->hook_addrs.end(), pc & ~1U)) {
                return;
            }

            u32 word = 0;
            if (!read_code(pc & ~3U, word)) {
                return;
            }

            if (thumb_) {
                const u32 t = GetThumbInstruction(word, pc);
                u32 arm = 0;
                u32 size = 0;
                const ThumbDecodeStatus status = TranslateThumbInstruction(pc, word, &arm, &size);

                if (status == ThumbDecodeStatus::BRANCH) {
                    d.w = t;
                    switch ((t & 0xF800) >> 11) {
                    case 26:
                    case 27:
                        d.idx = IDX_T_BCOND;
                        break;
                    case 28:
                        d.idx = IDX_T_B;
                        break;
                    case 29:
                        d.idx = IDX_T_BLX1;
                        break;
                    case 30:
                        d.idx = IDX_T_BL1;
                        break;
                    case 31:
                        d.idx = IDX_T_BL2;
                        break;
                    default:
                        break;
                    }
                    return;
                }

                if (status == ThumbDecodeStatus::UNDEFINED) {
                    return;
                }

                d.w = arm;
                d.adr = ((t & 0xF800) >> 11) == 20;
            } else {
                d.w = word;
            }

            int idx = 0;
            if (decode_arm_instruction(d.w, &idx) == ARMDecodeStatus::SUCCESS) {
                d.idx = static_cast<std::uint16_t>(idx);
            }
        }

        // Whether the interpreter attaches its bulk loop step to a block that
        // starts at `pc`: such a block stays interpreted. The interpreter's
        // analyser reads code through a path that can fault, so it is only
        // asked about a loop that is readable to its end: up to 24
        // instructions that close with a BNE back to `pc`.
        bool compiler::accelerated(const u32 pc) {
            if (!thumb_) {
                return false;
            }

            u32 at = pc;
            for (int i = 0; i < 24; i++) {
                dinst d;
                decode(at, d);

                if (d.idx == IDX_T_BCOND) {
                    if (((d.w >> 8) & 15) != 1 || ((d.pc + 4 + t_bcond_imm(d.w)) & ~1U) != pc) {
                        return false;
                    }
                    return interpreter_accelerates(cpu_, pc);
                }

                if (d.idx >= IDX_T_B || classify(d, nullptr).ends) {
                    return false;
                }
                at += d.size;
            }

            return false;
        }

        // The word at a guest address, when it can be read without a fault.
        static bool peek32(ARMul_State *cpu, const u32 address, u32 &out) {
            if (const std::uint8_t *p = cpu->mem_cache_->lookup(address)) {
                std::memcpy(&out, p, sizeof(out));
                return true;
            }
            core *parent = cpu->parent();
            return parent && parent->read_32bit && parent->read_32bit(address, &out);
        }

        // The target of the jump `d` makes, as the registers known so far
        // suggest it.
        bool compiler::predicted_target(const dinst &d, u32 &value, bool &interworking) {
            const u32 w = d.w;
            const int rm = w & 15;

            switch (d.idx) {
            case IDX_BX:
            case IDX_BXJ:
            case IDX_BLX_REG:
                interworking = true;
                if (rm == 15 || !known_.has(rm)) {
                    return false;
                }
                value = known_.value[rm];
                return true;

            case IDX_CPY:
            case IDX_MOV:
                // mov pc, rm
                interworking = false;
                if (((w >> 12) & 15) != 15 || (w & (1U << 25)) || ((w >> 4) & 0xFF) != 0 || rm == 15 || !known_.has(rm)) {
                    return false;
                }
                value = known_.value[rm];
                return true;

            case IDX_LDR:
            case IDX_LDRCOND: {
                // ldr pc, [rn, #imm]
                interworking = true;
                const int rn = (w >> 16) & 15;
                if (((w >> 12) & 15) != 15 || ((w >> 24) & 15) != 5 || ((w >> 21) & 1)) {
                    return false;
                }
                u32 base = 0;
                if (rn == 15) {
                    base = pc_value(d, true);
                } else if (known_.has(rn)) {
                    base = known_.value[rn];
                } else {
                    return false;
                }
                const u32 address = ((w >> 23) & 1) ? base + (w & 0xFFF) : base - (w & 0xFFF);
                return peek32(cpu_, address, value);
            }

            default:
                return false;
            }
        }

        // Takes `d` into account in what the registers are known to hold.
        void compiler::track(const dinst &d) {
            const u32 w = d.w;
            const int idx = d.idx;
            const int rd = (w >> 12) & 15;
            const int rn = (w >> 16) & 15;
            const int rm = w & 15;
            const bool always = (w >> 28) >= 14;

            bool learnt = false;
            u32 value = 0;

            if (is_dp_rd(idx)) {
                const bool plain_register = !(w & (1U << 25)) && ((w >> 4) & 0xFF) == 0;
                if (always && (idx == IDX_MOV || idx == IDX_CPY)) {
                    if (w & (1U << 25)) {
                        value = rotr32(w & 0xFF, ((w >> 8) & 15) * 2);
                        learnt = true;
                    } else if (plain_register && rm == 15) {
                        value = pc_value(d, false);
                        learnt = true;
                    } else if (plain_register && known_.has(rm)) {
                        value = known_.value[rm];
                        learnt = true;
                    }
                } else if (always && idx == IDX_ADD && rn == 15 && (w & (1U << 25))) {
                    // An address made from R15.
                    value = pc_value(d, !d.thumb || d.adr) + rotr32(w & 0xFF, ((w >> 8) & 15) * 2);
                    learnt = true;
                }
            } else if (always && idx == IDX_LDR && ((w >> 24) & 15) == 5 && !((w >> 21) & 1) && (rn == 15 || known_.has(rn))) {
                const u32 base = rn == 15 ? pc_value(d, true) : known_.value[rn];
                learnt = peek32(cpu_, ((w >> 23) & 1) ? base + (w & 0xFFF) : base - (w & 0xFFF), value);
            }

            known_.valid &= ~writes_of(d);
            if (learnt && rd != 15) {
                known_.valid |= 1U << rd;
                known_.value[rd] = value;
            }
        }

        bool compiler::scan(const u32 entry_key) {
            // A place to go on at. `copy`: reached through a call, so its code
            // is taken even where another region has it already.
            struct item {
                u32 key;
                bool copy;
            };

            std::map<u32, dinst> seen; // by key: an address may be read in both instruction sets
            std::set<u32> leaders;
            std::deque<item> work{ { entry_key, false } };
            u32 copied = 0;

            while (!work.empty() && seen.size() < limits_.max_region_insts && leaders.size() < limits_.max_region_blocks) {
                const item from = work.front();
                work.pop_front();

                const bool copy = from.copy && copied < limits_.max_copied_insts;
                if (from.key != entry_key && !copy && compiled_(from.key)) {
                    // Somebody else's block: a branch there leaves the region.
                    continue;
                }

                if (!leaders.insert(from.key).second || seen.count(from.key)) {
                    // Known already; if it was inside a run of instructions,
                    // being a leader now splits that run.
                    continue;
                }

                thumb_ = from.key & 1;
                known_ = known_regs();
                u32 pc = from.key & ~1U;
                const dinst *prev = nullptr;

                for (u32 walked = 0; walked < limits_.max_block_insts; walked++) {
                    const u32 key = key_of(pc, thumb_);
                    if (seen.count(key)) {
                        leaders.insert(key);
                        break;
                    }
                    // A run of instructions is taken to its end even where
                    // another region begins in the middle of it. Regions
                    // begin wherever the interpreter happened to start a
                    // block (a time slice that ended inside a loop will do),
                    // and a loop cut in two there would leave compiled code
                    // and come back once per turn.
                    if (seen.size() >= limits_.max_region_insts) {
                        break;
                    }

                    dinst d;
                    decode(pc, d);
                    flow f = classify(d, prev);
                    d.ends = f.ends;
                    dinst &kept = (seen[key] = d);
                    if (from.copy) {
                        copied++;
                    }

                    if (f.ends) {
                        // A jump through a register or a word in memory goes,
                        // by the look of the block, to this address.
                        u32 guess = 0;
                        bool interworking = false;
                        if (!f.has_target && predicted_target(d, guess, interworking)) {
                            f.has_target = true;
                            f.target = interworking ? key_of_interworking(guess) : key_of(guess, thumb_);
                        }

                        // "mov lr, pc" in front of a jump is how ARM code
                        // without BLX calls through a register.
                        if (!thumb_ && !f.call && prev && prev->w == 0xE1A0E00FU && prev->pc + 4 == pc) {
                            f.call = true;
                        }

                        const u32 next = key_of(pc + d.size, thumb_);
                        if (f.has_target) {
                            work.push_back({ f.target, from.copy || f.call });
                            if (f.call) {
                                if (calls_.size() < 256) {
                                    calls_.push_back({ f.target, next });
                                }
                            } else if (!f.falls) {
                                // A block that calls go to and that jumps on
                                // (an import stub): whoever called it comes
                                // back from where it jumps to.
                                for (std::size_t q = 0, count = calls_.size(); q < count && calls_.size() < 256; q++) {
                                    if (calls_[q].target == from.key) {
                                        calls_.push_back({ f.target, calls_[q].back });
                                    }
                                }
                            }
                        }
                        if (f.falls || f.call) {
                            work.push_back({ next, from.copy });
                        }
                        break;
                    }

                    track(d);
                    prev = &kept;
                    pc += d.size;
                }
            }

            for (const u32 leader : leaders) {
                thumb_ = leader & 1;
                if (!seen.count(leader) || accelerated(leader & ~1U)) {
                    continue;
                }

                block b;
                b.pc = leader & ~1U;
                b.thumb = thumb_;
                b.first = insts_.size();

                u32 key = leader;
                for (;;) {
                    const auto it = seen.find(key);
                    if (it == seen.end()) {
                        break;
                    }
                    insts_.push_back(it->second);
                    b.count++;
                    if (it->second.ends) {
                        break;
                    }
                    key = key_of(it->second.pc + it->second.size, thumb_);
                    if (leaders.count(key)) {
                        break;
                    }
                }

                block_of_key_[leader] = static_cast<int>(blocks_.size());
                max_pass_ += static_cast<u32>(b.count);
                blocks_.push_back(b);
            }

            return block_of_key_.count(entry_key) != 0;
        }

        // Finds the block's access groups (settings::access_groups): loads
        // and stores of the form [Rn, #offset] through the same value of Rn
        // whose bytes lie within settings::group_span of each other.
        void compiler::plan_groups(const block &b) {
            groups_.clear();
            group_of_.assign(b.count, -1);
            group_delta_.assign(b.count, 0);
            if (!limits_.access_groups || !limits_.page_table || !at_.pages) {
                return;
            }
            const u32 page = 1U << at_.page_bits;
            const u32 span_most = std::min<u32>(std::max<u32>(limits_.group_span, 8), page / 2);
            const u32 copied_most = std::min<u32>(std::max<u32>(limits_.copied_span, 8), page / 2);
            // A block with a stand-in in front of it is not compiled twice
            // (gen_block_code), so none of its groups is looked up at its
            // start and none is wider than group_span: a group as wide as
            // copied_span that asks in front of every access lies in two
            // pages too often for that.
            const bool two_copies = limits_.group_copies && standin_at(b.pc) < 0;

            struct candidate {
                int k;
                int rn;
                u32 epoch; // how often the base was written before it
                std::int32_t offset;
                u32 size;
                bool write;
                bool cond; // made on a condition
            };
            std::vector<candidate> found;
            u32 epoch[16] = {};
            for (std::size_t k = 0; k < b.count; k++) {
                const dinst &d = insts_[b.first + k];
                candidate m{};
                if (simple_access(d, m.rn, m.offset, m.size, m.write)) {
                    m.k = static_cast<int>(k);
                    m.epoch = epoch[m.rn];
                    m.cond = !thumb_ && (d.w >> 28) < 14;
                    found.push_back(m);
                }
                // After the access: a load into its own base reads the old one.
                const u32 written = writes_of(d);
                for (int r = 0; r < 16; r++) {
                    epoch[r] += (written >> r) & 1;
                }
            }
            const std::size_t least = std::max<std::size_t>(limits_.group_least, 2);
            if (found.size() < least) {
                return;
            }

            std::sort(found.begin(), found.end(), [](const candidate &x, const candidate &y) {
                if (x.rn != y.rn) {
                    return x.rn < y.rn;
                }
                if (x.epoch != y.epoch) {
                    return x.epoch < y.epoch;
                }
                if (x.offset != y.offset) {
                    return x.offset < y.offset;
                }
                return x.k < y.k;
            });

            std::size_t from = 0;
            while (from < found.size()) {
                // As many as fit the span, from the lowest offset up.
                const candidate &lowest = found[from];
                std::int64_t end = 0;
                const auto run = [&](const u32 most) {
                    end = static_cast<std::int64_t>(lowest.offset) + lowest.size;
                    std::size_t to = from + 1;
                    while (to < found.size() && found[to].rn == lowest.rn && found[to].epoch == lowest.epoch
                        && static_cast<std::int64_t>(found[to].offset) + found[to].size - lowest.offset <= most) {
                        end = std::max<std::int64_t>(end, static_cast<std::int64_t>(found[to].offset) + found[to].size);
                        to++;
                    }
                    return to;
                };
                // settings::group_copies: a group through a register the
                // block has not written before it is looked up at the
                // block's start, and may be as wide as settings::copied_span;
                // but only one of whose accesses is made whenever the block
                // gets there. One whose accesses are all on a condition may
                // go through no page at all where they are not made (a null
                // pointer tested first), and would send the block to its
                // copy without groups every time; it is looked up in front
                // of its first access instead, as wide as group_span.
                const bool copyable = two_copies && lowest.epoch == 0;
                std::size_t to = run(copyable ? copied_most : span_most);
                bool hoisted = false;
                for (std::size_t i = from; copyable && i < to; i++) {
                    hoisted = hoisted || !found[i].cond;
                }
                if (copyable && !hoisted && copied_most != span_most) {
                    to = run(span_most);
                }
                if (to - from >= least && groups_.size() < GROUPS_MOST) {
                    access_group g{};
                    g.first = lowest.k;
                    g.rn = lowest.rn;
                    g.lo = static_cast<u32>(lowest.offset);
                    g.span = static_cast<u32>(end - lowest.offset);
                    g.local = L_G0 + static_cast<u32>(groups_.size());
                    g.hoisted = hoisted;
                    for (std::size_t i = from; i < to; i++) {
                        g.first = std::min(g.first, found[i].k);
                        g.reads = g.reads || !found[i].write;
                        g.writes = g.writes || found[i].write;
                        group_of_[found[i].k] = static_cast<int>(groups_.size());
                        group_delta_[found[i].k] = static_cast<u32>(found[i].offset - lowest.offset);
                    }
                    groups_.push_back(g);
                }
                from = to;
            }
        }

        // In front of a group's first access: the host address of its
        // lowest byte into the group's local, when the page table has the
        // page for every direction the group goes in and all its bytes lie
        // in that page; 0 otherwise. Nothing is asked and nothing can fail
        // here: an access of the group that finds 0 does what it would do
        // without a group. The page cannot be taken away between this and
        // the group's last access: the page table changes on the guest's own
        // thread (a system call that unmaps memory, a switch to another
        // thread), and a block's code makes no system call before its end.
        void compiler::gen_group(const access_group &g, const dinst &d) {
            const u32 bits = at_.page_bits;
            const u32 page = 1U << bits;

            count_exit(MIX_GROUP);
            get_reg(g.rn, d);
            if (g.lo) {
                c.i32c(g.lo);
                c.o(op::I32_ADD);
            }
            c.tee(L_A);
            c.i32c(bits);
            c.o(op::I32_SHR_U);
            c.i32c(3);
            c.o(op::I32_SHL);
            c.set(L_P);

            // A page that may be read and written has the same word for
            // both; one that may not be either has an odd one for it.
            c.get(L_P);
            c.i32_load(at_.pages + (g.reads ? 0 : 4));
            c.tee(L_T0);
            if (g.reads && g.writes) {
                c.get(L_P);
                c.i32_load(at_.pages + 4);
                c.o(op::I32_OR);
            }
            c.i32c(1);
            c.o(op::I32_AND);
            // Two branches that are hardly ever taken, not one value worked
            // out from both conditions: that is the shorter machine code.
            c.if_hint(false, T_I32);
            c.i32c(0);
            c.else_();
            c.get(L_A);
            c.i32c(page - 1);
            c.o(op::I32_AND);
            c.i32c(page - g.span);
            c.o(op::I32_GT_U);
            c.if_hint(false, T_I32);
            c.i32c(0);
            c.else_();
            c.get(L_A);
            c.get(L_T0);
            c.o(op::I32_ADD);
            c.end();
            c.end();
            c.set(g.local);
        }

        // ---------------------------------------------------------------
        // State access
        // ---------------------------------------------------------------

        // What reading R15 gives: CHECK_READ_REG15 and CHECK_READ_REG15_WA.
        u32 compiler::pc_value(const dinst &d, const bool word_aligned) const {
            return (word_aligned ? (d.pc & ~3U) : (d.pc & ~1U)) + 2 * d.size;
        }

        // The address of Reg[0], which the state's fields are short offsets
        // from: a constant (settings::direct_state), or the local that was
        // given it at entry.
        void compiler::push_state(code_writer &w) const {
            if (limits_.direct_state) {
                w.i32c(at_.reg);
            } else {
                w.get(L_STATE);
            }
        }

        void compiler::get_reg(const int r, const dinst &d, const bool word_aligned) {
            if (r == 15) {
                c.i32c(pc_value(d, word_aligned));
                return;
            }
            if (mode_ == 2) {
                // The block's first read of a register it has not written:
                // from the state. Inside a conditional instruction that is
                // not "the block has it" for what follows.
                if (!((blk_def_ | blk_loaded_) & (1U << r))) {
                    push_state(c);
                    c.i32_load(4 * r);
                    c.tee(L_R0 + r);
                    if (!in_cond_) {
                        blk_loaded_ |= 1U << r;
                    }
                    return;
                }
                c.get(L_R0 + r);
                return;
            }
            if (!(blk_def_ & (1U << r))) {
                regs_read_ |= 1U << r;
            }
            c.get(L_R0 + r);
        }

        // Pops the value into the register's local. The state gets it when
        // the function is left.
        void compiler::set_reg(const int r) {
            const u32 bit = 1U << r;
            if (select_local_ >= 0) {
                // A conditional instruction without a branch: the new
                // value where the condition holds, the register's own
                // otherwise (its local has it: gen_inst saw to that).
                c.get(L_R0 + r);
                c.get(static_cast<u32>(select_local_));
                c.select();
            }
            c.set(L_R0 + r);
            // settings::late_stores: the state gets it where the block is
            // left, if the local is good on every way there: a write that
            // always happens, or one on a condition to a register the block
            // has in its local anyway (then the local is right whether the
            // instruction ran or not). In a loop of its own only for the
            // registers the loop has loaded in front of it.
            const bool late = late_ && (!in_cond_ || ((blk_def_ | blk_loaded_) & bit)) && (self_label_ < 0 || (self_regs_ & bit));
            if (late) {
                blk_dirty_ |= bit;
            } else if (mode_ != 1) {
                push_state(c);
                c.get(L_R0 + r);
                c.i32_store(4 * r);
            }
            regs_written_ |= bit;
            acc_bases_ &= ~bit;
            if (!in_cond_) {
                blk_def_ |= bit;
            }
        }

        // settings::late_stores: the registers whose locals are newer than
        // the state go there. `keep`: on a way out beside the block's
        // straight path, which goes on with them still owed.
        void compiler::flush_regs(const bool keep) {
            for (int r = 0; r < 15; r++) {
                if (blk_dirty_ & (1U << r)) {
                    push_state(c);
                    c.get(L_R0 + r);
                    c.i32_store(4 * r);
                }
            }
            if (!keep) {
                blk_dirty_ = 0;
            }
        }

        void compiler::store_tflag_const(const u32 v) {
            push_state(c);
            c.i32c(v);
            c.i32_store(at_.tflag - at_.reg);
        }

        void compiler::store_tflag_bit0(const u32 local) {
            push_state(c);
            c.get(local);
            c.i32c(1);
            c.o(op::I32_AND);
            c.i32_store(at_.tflag - at_.reg);
        }

        // ---------------------------------------------------------------
        // Flags
        // ---------------------------------------------------------------

        void compiler::push_c() {
            switch (fs_.c) {
            case flag_state::SUB:
                c.get(L_FA);
                c.get(L_FB);
                c.o(op::I32_GE_U);
                break;
            case flag_state::ADD:
                c.get(L_FR);
                c.get(L_FA);
                c.o(op::I32_LT_U);
                break;
            case flag_state::BIT:
                c.get(L_FS);
                if (fs_.cbit) {
                    c.i32c(fs_.cbit);
                    c.o(op::I32_SHR_U);
                }
                c.i32c(1);
                c.o(op::I32_AND);
                break;
            default:
                fl_used_ |= F_C;
                c.get(L_FC);
                break;
            }
        }

        void compiler::push_v() {
            switch (fs_.v) {
            case flag_state::SUB:
                c.get(L_FA);
                c.get(L_FB);
                c.o(op::I32_XOR);
                c.get(L_FA);
                c.get(L_FR);
                c.o(op::I32_XOR);
                c.o(op::I32_AND);
                c.i32c(31);
                c.o(op::I32_SHR_U);
                break;
            case flag_state::ADD:
                c.get(L_FA);
                c.get(L_FR);
                c.o(op::I32_XOR);
                c.get(L_FB);
                c.get(L_FR);
                c.o(op::I32_XOR);
                c.o(op::I32_AND);
                c.i32c(31);
                c.o(op::I32_SHR_U);
                break;
            default:
                fl_used_ |= F_V;
                c.get(L_FV);
                break;
            }
        }

        void compiler::mat_c() {
            if (fs_.c != flag_state::MAT) {
                count_exit(MIX_FLAGS);
                push_c();
                c.set(L_FC);
                fs_.c = flag_state::MAT;
            }
        }

        void compiler::mat_v() {
            if (fs_.v != flag_state::MAT) {
                push_v();
                c.set(L_FV);
                fs_.v = flag_state::MAT;
            }
        }

        void compiler::mat() {
            mat_c();
            mat_v();
        }

        void compiler::set_nz(const u32 local) {
            c.get(local);
            c.tee(L_FN);
            c.set(L_FZ);
            fl_set_ |= F_N | F_Z;
        }

        // Pushes a value that is non-zero when the condition holds.
        void compiler::push_cond(const u32 cond) {
            const bool cmp = fs_.cmp;
            const auto compare = [&](const std::uint8_t opcode) {
                c.get(L_FA);
                c.get(L_FB);
                c.o(opcode);
            };
            const auto n_is_v = [&](const bool equal) {
                fl_used_ |= F_N;
                c.get(L_FN);
                c.i32c(31);
                c.o(op::I32_SHR_U);
                push_v();
                c.o(equal ? op::I32_EQ : op::I32_NE);
            };
            const auto z_clear = [&]() {
                fl_used_ |= F_Z;
                c.get(L_FZ);
                c.i32c(0);
                c.o(op::I32_NE);
            };
            const auto z_set = [&]() {
                fl_used_ |= F_Z;
                c.get(L_FZ);
                c.o(op::I32_EQZ);
            };

            switch (cond) {
            case 0: // EQ
                z_set();
                break;
            case 1: // NE
                z_clear();
                break;
            case 2: // CS
                push_c();
                break;
            case 3: // CC
                push_c();
                c.o(op::I32_EQZ);
                break;
            case 4: // MI
                fl_used_ |= F_N;
                c.get(L_FN);
                c.i32c(0);
                c.o(op::I32_LT_S);
                break;
            case 5: // PL
                fl_used_ |= F_N;
                c.get(L_FN);
                c.i32c(0);
                c.o(op::I32_GE_S);
                break;
            case 6: // VS
                push_v();
                break;
            case 7: // VC
                push_v();
                c.o(op::I32_EQZ);
                break;
            case 8: // HI
                if (cmp) {
                    compare(op::I32_GT_U);
                } else {
                    push_c();
                    z_clear();
                    c.o(op::I32_AND);
                }
                break;
            case 9: // LS
                if (cmp) {
                    compare(op::I32_LE_U);
                } else {
                    push_c();
                    c.o(op::I32_EQZ);
                    z_set();
                    c.o(op::I32_OR);
                }
                break;
            case 10: // GE
                if (cmp) {
                    compare(op::I32_GE_S);
                } else {
                    n_is_v(true);
                }
                break;
            case 11: // LT
                if (cmp) {
                    compare(op::I32_LT_S);
                } else {
                    n_is_v(false);
                }
                break;
            case 12: // GT
                if (cmp) {
                    compare(op::I32_GT_S);
                } else {
                    n_is_v(true);
                    z_clear();
                    c.o(op::I32_AND);
                }
                break;
            default: // LE
                if (cmp) {
                    compare(op::I32_LE_S);
                } else {
                    n_is_v(false);
                    z_set();
                    c.o(op::I32_OR);
                }
                break;
            }
        }

        // ---------------------------------------------------------------
        // Leaving a block
        // ---------------------------------------------------------------

        // A block takes its whole length off the budget where it starts.
        // Where it is left after `executed` instructions instead, the rest
        // goes back.
        void compiler::add_n(const int executed) {
            const int unused = static_cast<int>(blocks_[cur_block_].count) - executed;
            if (unused) {
                c.get(L_REM);
                c.i32c(static_cast<u32>(unused));
                c.o(op::I32_ADD);
                c.set(L_REM);
            }
        }

        void compiler::count_exit(const u32 slot) {
            count_exit(c, slot);
        }

        void compiler::count_exit(code_writer &w, const u32 slot) const {
            if (limits_.count_exits && slot < EXIT_SLOTS) {
                const u32 addr = at_.exit_counts + 4 * slot;
                w.i32c(0);
                w.i32c(0);
                w.i32_load(addr);
                w.i32c(1);
                w.o(op::I32_ADD);
                w.i32_store(addr);
            }
        }

        // Back to the interpreter in front of the block's instruction k, with
        // nothing of that instruction done.
        void compiler::exit_at(const int k, const u32 pc, const u32 slot) {
            const flag_state saved = fs_;
            mat();
            fs_ = saved;
            flush_regs(true);

            count_exit(slot);
            add_n(k);
            c.i32c(pc);
            c.set(L_XPC);
            c.br_label(exit_label_);
        }

        // Out with the new Reg[15] in L_XPC.
        void compiler::exit_dyn(const int executed) {
            count_exit(MIX_OUT_COMPUTED);
            mat();
            flush_regs(in_cond_ > 0);
            add_n(executed);
            c.br_label(exit_label_);
        }

        // On to the block with this key, inside the region when it is there.
        void compiler::goto_key(const u32 key, const int executed) {
            mat();
            // A block with a loop of its own goes round it with its
            // registers in their locals; every other way on wants them in
            // the state. (Inside a conditional instruction the other way
            // out still owes them.)
            const auto own = block_of_key_.find(key);
            const bool round = self_label_ >= 0 && own != block_of_key_.end() && own->second == cur_block_;
            if (!round) {
                flush_regs(in_cond_ > 0);
            }
            add_n(executed);

            // The state's Thumb flag is that of the running block at all
            // times, so that every way out finds it right.
            const bool to_thumb = key & 1;
            if (to_thumb != thumb_) {
                store_tflag_const(to_thumb ? 1 : 0);
            }

            const auto it = block_of_key_.find(key);
            if (it == block_of_key_.end()) {
                count_exit(MIX_OUT_KNOWN);
                if (limits_.direct_steps && limits_.link && at_.map) {
                    // The block's key is known here: the way out need not
                    // make it from the program counter and the Thumb flag.
                    c.i32c(1);
                    c.set(L_LK);
                    c.i32c(key);
                    c.set(L_KEY);
                }
                c.i32c(key & ~1U);
                c.set(L_XPC);
                c.br_label(exit_label_);
                return;
            }

            const int to = it->second;
            if (to > cur_block_) {
                c.br_label(blocks_[to].label);
                return;
            }

            // Backwards, round the loop, unless the processor was told to
            // stop meanwhile: another thread does that by setting the budget
            // in the state to zero.
            push_state(c);
            c.i64_load(at_.num_to_execute - at_.reg);
            c.o(op::I64_EQZ);
            c.if_hint(false);
            if (round) {
                flush_regs(true);
            }
            c.i32c(key & ~1U);
            c.set(L_XPC);
            c.br_label(exit_label_);
            c.end();

            count_exit(MIX_BACK);
            if (to == cur_block_) {
                count_exit(MIX_SELF);
                if (round) {
                    count_exit(MIX_LOOP);
                    c.br_label(self_label_);
                    return;
                }
            }
            c.i32c(static_cast<u32>(to));
            c.set(L_BLK);
            c.br_label(head_label_);
        }

        // The same for an address in the running block's instruction set.
        void compiler::goto_pc(const u32 target, const int executed) {
            goto_key(key_of(target, thumb_), executed);
        }

        // A jump to an address in a register or from the stack is, more often
        // than not, a function going back to its caller. Where the region has
        // the function and callers of it, the address is compared with their
        // return addresses first, and a match goes on inside the region
        // instead of leaving it. `value_local` holds the address as the
        // instruction got it; an interworking jump takes the instruction set
        // from its bit 0, so only an address that stays in this one matches.
        void compiler::goto_return(const u32 value_local, const bool interworking, const dinst &d, const int executed) {
            // The function this instruction is in starts, as far as anyone
            // can tell, at the nearest call target at or below it.
            const u32 here = key_of(d.pc, thumb_);
            u32 function = 0;
            bool found = false;
            for (const call_site &site : calls_) {
                if ((site.target & 1) == (here & 1) && site.target <= here && (!found || site.target > function)
                    && block_of_key_.count(site.target)) {
                    function = site.target;
                    found = true;
                }
            }
            if (!found) {
                return;
            }

            mat();
            flush_regs(in_cond_ > 0);
            int compared = 0;
            for (const call_site &site : calls_) {
                // A jump that keeps the instruction set can only go back to a
                // caller in the same one.
                if (site.target != function || !block_of_key_.count(site.back) || compared >= 3
                    || (!interworking && (site.back & 1) != (here & 1))) {
                    continue;
                }
                bool again = false;
                for (const call_site &before : calls_) {
                    if (&before == &site) {
                        break;
                    }
                    again = again || (before.target == function && before.back == site.back);
                }
                if (again) {
                    continue;
                }

                c.get(value_local);
                if (interworking) {
                    c.i32c(site.back);
                } else {
                    c.i32c(thumb_ ? ~1U : ~3U);
                    c.o(op::I32_AND);
                    c.i32c(site.back & ~1U);
                }
                c.o(op::I32_EQ);
                c.if_();
                goto_key(site.back, executed);
                c.end();
                compared++;
            }
        }

        // The jump's target as the block suggests it (see known_regs): when
        // that block is in the region and the real target is the same, on
        // inside the region.
        void compiler::goto_predicted(const u32 value_local, const dinst &d, const int executed) {
            u32 guess = 0;
            bool interworking = false;
            if (!predicted_target(d, guess, interworking)) {
                return;
            }
            const u32 key = interworking ? key_of_interworking(guess) : key_of(guess, thumb_);
            if (!block_of_key_.count(key)) {
                return;
            }

            mat();
            flush_regs(in_cond_ > 0);
            c.get(value_local);
            c.i32c(guess);
            c.o(op::I32_EQ);
            c.if_();
            goto_key(key, executed);
            c.end();
        }

        // ---------------------------------------------------------------
        // Instructions
        // ---------------------------------------------------------------

        compiler::snapshot compiler::save() const {
            return { c.d.size(), c.hints.size(), c.depth, fs_, regs_read_, blk_loaded_, blk_def_, blk_dirty_, fl_used_, fl_set_, in_cond_ };
        }

        void compiler::restore(const snapshot &s) {
            c.d.resize(s.size);
            c.hints.resize(s.hints);
            c.depth = s.depth;
            fs_ = s.fs;
            regs_read_ = s.regs_read;
            blk_loaded_ = s.blk_loaded;
            blk_def_ = s.blk_def;
            blk_dirty_ = s.blk_dirty;
            fl_used_ = s.fl_used;
            fl_set_ = s.fl_set;
            in_cond_ = s.in_cond;
        }

        bool compiler::sets_flags(const dinst &d) const {
            if (is_compare(d.idx)) {
                return true;
            }
            if (d.idx == IDX_CPY) {
                return false;
            }
            if (is_msr(d.idx)) {
                return true;
            }
            return (is_dp_rd(d.idx) || is_multiply(d.idx)) && ((d.w >> 20) & 1);
        }

        // An instruction that reads C and then captures new operands for C
        // and V: the old C has to be in its local first.
        bool compiler::carry_into_capture(const dinst &d) const {
            if (!sets_flags(d) || is_multiply(d.idx) || is_msr(d.idx)) {
                return false;
            }
            if (d.idx == IDX_ADC || d.idx == IDX_SBC || d.idx == IDX_RSC) {
                return true;
            }
            const u32 w = d.w;
            const bool rrx = !(w & (1U << 25)) && ((w >> 4) & 0xFF) != 0 && ((w >> 4) & 7) == 6 && ((w >> 7) & 31) == 0;
            return rrx;
        }

        // Pushes the shifter operand of a data processing instruction. With
        // want_carry it also says where the shifter's carry out is.
        bool compiler::push_shifter(const dinst &d, const bool want_carry, shifter_carry &sc) {
            const u32 w = d.w;
            sc = shifter_carry();

            if (w & (1U << 25)) {
                const u32 rot = (w >> 8) & 15;
                const u32 v = rotr32(w & 0xFF, rot * 2);
                c.i32c(v);
                if (rot) {
                    sc.k = shifter_carry::CONST;
                    sc.v = v >> 31;
                }
                return true;
            }

            const int rm = w & 15;
            if (((w >> 4) & 0xFF) == 0) {
                get_reg(rm, d);
                return true;
            }

            const u32 type = (w >> 5) & 3;
            const auto capture = [&](const u32 bit) {
                if (want_carry) {
                    c.tee(L_FS);
                    sc.k = shifter_carry::BIT;
                    sc.v = bit;
                }
            };

            if (!(w & 0x10)) {
                const u32 imm = (w >> 7) & 31;
                switch (type) {
                case 0: // LSL #imm, imm != 0
                    get_reg(rm, d);
                    capture(32 - imm);
                    c.i32c(imm);
                    c.o(op::I32_SHL);
                    break;
                case 1: // LSR #imm, 0 means 32
                    if (imm == 0) {
                        if (want_carry) {
                            get_reg(rm, d);
                            c.set(L_FS);
                            sc.k = shifter_carry::BIT;
                            sc.v = 31;
                        }
                        c.i32c(0);
                    } else {
                        get_reg(rm, d);
                        capture(imm - 1);
                        c.i32c(imm);
                        c.o(op::I32_SHR_U);
                    }
                    break;
                case 2: // ASR #imm, 0 means 32
                    get_reg(rm, d);
                    capture(imm ? imm - 1 : 31);
                    c.i32c(imm ? imm : 31);
                    c.o(op::I32_SHR_S);
                    break;
                default: // ROR #imm, 0 is RRX
                    if (imm == 0) {
                        push_c();
                        c.i32c(31);
                        c.o(op::I32_SHL);
                        get_reg(rm, d);
                        capture(0);
                        c.i32c(1);
                        c.o(op::I32_SHR_U);
                        c.o(op::I32_OR);
                    } else {
                        get_reg(rm, d);
                        capture(imm - 1);
                        c.i32c(imm);
                        c.o(op::I32_ROTR);
                    }
                    break;
                }
                return true;
            }

            if (w & 0x80) {
                return false; // no shifter operand has this form
            }

            // Shift by a register: only its low byte counts, and counts of 32
            // and more have results of their own. L_T0 is the count; the wide
            // intermediate keeps the bit that falls out as the carry.
            const int rs = (w >> 8) & 15;
            get_reg(rs, d);
            c.i32c(0xFF);
            c.o(op::I32_AND);
            c.set(L_T0);

            const auto clamped_count = [&](const u32 most) {
                c.get(L_T0);
                c.i32c(most);
                c.get(L_T0);
                c.i32c(most);
                c.o(op::I32_LT_U);
                c.select();
                c.o(op::I64_EXTEND_I32_U);
            };
            // The carry: the flag as it was for a count of zero, else the bit
            // just pushed.
            const auto carry_unless_zero = [&]() {
                c.set(L_T2);
                push_c();
                c.get(L_T2);
                c.get(L_T0);
                c.o(op::I32_EQZ);
                c.select();
                c.set(L_T1);
                sc.k = shifter_carry::LOCAL;
                sc.v = L_T1;
            };

            if (!want_carry && limits_.short_shifts && type != 3) {
                // Nobody asks for the carry: no wide intermediate. A left
                // or a logical right shift by 32 and more is zero, and the
                // host's own shift takes the count modulo 32; an arithmetic
                // right shift by 31 and more is the sign all over.
                get_reg(rm, d);
                if (type == 2) {
                    c.get(L_T0);
                    c.i32c(31);
                    c.get(L_T0);
                    c.i32c(31);
                    c.o(op::I32_LT_U);
                    c.select();
                    c.o(op::I32_SHR_S);
                } else {
                    c.get(L_T0);
                    c.o(type == 0 ? op::I32_SHL : op::I32_SHR_U);
                    c.i32c(0);
                    c.get(L_T0);
                    c.i32c(32);
                    c.o(op::I32_LT_U);
                    c.select();
                }
                return true;
            }

            switch (type) {
            case 0: // LSL: (rm as 64 bits) << min(count, 33); bit 32 is the carry
                get_reg(rm, d);
                c.o(op::I64_EXTEND_I32_U);
                clamped_count(33);
                c.o(op::I64_SHL);
                c.set(L_L0);
                if (want_carry) {
                    c.get(L_L0);
                    c.i64c(32);
                    c.o(op::I64_SHR_U);
                    c.o(op::I32_WRAP_I64);
                    c.i32c(1);
                    c.o(op::I32_AND);
                    carry_unless_zero();
                }
                c.get(L_L0);
                c.o(op::I32_WRAP_I64);
                break;
            case 1: // LSR: (rm << 1) >> min(count, 63); bit 0 is the carry
                get_reg(rm, d);
                c.o(op::I64_EXTEND_I32_U);
                c.i64c(1);
                c.o(op::I64_SHL);
                clamped_count(63);
                c.o(op::I64_SHR_U);
                c.set(L_L0);
                if (want_carry) {
                    c.get(L_L0);
                    c.o(op::I32_WRAP_I64);
                    c.i32c(1);
                    c.o(op::I32_AND);
                    carry_unless_zero();
                }
                c.get(L_L0);
                c.i64c(1);
                c.o(op::I64_SHR_U);
                c.o(op::I32_WRAP_I64);
                break;
            case 2: // ASR: the same with the sign, count at most 33
                get_reg(rm, d);
                c.o(op::I64_EXTEND_I32_S);
                c.i64c(1);
                c.o(op::I64_SHL);
                clamped_count(33);
                c.o(op::I64_SHR_S);
                c.set(L_L0);
                if (want_carry) {
                    c.get(L_L0);
                    c.o(op::I32_WRAP_I64);
                    c.i32c(1);
                    c.o(op::I32_AND);
                    carry_unless_zero();
                }
                c.get(L_L0);
                c.i64c(1);
                c.o(op::I64_SHR_S);
                c.o(op::I32_WRAP_I64);
                break;
            default: // ROR: by count mod 32; the carry is the result's top bit
                get_reg(rm, d);
                c.get(L_T0);
                c.o(op::I32_ROTR);
                if (want_carry) {
                    // Not through L_FS: the flag as it was may still be a bit of it.
                    c.tee(L_A);
                    c.i32c(31);
                    c.o(op::I32_SHR_U);
                    carry_unless_zero();
                    c.get(L_A);
                }
                break;
            }
            return true;
        }

        // Pushes the host address of the guest address in L_A, as the
        // interpreter's TLB gives it. On a miss the helper does what the
        // interpreter's slow path does to fill the TLB; where that finds no
        // page, the interpreter gets the instruction (and raises the fault).
        //
        // (Remembering the last pages in locals, in front of the TLB, was
        // tried: no faster where it hit, and slower where two pointers took
        // turns at one slot.)
        void compiler::push_host_ptr(const bool write, const int k, const dinst &d, const u32 size) {
            const u32 bits = at_.page_bits;
            const u32 mask = (1U << bits) - 1;
            // The helpers learn the access's size from the low bits of the
            // state's address, which is a multiple of four (runtime.cpp).
            const u32 size_code = size >= 8 ? 3 : size >= 4 ? 2 : size >= 2 ? 1 : 0;

            // Code that is rarely run needs no hints of its own: the host
            // takes everything behind a branch that is hinted unlikely for
            // rare, and a hint is four or five bytes of module.
            struct unhinted {
                code_writer &w;
                bool was;
                explicit unhinted(code_writer &writer)
                    : w(writer)
                    , was(writer.hinting) {
                    w.hinting = false;
                }
                ~unhinted() {
                    w.hinting = was;
                }
            };

            // Leaves the host address in L_P, or leaves the block.
            const auto ask = [&]() {
                const unhinted quiet(c);
                c.i32c(at_.cpu | size_code);
                c.get(L_A);
                c.call(write ? FUNC_HELPER_WRITE : FUNC_HELPER);
                c.tee(L_P);
                c.o(op::I32_EQZ);
                c.if_();
                exit_at(k, d.pc, EXIT_FAULT);
                c.end();
            };

            if (limits_.page_table && at_.pages) {
                // One load: the page's word in the runtime's table, which is
                // what to add to the guest address, or odd for "ask". Where
                // the helper is asked, L_P is made that too.
                c.get(L_A);
                c.i32c(bits);
                c.o(op::I32_SHR_U);
                c.i32c(3);
                c.o(op::I32_SHL);
                c.i32_load(at_.pages + (write ? 4 : 0));
                c.tee(L_P);
                const bool one_test = limits_.aligned_test && (size == 2 || size == 4);
                if (one_test) {
                    // One test for the common case (settings::aligned_test):
                    // a word that says "ask" is odd, and an address that is
                    // a multiple of the access's size stays in its page.
                    c.get(L_A);
                    c.o(op::I32_OR);
                    c.i32c(size - 1);
                    c.o(op::I32_AND);
                    c.if_hint(false);
                    c.get(L_P);
                }
                c.i32c(1);
                c.o(op::I32_AND);
                if (size > 1) {
                    // An access that runs into the next page is the TLB's
                    // and the memory system's to decide, as for the
                    // interpreter: the page table knows pages the TLB may
                    // have let go of, and the next page may be one the
                    // memory system refuses.
                    c.get(L_A);
                    c.i32c(mask);
                    c.o(op::I32_AND);
                    c.i32c((1U << bits) - size);
                    c.o(op::I32_GT_U);
                    c.o(op::I32_OR);
                }
                if (one_test) {
                    c.if_(); // inside a branch that is hinted already
                } else {
                    c.if_hint(false);
                }
                ask();
                c.get(L_P);
                c.get(L_A);
                c.o(op::I32_SUB);
                c.set(L_P);
                c.end();
                if (one_test) {
                    c.end();
                }
                c.get(L_A);
                c.get(L_P);
                c.o(op::I32_ADD);
                return;
            }

            c.get(L_A);
            c.i32c(bits - 4);
            c.o(op::I32_SHR_U);
            c.i32c(0x1FF0);
            c.o(op::I32_AND);
            c.tee(L_P);
            c.i32_load(at_.tlb + (write ? 4 : 0));
            c.get(L_A);
            c.i32c(~mask);
            c.o(op::I32_AND);
            c.o(op::I32_EQ);
            c.if_hint(true, T_I32);
            {
                c.get(L_P);
                c.i32_load(at_.tlb + 12);
                c.get(L_A);
                c.i32c(mask);
                c.o(op::I32_AND);
                c.o(op::I32_ADD);
            }
            c.else_();
            ask();
            c.get(L_P);
            c.end();
        }

        result compiler::gen_dp(const dinst &d, const int k) {
            const u32 w = d.w;
            const int idx = d.idx;
            const int rn = (w >> 16) & 15;
            const int rd = (w >> 12) & 15;
            const bool compare = is_compare(idx);
            const bool s = sets_flags(d);
            const bool to_pc = !compare && rd == 15;

            if (to_pc && idx != IDX_CPY && ((w >> 20) & 1)) {
                return R_UNSUP; // a return from an exception
            }

            // Rn as the handler reads it: R15 is the instruction's address
            // plus two instructions; ADD alone reads it word-aligned (always
            // in ARM, in Thumb only as "ADD Rd, PC, #imm").
            const auto push_rn = [&]() {
                get_reg(rn, d, idx == IDX_ADD && (!thumb_ || d.adr));
            };

            shifter_carry sc;
            // Leaves the result in the register (or in L_XPC), or in L_FR for
            // a compare.
            const auto finish = [&](const u32 result_local) {
                if (compare) {
                    c.set(result_local);
                } else if (to_pc) {
                    c.set(L_XPC);
                } else if (s) {
                    c.tee(result_local);
                    set_reg(rd);
                } else {
                    set_reg(rd);
                }
            };

            switch (idx) {
            case IDX_SUB:
            case IDX_CMP:
            case IDX_RSB:
            case IDX_ADD:
            case IDX_CMN: {
                const bool sub = idx != IDX_ADD && idx != IDX_CMN;
                if (idx == IDX_RSB) {
                    if (!push_shifter(d, false, sc)) {
                        return R_UNSUP;
                    }
                    if (s) {
                        c.tee(L_FA);
                    }
                    push_rn();
                } else {
                    push_rn();
                    if (s) {
                        c.tee(L_FA);
                    }
                    if (!push_shifter(d, false, sc)) {
                        return R_UNSUP;
                    }
                }
                if (s) {
                    c.tee(L_FB);
                }
                c.o(sub ? op::I32_SUB : op::I32_ADD);
                finish(L_FR);
                if (s) {
                    set_nz(L_FR);
                    fs_.c = fs_.v = sub ? flag_state::SUB : flag_state::ADD;
                    fs_.cmp = sub;
                    fl_set_ |= F_C | F_V;
                }
                break;
            }

            case IDX_ADC:
            case IDX_SBC:
            case IDX_RSC: {
                // AddWithCarry(a, b, C) with a = Rn or ~Rn and b = the
                // shifter operand or its complement.
                if (s) {
                    push_rn();
                    if (idx == IDX_RSC) {
                        c.i32c(~0U);
                        c.o(op::I32_XOR);
                    }
                    c.tee(L_FA);
                    c.o(op::I64_EXTEND_I32_U);
                    if (!push_shifter(d, false, sc)) {
                        return R_UNSUP;
                    }
                    if (idx == IDX_SBC) {
                        c.i32c(~0U);
                        c.o(op::I32_XOR);
                    }
                    c.tee(L_FB);
                    c.o(op::I64_EXTEND_I32_U);
                    c.o(op::I64_ADD);
                    push_c(); // in its local: see carry_into_capture
                    c.o(op::I64_EXTEND_I32_U);
                    c.o(op::I64_ADD);
                    c.tee(L_L0);
                    c.o(op::I32_WRAP_I64);
                    finish(L_FR);
                    set_nz(L_FR);
                    c.get(L_L0);
                    c.i64c(32);
                    c.o(op::I64_SHR_U);
                    c.o(op::I32_WRAP_I64);
                    c.set(L_FC);
                    fs_.c = flag_state::MAT;
                    fs_.v = flag_state::ADD;
                    fs_.cmp = false;
                    fl_set_ |= F_C | F_V;
                } else {
                    push_rn();
                    if (idx == IDX_RSC) {
                        c.i32c(~0U);
                        c.o(op::I32_XOR);
                    }
                    if (!push_shifter(d, false, sc)) {
                        return R_UNSUP;
                    }
                    if (idx == IDX_SBC) {
                        c.i32c(~0U);
                        c.o(op::I32_XOR);
                    }
                    c.o(op::I32_ADD);
                    push_c();
                    c.o(op::I32_ADD);
                    finish(L_FR);
                }
                break;
            }

            default: {
                // The logical ones: N and Z of the result, C of the shifter.
                const bool has_rn = idx != IDX_MOV && idx != IDX_MVN && idx != IDX_CPY;
                if (has_rn) {
                    push_rn();
                }
                if (!push_shifter(d, s, sc)) {
                    return R_UNSUP;
                }
                switch (idx) {
                case IDX_AND:
                case IDX_TST:
                    c.o(op::I32_AND);
                    break;
                case IDX_EOR:
                case IDX_TEQ:
                    c.o(op::I32_XOR);
                    break;
                case IDX_ORR:
                    c.o(op::I32_OR);
                    break;
                case IDX_BIC:
                    c.i32c(~0U);
                    c.o(op::I32_XOR);
                    c.o(op::I32_AND);
                    break;
                case IDX_MVN:
                    c.i32c(~0U);
                    c.o(op::I32_XOR);
                    break;
                default: // MOV, CPY
                    break;
                }
                finish(L_T2);
                if (s) {
                    set_nz(L_T2);
                    switch (sc.k) {
                    case shifter_carry::CONST:
                        c.i32c(sc.v);
                        c.set(L_FC);
                        fs_.c = flag_state::MAT;
                        break;
                    case shifter_carry::BIT:
                        fs_.c = flag_state::BIT;
                        fs_.cbit = static_cast<std::uint8_t>(sc.v);
                        break;
                    case shifter_carry::LOCAL:
                        c.get(sc.v);
                        c.set(L_FC);
                        fs_.c = flag_state::MAT;
                        break;
                    default:
                        break;
                    }
                    if (sc.k != shifter_carry::SAME) {
                        fl_set_ |= F_C;
                    }
                    fs_.cmp = false;
                }
                break;
            }
            }

            if (to_pc) {
                goto_return(L_XPC, false, d, k + 1);
                goto_predicted(L_XPC, d, k + 1);
                exit_dyn(k + 1);
                return R_END;
            }
            return R_OK;
        }

        result compiler::gen_multiply(const dinst &d) {
            const u32 w = d.w;
            const int rm = w & 15;
            const int rs = (w >> 8) & 15;
            const int r12 = (w >> 12) & 15; // Rn of MLA, RdLo of the long ones
            const int r16 = (w >> 16) & 15; // Rd, RdHi
            const bool s = (w >> 20) & 1;

            if (rm == 15 || rs == 15 || r16 == 15) {
                return R_UNSUP;
            }

            if (d.idx == IDX_MUL || d.idx == IDX_MLA) {
                if (d.idx == IDX_MLA && r12 == 15) {
                    return R_UNSUP;
                }
                get_reg(rm, d);
                get_reg(rs, d);
                c.o(op::I32_MUL);
                if (d.idx == IDX_MLA) {
                    get_reg(r12, d);
                    c.o(op::I32_ADD);
                }
                set_reg(r16);
                if (s) {
                    set_nz(L_R0 + r16);
                    fs_.cmp = false;
                }
                return R_OK;
            }

            if (r12 == 15 || r12 == r16) {
                return R_UNSUP;
            }

            const bool is_signed = d.idx == IDX_SMULL || d.idx == IDX_SMLAL;
            const std::uint8_t extend = is_signed ? op::I64_EXTEND_I32_S : op::I64_EXTEND_I32_U;
            get_reg(rm, d);
            c.o(extend);
            get_reg(rs, d);
            c.o(extend);
            c.o(op::I64_MUL);
            if (d.idx == IDX_UMLAL || d.idx == IDX_SMLAL) {
                get_reg(r16, d);
                c.o(op::I64_EXTEND_I32_U);
                c.i64c(32);
                c.o(op::I64_SHL);
                get_reg(r12, d);
                c.o(op::I64_EXTEND_I32_U);
                c.o(op::I64_OR);
                c.o(op::I64_ADD);
            }
            c.set(L_L0);
            c.get(L_L0);
            c.i64c(32);
            c.o(op::I64_SHR_U);
            c.o(op::I32_WRAP_I64);
            set_reg(r16);
            c.get(L_L0);
            c.o(op::I32_WRAP_I64);
            set_reg(r12);
            if (s) {
                // N is the high word's sign, Z needs both words zero.
                c.get(L_R0 + r16);
                c.set(L_FN);
                c.get(L_R0 + r16);
                c.get(L_R0 + r12);
                c.o(op::I32_OR);
                c.set(L_FZ);
                fl_set_ |= F_N | F_Z;
                fs_.cmp = false;
            }
            return R_OK;
        }

        // LDR, LDRB, STR, STRB and the halfword and signed loads and stores.
        result compiler::gen_single(const dinst &d, const int k) {
            const u32 w = d.w;
            const int idx = d.idx;
            const int rn = (w >> 16) & 15;
            const int rd = (w >> 12) & 15;
            const int rm = w & 15;
            const bool up = (w >> 23) & 1;
            const bool misc = idx == IDX_LDRH || idx == IDX_STRH || idx == IDX_LDRSB || idx == IDX_LDRSH;
            const bool load = idx != IDX_STR && idx != IDX_STRB && idx != IDX_STRH;
            const u32 top = (w >> 24) & 15;

            // The addressing mode, as GetAddressingOp() picks it.
            bool pre = false;
            bool writeback = false;
            bool reg_offset = false;
            u32 imm = 0;
            u32 shift_type = 0;
            u32 shift_imm = 0;

            if (misc) {
                const u32 form = (w >> 21) & 3; // bit 22: immediate, bit 21: write back
                if (top == 1) {
                    pre = true;
                    writeback = form & 1;
                    reg_offset = !(form & 2);
                } else if (top == 0 && !(form & 1)) {
                    writeback = true;
                    reg_offset = !(form & 2);
                } else {
                    return R_UNSUP;
                }
                imm = ((w >> 4) & 0xF0) | (w & 15);
            } else {
                const bool wbit = (w >> 21) & 1;
                switch (top) {
                case 5:
                    pre = true;
                    writeback = wbit;
                    break;
                case 4:
                    if (wbit) {
                        return R_UNSUP;
                    }
                    writeback = true;
                    break;
                case 7:
                    pre = true;
                    writeback = wbit;
                    reg_offset = true;
                    break;
                case 6:
                    if (wbit) {
                        return R_UNSUP;
                    }
                    writeback = true;
                    reg_offset = true;
                    break;
                default:
                    return R_UNSUP;
                }
                imm = w & 0xFFF;
                if (reg_offset) {
                    if (w & 0x10) {
                        return R_UNSUP;
                    }
                    shift_type = (w >> 5) & 3;
                    shift_imm = (w >> 7) & 31;
                    if (shift_type == 3 && shift_imm == 0) {
                        return R_UNSUP; // RRX
                    }
                }
            }

            if ((reg_offset && rm == 15) || (writeback && rn == 15)) {
                return R_UNSUP;
            }
            if (rd == 15 && idx != IDX_LDR && idx != IDX_LDRCOND && idx != IDX_STR) {
                return R_UNSUP;
            }

            const auto push_offset = [&]() {
                if (!reg_offset) {
                    c.i32c(imm);
                    return;
                }
                if (misc || (shift_type == 0 && shift_imm == 0)) {
                    get_reg(rm, d);
                    return;
                }
                switch (shift_type) {
                case 0:
                    get_reg(rm, d);
                    c.i32c(shift_imm);
                    c.o(op::I32_SHL);
                    break;
                case 1:
                    if (shift_imm == 0) {
                        c.i32c(0);
                    } else {
                        get_reg(rm, d);
                        c.i32c(shift_imm);
                        c.o(op::I32_SHR_U);
                    }
                    break;
                case 2:
                    get_reg(rm, d);
                    c.i32c(shift_imm ? shift_imm : 31);
                    c.o(op::I32_SHR_S);
                    break;
                default:
                    get_reg(rm, d);
                    c.i32c(shift_imm);
                    c.o(op::I32_ROTR);
                    break;
                }
            };
            const bool zero_offset = !reg_offset && imm == 0;
            const auto apply_offset = [&]() {
                if (!zero_offset) {
                    push_offset();
                    c.o(up ? op::I32_ADD : op::I32_SUB);
                }
            };

            count_exit(MIX_ACCESS);
            if (!reg_offset && rn != 15 && (acc_bases_ & (1U << rn))) {
                count_exit(MIX_ACCESS_AGAIN);
            }

            // In a group (plan_groups)? Then the group's local has the host
            // address, or 0 and the access finds its page as any other.
            int group = static_cast<std::size_t>(k) < group_of_.size() ? group_of_[k] : -1;
            // settings::group_copies: of a group looked up at the block's
            // start, an access is a plain load or store in the copy that runs
            // when all those pages were found, and one without a group in
            // the other copy.
            bool plain = false;
            if (group >= 0 && copy_ && groups_[group].hoisted) {
                if (copy_ == 2) {
                    group = -1;
                } else {
                    plain = true;
                }
            }

            // The address. R15 as a base reads word-aligned.
            const auto address = [&]() {
                get_reg(rn, d, true);
                if (pre) {
                    apply_offset();
                }
                c.set(L_A);
            };
            if (group < 0) {
                address();
            }
            if (!in_cond_ && rn != 15) {
                acc_bases_ |= 1U << rn; // a write of the base takes it back (set_reg)
            }

            // The handlers write the base back before they touch memory, and
            // a store reads its value after that. Here the page is looked up
            // first, so that leaving for the interpreter leaves nothing done.
            const auto write_base = [&]() {
                if (writeback && !zero_offset) {
                    c.get(L_A);
                    if (!pre) {
                        apply_offset();
                    }
                    set_reg(rn);
                }
            };

            const u32 access_size = (idx == IDX_LDRB || idx == IDX_STRB || idx == IDX_LDRSB) ? 1
                : (idx == IDX_LDRH || idx == IDX_STRH || idx == IDX_LDRSH) ? 2 : 4;
            const auto load_from = [&](const u32 offset) {
                switch (idx) {
                case IDX_LDRB:
                    c.i32_load8_u(offset);
                    break;
                case IDX_LDRSB:
                    c.i32_load8_s(offset);
                    break;
                case IDX_LDRH:
                    c.i32_load16_u(offset);
                    break;
                case IDX_LDRSH:
                    c.i32_load16_s(offset);
                    break;
                default:
                    c.i32_load(offset, 0);
                    break;
                }
            };
            const auto store_to = [&](const u32 offset) {
                switch (idx) {
                case IDX_STRB:
                    c.i32_store8(offset);
                    break;
                case IDX_STRH:
                    c.i32_store16(offset);
                    break;
                default:
                    c.i32_store(offset, 0);
                    break;
                }
            };

            if (load) {
                if (plain) {
                    count_exit(MIX_GROUPED);
                    c.get(groups_[group].local);
                    load_from(group_delta_[k]);
                } else if (group >= 0) {
                    const access_group &g = groups_[group];
                    c.get(g.local);
                    c.if_hint(true, T_I32);
                    count_exit(MIX_GROUPED);
                    c.get(g.local);
                    load_from(group_delta_[k]);
                    c.else_();
                    // As without a group. What this reads from the state is
                    // not the block's to keep: the other way did not read it.
                    in_cond_++;
                    const bool hinting = c.hinting;
                    c.hinting = false; // rare as a whole
                    count_exit(MIX_GROUP_MISS);
                    address();
                    push_host_ptr(false, k, d, access_size);
                    load_from(0);
                    c.hinting = hinting;
                    in_cond_--;
                    c.end();
                } else {
                    push_host_ptr(false, k, d, access_size);
                    load_from(0);
                }
                c.set(L_T0);
                write_base();
                if (rd == 15) {
                    // Bit 0 of the loaded address chooses the instruction set.
                    goto_return(L_T0, true, d, k + 1);
                    goto_predicted(L_T0, d, k + 1);
                    store_tflag_bit0(L_T0);
                    c.get(L_T0);
                    c.i32c(~1U);
                    c.o(op::I32_AND);
                    c.set(L_XPC);
                    exit_dyn(k + 1);
                    return R_END;
                }
                c.get(L_T0);
                set_reg(rd);
                return R_OK;
            }

            if (plain) {
                count_exit(MIX_GROUPED);
                c.get(groups_[group].local);
                get_reg(rd, d); // R15: the instruction's address plus two instructions
                store_to(group_delta_[k]);
                return R_OK;
            }
            if (group >= 0) {
                // A group's accesses write nothing back, so the value can be
                // read first (R15: the instruction's address plus two
                // instructions).
                const access_group &g = groups_[group];
                get_reg(rd, d);
                c.set(L_V);
                c.get(g.local);
                c.if_hint(true);
                count_exit(MIX_GROUPED);
                c.get(g.local);
                c.get(L_V);
                store_to(group_delta_[k]);
                c.else_();
                in_cond_++;
                const bool hinting = c.hinting;
                c.hinting = false; // rare as a whole
                count_exit(MIX_GROUP_MISS);
                address();
                push_host_ptr(true, k, d, access_size);
                c.get(L_V);
                store_to(0);
                c.hinting = hinting;
                in_cond_--;
                c.end();
                return R_OK;
            }

            push_host_ptr(true, k, d, access_size);
            c.set(L_P);
            write_base();
            c.get(L_P);
            get_reg(rd, d); // R15: the instruction's address plus two instructions
            store_to(0);
            return R_OK;
        }

        // LDM and STM without the S bit.
        result compiler::gen_multiple(const dinst &d, const int k) {
            const u32 w = d.w;
            const bool load = d.idx == IDX_LDM;
            const int rn = (w >> 16) & 15;
            const u32 list = w & 0xFFFF;
            const u32 count = static_cast<u32>(std::popcount(list));
            const bool writeback = (w >> 21) & 1;
            count_exit(MIX_TRANSFER);
            const u32 mode = (w >> 23) & 3; // bit 1: before, bit 0: up
            const u32 page = 1U << at_.page_bits;

            if (rn == 15 || count == 0 || 4 * count > page) {
                return R_UNSUP;
            }

            u32 start = 0;
            switch (mode) {
            case 1: // increment after
                start = 0;
                break;
            case 3: // increment before
                start = 4;
                break;
            case 0: // decrement after
                start = 4 - 4 * count;
                break;
            default: // decrement before
                start = 0U - 4 * count;
                break;
            }
            const u32 step = (mode & 1) ? 4 * count : 0U - 4 * count;

            get_reg(rn, d);
            if (start) {
                c.i32c(start);
                c.o(op::I32_ADD);
            }
            c.set(L_A);

            // The code after the page lookup, for words in one page (`split`
            // false: L_P is the host address of the first) or in two
            // (`split`: L_T2 and L_T1 are what to add to a guest address in
            // the first page and in the second, and L_T0 is where the second
            // begins).
            const auto write_base = [&]() {
                if (writeback) {
                    get_reg(rn, d);
                    c.i32c(step);
                    c.o(op::I32_ADD);
                    set_reg(rn);
                }
            };
            const auto push_word = [&](const bool split, const u32 slot) {
                if (!split) {
                    c.get(L_P);
                    return;
                }
                // The word's guest address, and the page's offset for it.
                c.get(L_A);
                if (slot) {
                    c.i32c(4 * slot);
                    c.o(op::I32_ADD);
                }
                c.get(L_T1);
                c.get(L_T2);
                c.get(L_A);
                if (slot) {
                    c.i32c(4 * slot);
                    c.o(op::I32_ADD);
                }
                c.get(L_T0);
                c.o(op::I32_GE_U);
                c.select();
                c.o(op::I32_ADD);
            };
            const auto words = [&](const bool split) {
                u32 slot = 0;
                if (!load) {
                    // The base is stored with the value it had before the
                    // write back, so the stores come first.
                    for (int i = 0; i < 16; i++) {
                        if (list & (1U << i)) {
                            push_word(split, slot);
                            if (i == 15) {
                                c.i32c(d.pc + 8);
                            } else {
                                get_reg(i, d);
                            }
                            c.i32_store(split ? 0 : 4 * slot, 0);
                            slot++;
                        }
                    }
                    write_base();
                    return R_OK;
                }

                // A loaded base replaces the written back one.
                write_base();
                for (int i = 0; i < 15; i++) {
                    if (list & (1U << i)) {
                        push_word(split, slot);
                        c.i32_load(split ? 0 : 4 * slot, 0);
                        set_reg(i);
                        slot++;
                    }
                }
                if (list & 0x8000) {
                    push_word(split, slot);
                    c.i32_load(split ? 0 : 4 * slot, 0);
                    c.set(L_XPC);
                    c.get(L_XPC);
                    c.set(L_T0);
                    goto_return(L_T0, true, d, k + 1);
                    store_tflag_bit0(L_T0);
                    c.get(L_T0);
                    c.i32c(~1U);
                    c.o(op::I32_AND);
                    c.set(L_XPC);
                    exit_dyn(k + 1);
                    return R_END;
                }
                return R_OK;
            };

            // All words in one page take one page lookup. Over a page
            // boundary each page is looked up first, before anything is
            // done, so that a page the memory system refuses leaves the
            // instruction to the interpreter with nothing done.
            if (!limits_.split_transfers) {
                c.get(L_A);
                c.i32c(page - 1);
                c.o(op::I32_AND);
                c.i32c(page - 4 * count);
                c.o(op::I32_GT_U);
                c.if_hint(false);
                exit_at(k, d.pc, EXIT_PAGE_CROSS);
                c.end();
                push_host_ptr(!load, k, d);
                c.set(L_P);
                return words(false);
            }

            if (list & 0x8000) {
                mat(); // both ways out leave the flags where the exit wants them
            }
            // The two pages' way first, which the common way does not wait
            // for: it is generated as if conditional (the registers it
            // writes are not taken for the block's), then jumps past the
            // common way, which the code after it is generated for.
            const int after = c.block();
            c.get(L_A);
            c.i32c(page - 1);
            c.o(op::I32_AND);
            c.i32c(page - 4 * count);
            c.o(op::I32_GT_U);
            c.if_hint(false);
            in_cond_++;
            {
                // With an address that is no multiple of four, the last word
                // may be all that reaches the second page, and the
                // interpreter then never looks that page up: it reads the
                // word through the first one. Looking it up here would put
                // it into the TLB, which shows where a page may only be
                // read (the interpreter writes such a page once the TLB has
                // it). Such a transfer is the interpreter's.
                c.get(L_A);
                c.i32c(3);
                c.o(op::I32_AND);
                c.if_();
                exit_at(k, d.pc, EXIT_PAGE_CROSS);
                c.end();
                count_exit(EXIT_PAGE_CROSS);
                push_host_ptr(!load, k, d);
                c.get(L_A);
                c.o(op::I32_SUB);
                c.set(L_T2);
                c.get(L_A);
                c.set(L_T1); // the first page's address, kept
                c.get(L_A);
                c.i32c(~(page - 1));
                c.o(op::I32_AND);
                c.i32c(page);
                c.o(op::I32_ADD);
                c.tee(L_T0);
                c.set(L_A);
                push_host_ptr(!load, k, d);
                c.get(L_T0);
                c.o(op::I32_SUB);
                c.get(L_T1);
                c.set(L_A);
                c.set(L_T1);
                if (words(true) != R_END) {
                    c.br_label(after);
                }
            }
            in_cond_--;
            c.end();
            push_host_ptr(!load, k, d);
            c.set(L_P);
            const result r = words(false);
            c.end();
            return r;
        }

        result compiler::gen_branch(const dinst &d, const int k) {
            const u32 w = d.w;

            switch (d.idx) {
            case IDX_BBL:
                if (thumb_) {
                    return R_UNSUP;
                }
                if ((w >> 24) & 1) {
                    c.i32c(d.pc + 4);
                    set_reg(14);
                }
                goto_pc((d.pc + 8 + simm24(w)) & ~3U, k + 1);
                return R_END;

            case IDX_BX:
            case IDX_BXJ: {
                const int rm = w & 15;
                if (rm == 15) {
                    // To ARM, two instructions on.
                    goto_key(key_of_interworking(d.pc + 2 * d.size), k + 1);
                    return R_END;
                }
                get_reg(rm, d);
                c.set(L_T0);
                goto_return(L_T0, true, d, k + 1);
                goto_predicted(L_T0, d, k + 1);
                store_tflag_bit0(L_T0);
                c.get(L_T0);
                c.i32c(~1U);
                c.o(op::I32_AND);
                c.set(L_XPC);
                exit_dyn(k + 1);
                return R_END;
            }

            case IDX_BLX_REG: {
                const int rm = w & 15;
                if (rm == 15) {
                    return R_UNSUP;
                }
                get_reg(rm, d);
                c.set(L_T0);
                c.i32c((d.pc + d.size) | (thumb_ ? 1U : 0U));
                set_reg(14);
                goto_predicted(L_T0, d, k + 1);
                store_tflag_bit0(L_T0);
                c.get(L_T0);
                c.i32c(~1U);
                c.o(op::I32_AND);
                c.set(L_XPC);
                exit_dyn(k + 1);
                return R_END;
            }

            case IDX_BLX_IMM:
                if (thumb_ || ((w >> 20) & 0xFF) == 0x12) {
                    return R_UNSUP;
                }
                c.i32c(d.pc + 4);
                set_reg(14);
                goto_key(key_of(d.pc + 8 + simm24(w) + (((w >> 24) & 1) << 1), true), k + 1);
                return R_END;

            default:
                return R_UNSUP;
            }
        }

        result compiler::gen_extend(const dinst &d) {
            const u32 w = d.w;
            const int rm = w & 15;
            const int rd = (w >> 12) & 15;
            if (rm == 15 || rd == 15) {
                return R_UNSUP;
            }

            get_reg(rm, d);
            if (d.idx == IDX_CLZ) {
                c.o(op::I32_CLZ);
                set_reg(rd);
                return R_OK;
            }

            const u32 rotate = 8 * ((w >> 10) & 3);
            if (rotate) {
                c.i32c(rotate);
                c.o(op::I32_ROTR);
            }
            switch (d.idx) {
            case IDX_SXTB:
                c.o(op::I32_EXTEND8_S);
                break;
            case IDX_SXTH:
                c.o(op::I32_EXTEND16_S);
                break;
            case IDX_UXTB:
                c.i32c(0xFF);
                c.o(op::I32_AND);
                break;
            default:
                c.i32c(0xFFFF);
                c.o(op::I32_AND);
                break;
            }
            set_reg(rd);
            return R_OK;
        }

        // The status register as the interpreter's SAVE_NZCVT leaves it: the
        // flags and the Thumb bit, which it otherwise keeps apart, put back
        // into the word. Needs C and V in their locals.
        void compiler::push_cpsr() {
            fl_used_ |= F_N | F_Z | F_C | F_V;
            push_state(c);
            c.i32_load(at_.cpsr - at_.reg);
            c.i32c(0x0FFFFFDFU | 0x20U);
            c.o(op::I32_AND);
            c.i32c(thumb_ ? ~0U : ~0x20U);
            c.o(op::I32_AND);
            if (thumb_) {
                c.i32c(0x20);
                c.o(op::I32_OR);
            }
            c.get(L_FN);
            c.i32c(0x80000000U);
            c.o(op::I32_AND);
            c.o(op::I32_OR);
            c.get(L_FZ);
            c.o(op::I32_EQZ);
            c.i32c(30);
            c.o(op::I32_SHL);
            c.o(op::I32_OR);
            c.get(L_FC);
            c.i32c(29);
            c.o(op::I32_SHL);
            c.o(op::I32_OR);
            c.get(L_FV);
            c.i32c(28);
            c.o(op::I32_SHL);
            c.o(op::I32_OR);
        }

        // MRS and MSR, as user mode code sees them.
        result compiler::gen_status(const dinst &d, const int k) {
            const u32 w = d.w;
            const bool spsr = (w >> 22) & 1;

            if (d.idx == IDX_MRS) {
                const int rd = (w >> 12) & 15;
                if (spsr || rd == 15) {
                    return R_UNSUP;
                }
                mat();
                push_cpsr();
                c.tee(L_T0);
                set_reg(rd);
                push_state(c);
                c.get(L_T0);
                c.i32_store(at_.cpsr - at_.reg);
                return R_OK;
            }

            if (spsr) {
                return R_OK; // user mode has no saved status register: nothing happens
            }

            // User mode may write the flags, Q and GE. The endianness bit is
            // its to write too, and that is the interpreter's business.
            if (w & (1U << 17)) {
                return R_UNSUP;
            }
            const u32 mask = (((w >> 19) & 1) ? 0xF8000000U : 0) | (((w >> 18) & 1) ? 0x000F0000U : 0);
            const int rm = w & 15;
            const bool immediate = (w >> 25) & 1;
            if (!immediate && rm == 15) {
                return R_UNSUP;
            }

            // The interpreter then sets the mode from the register's mode
            // bits. The kernel leaves those clear, and then nothing changes;
            // with anything else there it is the interpreter's business.
            push_state(c);
            c.i32_load(at_.cpsr - at_.reg);
            c.i32c(0x1F);
            c.o(op::I32_AND);
            c.if_hint(false);
            exit_at(k, d.pc, d.idx);
            c.end();

            mat();
            push_cpsr();
            if (mask) {
                c.i32c(~mask);
                c.o(op::I32_AND);
                if (immediate) {
                    c.i32c(rotr32(w & 0xFF, ((w >> 8) & 15) * 2) & mask);
                } else {
                    get_reg(rm, d);
                    c.i32c(mask);
                    c.o(op::I32_AND);
                }
                c.o(op::I32_OR);
            }
            c.set(L_T0);
            push_state(c);
            c.get(L_T0);
            c.i32_store(at_.cpsr - at_.reg);

            if (mask & 0xF0000000U) {
                c.get(L_T0);
                c.set(L_FN);
                c.get(L_T0);
                c.i32c(0x40000000U);
                c.o(op::I32_AND);
                c.o(op::I32_EQZ);
                c.set(L_FZ);
                c.get(L_T0);
                c.i32c(29);
                c.o(op::I32_SHR_U);
                c.i32c(1);
                c.o(op::I32_AND);
                c.set(L_FC);
                c.get(L_T0);
                c.i32c(28);
                c.o(op::I32_SHR_U);
                c.i32c(1);
                c.o(op::I32_AND);
                c.set(L_FV);
                fl_set_ |= F_N | F_Z | F_C | F_V;
            }
            fs_ = flag_state();
            return R_OK;
        }

        bool has_code_for(const int idx) {
            if (is_compare(idx) || is_dp_rd(idx) || is_multiply(idx) || is_msr(idx)) {
                return true;
            }
            switch (idx) {
            case IDX_MRS:
            case IDX_PLD:
            case IDX_LDREX:
            case IDX_LDREXB:
            case IDX_LDREXH:
            case IDX_STREX:
            case IDX_STREXB:
            case IDX_STREXH:
            case IDX_LDR:
            case IDX_LDRCOND:
            case IDX_STR:
            case IDX_LDRB:
            case IDX_STRB:
            case IDX_LDRH:
            case IDX_STRH:
            case IDX_LDRSB:
            case IDX_LDRSH:
            case IDX_LDM:
            case IDX_STM:
            case IDX_BBL:
            case IDX_BX:
            case IDX_BXJ:
            case IDX_BLX_REG:
            case IDX_BLX_IMM:
            case IDX_CLZ:
            case IDX_SXTB:
            case IDX_SXTH:
            case IDX_UXTB:
            case IDX_UXTH:
            case IDX_T_B:
            case IDX_T_BCOND:
            case IDX_T_BL1:
            case IDX_T_BL2:
            case IDX_T_BLX1:
                return true;
            default:
                return false;
            }
        }

        result compiler::gen_body(const dinst &d, const int k) {
            const int idx = d.idx;

            if (idx == IDX_MRS || is_msr(idx)) {
                return gen_status(d, k);
            }
            if (idx == IDX_PLD) {
                return R_OK; // a hint, which the interpreter does not take either
            }

            if (is_compare(idx) || is_dp_rd(idx)) {
                return gen_dp(d, k);
            }
            if (is_multiply(idx)) {
                return gen_multiply(d);
            }

            switch (idx) {
            case IDX_LDR:
            case IDX_LDRCOND:
            case IDX_STR:
            case IDX_LDRB:
            case IDX_STRB:
            case IDX_LDRH:
            case IDX_STRH:
            case IDX_LDRSB:
            case IDX_LDRSH:
                return gen_single(d, k);
            case IDX_LDM:
            case IDX_STM:
                return gen_multiple(d, k);
            case IDX_LDREX:
            case IDX_LDREXB:
            case IDX_LDREXH:
            case IDX_STREX:
            case IDX_STREXB:
            case IDX_STREXH:
                return gen_exclusive(d);
            case IDX_BBL:
            case IDX_BX:
            case IDX_BXJ:
            case IDX_BLX_REG:
            case IDX_BLX_IMM:
                return gen_branch(d, k);
            case IDX_CLZ:
            case IDX_SXTB:
            case IDX_SXTH:
            case IDX_UXTB:
            case IDX_UXTH:
                return gen_extend(d);
            default:
                return R_UNSUP;
            }
        }

        result compiler::gen_inst(const dinst &d, const int k, const dinst *prev) {
            // The Thumb branches.
            switch (d.idx) {
            case IDX_T_B:
                goto_pc((d.pc + 4 + t_b_imm(d.w)) & ~1U, k + 1);
                return R_END;

            case IDX_T_BCOND: {
                const u32 cond = (d.w >> 8) & 15;
                if (cond >= 14) {
                    return R_UNSUP;
                }
                push_cond(cond);
                mat();
                if (self_label_ < 0) {
                    // Both ways on want the registers in the state.
                    flush_regs(false);
                }
                c.if_();
                in_cond_++;
                goto_pc((d.pc + 4 + t_bcond_imm(d.w)) & ~1U, k + 1);
                in_cond_--;
                c.end();
                fs_.cmp = false;
                return R_END_FALLS;
            }

            case IDX_T_BL1:
                c.i32c(d.pc + 4 + t_bl1_imm(d.w));
                set_reg(14);
                return R_OK;

            case IDX_T_BL2:
                if (prev && prev->idx == IDX_T_BL1 && prev->pc + 2 == d.pc) {
                    // The pair as one call to a known address.
                    c.i32c((d.pc + 2) | 1);
                    set_reg(14);
                    goto_pc((prev->pc + 4 + t_bl1_imm(prev->w) + t_bl2_imm(d.w)) & ~1U, k + 1);
                } else {
                    get_reg(14, d);
                    c.i32c(t_bl2_imm(d.w));
                    c.o(op::I32_ADD);
                    c.set(L_XPC);
                    c.i32c((d.pc + 2) | 1);
                    set_reg(14);
                    exit_dyn(k + 1);
                }
                return R_END;

            case IDX_T_BLX1:
                if (prev && prev->idx == IDX_T_BL1 && prev->pc + 2 == d.pc) {
                    // The pair as one call to a known ARM address.
                    c.i32c((d.pc + 2) | 1);
                    set_reg(14);
                    goto_key(key_of(prev->pc + 4 + t_bl1_imm(prev->w) + t_bl2_imm(d.w), false), k + 1);
                    return R_END;
                }
                get_reg(14, d);
                c.i32c(t_bl2_imm(d.w));
                c.o(op::I32_ADD);
                c.i32c(~3U);
                c.o(op::I32_AND);
                c.set(L_XPC);
                c.i32c((d.pc + 2) | 1);
                set_reg(14);
                store_tflag_const(0);
                exit_dyn(k + 1);
                return R_END;

            case IDX_NONE:
                return R_UNSUP;

            case IDX_SWI:
                return gen_system_call(d, k);

            default:
                break;
            }

            // Everything else has a condition field; 14 and 15 both mean
            // "always" to the interpreter.
            const u32 cond = d.w >> 28;
            const bool conditional = cond < 14;
            const bool sets = sets_flags(d);

            if (carry_into_capture(d)) {
                mat_c();
            }
            if (conditional && (select_conds_ & (1U << cond)) && is_dp_rd(d.idx) && !sets && !d.ends && ((d.w >> 12) & 15) != 15) {
                // An instruction that works on registers alone, sets no
                // flags and does not end the block is done whatever the
                // condition, and what it writes is chosen by the condition:
                // a conditional move for the host where a branch would be
                // (gen_block says for which conditions of a block).
                const int rd = (d.w >> 12) & 15;
                push_cond(cond);
                c.set(L_CND);
                get_reg(rd, d);
                c.drop();
                select_local_ = L_CND;
                const result done = gen_body(d, k);
                select_local_ = -1;
                return done;
            }
            if (conditional) {
                push_cond(cond);
                if (sets || d.ends || d.idx == IDX_MRS) {
                    // Both ways out of the `if` must agree on where the flags
                    // are; a branch needs them in their locals anyway, and so
                    // does reading the status register.
                    mat();
                }
                if (d.ends && self_label_ < 0) {
                    // And on where the registers are: in the state, for
                    // the branch and for what follows it. (A block with a
                    // loop of its own stores them where it leaves the loop.)
                    flush_regs(false);
                }
                c.if_();
                in_cond_++;
            }
            const flag_state inside = fs_;

            result r = gen_body(d, k);
            if (r == R_UNSUP) {
                return r;
            }

            if (conditional) {
                if (sets) {
                    mat();
                    fs_.cmp = false;
                } else if (fs_.c != inside.c || fs_.v != inside.v || fs_.cbit != inside.cbit || fs_.cmp != inside.cmp) {
                    // Code that moved the flags on one of the two ways only
                    // would be wrong on the other. Nothing generates that;
                    // should something ever, the interpreter takes the
                    // instruction instead.
                    return R_UNSUP;
                }
                c.end();
                in_cond_--;
                if (r == R_END) {
                    r = R_END_FALLS;
                }
            }
            return r;
        }

        // A system call, as the interpreter's SWI does it (runtime.cpp,
        // system_call(): the budget rebased, the flags in the status
        // register, the call, the exclusive monitor cleared). The state has
        // the registers already (settings::registers 2); the flags and the
        // program counter of the next instruction go there first, and come
        // back from there after, as do the registers. Then the block ends
        // where the call left the program counter: an EKA1 kernel returns to
        // LR itself, which is the caller of the library stub the call is in,
        // and that caller is often in this region.
        result compiler::gen_system_call(const dinst &d, const int k) {
            if ((d.w >> 28) < 14 || !limits_.system_calls || mode_ == 1) {
                return R_UNSUP;
            }
            const u32 number = d.w & 0xFFFFFF;

            mat();
            flush_regs(false);
            add_n(k + 1);
            fl_used_ |= F_N | F_Z | F_C | F_V;
            push_state(c);
            c.get(L_FN);
            c.i32c(31);
            c.o(op::I32_SHR_U);
            c.i32_store(at_.nflag - at_.reg);
            push_state(c);
            c.get(L_FZ);
            c.o(op::I32_EQZ);
            c.i32_store(at_.zflag - at_.reg);
            push_state(c);
            c.get(L_FC);
            c.i32_store(at_.cflag - at_.reg);
            push_state(c);
            c.get(L_FV);
            c.i32_store(at_.vflag - at_.reg);
            push_state(c);
            c.i32c(d.pc + d.size);
            c.i32_store(4 * 15);

            // The instructions executed so far in the slice, this one too.
            c.i32c(at_.cpu);
            c.i32c(number);
            c.get(L_N);
            c.get(L_REM0);
            c.o(op::I32_ADD);
            c.get(L_REM);
            c.o(op::I32_SUB);
            c.call(FUNC_SYSTEM_CALL);
            // The room left, from the rebased budget; L_REM0 moves with it,
            // so that the count of instructions executed stays what it is.
            c.tee(L_T1);
            c.get(L_REM);
            c.o(op::I32_SUB);
            c.get(L_REM0);
            c.o(op::I32_ADD);
            c.set(L_REM0);
            c.get(L_T1);
            c.set(L_REM);

            push_state(c);
            c.i32_load(at_.nflag - at_.reg);
            c.i32c(31);
            c.o(op::I32_SHL);
            c.set(L_FN);
            push_state(c);
            c.i32_load(at_.zflag - at_.reg);
            c.o(op::I32_EQZ);
            c.set(L_FZ);
            push_state(c);
            c.i32_load(at_.cflag - at_.reg);
            c.set(L_FC);
            push_state(c);
            c.i32_load(at_.vflag - at_.reg);
            c.set(L_FV);
            fs_ = flag_state();
            blk_loaded_ = 0;
            blk_def_ = 0;
            if (mode_ == 0) {
                // The registers live in locals: all of them come back from
                // the state, which the call may have changed (so the
                // function loads them all at entry too).
                regs_read_ = 0x7FFFU;
                for (int r = 0; r < 15; r++) {
                    push_state(c);
                    c.i32_load(4 * r);
                    c.set(L_R0 + r);
                }
            }

            // On where the call left the program counter and the Thumb flag.
            push_state(c);
            c.i32_load(4 * 15);
            push_state(c);
            c.i32_load(at_.tflag - at_.reg);
            c.o(op::I32_OR);
            c.set(L_T0);
            goto_return(L_T0, true, d, static_cast<int>(blocks_[cur_block_].count));
            push_state(c);
            c.i32_load(4 * 15);
            c.set(L_XPC);
            c.br_label(exit_label_);
            return R_END;
        }

        // LDREX and STREX of a byte, a halfword or a word: the call the
        // interpreter makes to the exclusive monitor, made from compiled code
        // (runtime.cpp: exclusive_read, exclusive_write). The flags and the
        // instruction's address go to the state first, as they are there for
        // the interpreter's call.
        result compiler::gen_exclusive(const dinst &d) {
            const u32 w = d.w;
            const int rn = (w >> 16) & 15;
            const int rd = (w >> 12) & 15;
            const int rm = w & 15;
            const bool store = d.idx == IDX_STREX || d.idx == IDX_STREXB || d.idx == IDX_STREXH;
            const u32 size_code = (d.idx == IDX_LDREXB || d.idx == IDX_STREXB) ? 0 : (d.idx == IDX_LDREXH || d.idx == IDX_STREXH) ? 1 : 2;
            if (!limits_.exclusive || thumb_ || rn == 15 || rd == 15 || (store && rm == 15)) {
                return R_UNSUP;
            }

            const flag_state saved = fs_;
            mat();
            fs_ = saved;
            flush_regs(true);
            fl_used_ |= F_N | F_Z | F_C | F_V;
            push_state(c);
            c.get(L_FN);
            c.i32c(31);
            c.o(op::I32_SHR_U);
            c.i32_store(at_.nflag - at_.reg);
            push_state(c);
            c.get(L_FZ);
            c.o(op::I32_EQZ);
            c.i32_store(at_.zflag - at_.reg);
            push_state(c);
            c.get(L_FC);
            c.i32_store(at_.cflag - at_.reg);
            push_state(c);
            c.get(L_FV);
            c.i32_store(at_.vflag - at_.reg);
            push_state(c);
            c.i32c(d.pc);
            c.i32_store(4 * 15);

            c.i32c(at_.cpu | size_code);
            get_reg(rn, d);
            if (store) {
                get_reg(rm, d);
                c.call(FUNC_EXCLUSIVE_WRITE);
            } else {
                c.call(FUNC_EXCLUSIVE_READ);
            }
            set_reg(rd);
            return R_OK;
        }

        // The stand-in the interpreter would put in front of a block that
        // starts at `pc` (cpu/dyncom/standin.h: host code that does a hot
        // guest routine's work), or -1. The routine's code must be the code
        // the stand-in was made for; whether a hook lies in it is asked at
        // every call (standin::run).
        int compiler::standin_at(const u32 pc) {
            // The lookup goes by the instruction set the processor is in.
            const std::uint32_t was = cpu_->TFlag;
            cpu_->TFlag = thumb_ ? 1 : 0;
            const int found = standin::find(cpu_, pc);
            cpu_->TFlag = was;
            if (found >= 0 && !limits_.short_standins && standin::routine_at(static_cast<std::size_t>(found)).short_one) {
                // The routine compiled is quicker than a call of its stand-in.
                return -1;
            }
            return found;
        }

        // The ARM runtime's signed division (standin_routines.cpp has what
        // the routine does and leaves, way by way; this is the same
        // account as code of the function's own): r0 / r1 with a divide
        // instruction, the quotient in r0 and the remainder in r1 with their
        // signs, r2, r3 and r12 and the flags as the routine leaves them,
        // the instructions of the way it would have taken off the room, and
        // on at the caller. Only while the stand-ins are switched on and for
        // a divisor that is not zero; otherwise nothing is touched and the
        // stand-in's call follows, which leaves the routine to its own code.
        void compiler::gen_division(const block &b, const int found) {
            const dinst &first = insts_[b.first];
            // The unsigned entry takes its operands as they are and has no
            // way of its own for quotients under 2.
            const bool with_signs = standin::routine_at(static_cast<std::size_t>(found)).written_out == standin::WRITTEN_OUT_ARM_DIVISION;
            const u32 n = L_R0 + 0;
            const u32 d = L_R0 + 1;
            const auto shr_u = [&](const u32 local, const u32 by) {
                c.get(local);
                c.i32c(by);
                c.o(op::I32_SHR_U);
            };
            const auto negated_if = [&](const u32 value, const u32 when) {
                c.i32c(0);
                c.get(value);
                c.o(op::I32_SUB);
                c.get(value);
                c.get(when);
                c.select();
            };

            // The operands and the return address, for either way on.
            get_reg(0, first);
            c.drop();
            get_reg(1, first);
            c.drop();
            get_reg(14, first);
            c.drop();

            c.i32c(0);
            c.i32_load8_u(static_cast<u32>(reinterpret_cast<std::uintptr_t>(standin::switch_byte())));
            c.get(d);
            c.i32c(0);
            c.o(op::I32_NE);
            c.o(op::I32_AND);
            c.if_hint(true);
            in_cond_++;
            count_exit(MIX_WRITTEN_OUT);

            // The signs: the dividend's (L_XPC for now), whether the two
            // differ (L_FB), whether either is negative (L_FS). And the
            // magnitudes (L_A, L_P).
            if (with_signs) {
                shr_u(n, 31);
                c.set(L_XPC);
                c.get(n);
                c.get(d);
                c.o(op::I32_XOR);
                c.i32c(31);
                c.o(op::I32_SHR_U);
                c.set(L_FB);
                c.get(n);
                c.get(d);
                c.o(op::I32_OR);
                c.i32c(31);
                c.o(op::I32_SHR_U);
                c.set(L_FS);
                negated_if(n, L_XPC);
                c.set(L_A);
                c.i32c(0);
                c.get(d);
                c.o(op::I32_SUB);
                c.get(d);
                shr_u(d, 31);
                c.select();
                c.set(L_P);
            } else {
                c.i32c(0);
                c.set(L_XPC);
                c.i32c(0);
                c.set(L_FB);
                c.i32c(0);
                c.set(L_FS);
                c.get(n);
                c.set(L_A);
                c.get(d);
                c.set(L_P);
            }

            // Their quotient (L_T0) and remainder (L_T1).
            c.get(L_A);
            c.get(L_P);
            c.o(op::I32_DIV_U);
            c.set(L_T0);
            c.get(L_A);
            c.get(L_P);
            c.o(op::I32_REM_U);
            c.set(L_T1);

            // The instructions of the routine's way (L_V), and whether that
            // is the long way, which ends by setting the signs (L_FS).
            const auto below = [&](const u32 shift) {
                shr_u(L_A, shift);
                c.get(L_P);
                c.o(op::I32_LT_U);
            };
            const auto shifted_below = [&](const u32 by) {
                shr_u(L_A, 8);
                c.get(L_P);
                c.i32c(by);
                c.o(op::I32_SHL);
                c.o(op::I32_LT_U);
            };
            const auto long_way = [&](const u32 so_far) {
                // The divisor shifted up six bits at a time until the
                // quotient fits, then the rounds: 53, 77, 105 or 125 more.
                shifted_below(6);
                c.if_(T_I32);
                c.i32c(so_far + 53);
                c.else_();
                shifted_below(12);
                c.if_(T_I32);
                c.i32c(so_far + 77);
                c.else_();
                c.i32c(so_far + 105);
                c.i32c(so_far + 125);
                shifted_below(18);
                c.select();
                c.end();
                c.end();
            };
            if (with_signs) {
                c.get(L_FS);
                c.if_(T_I32);
                below(4);
                c.if_(T_I32);
                c.i32c(25);
                c.else_();
                below(8);
                c.if_(T_I32);
                c.i32c(39);
                c.else_();
                long_way(10);
                c.end();
                c.end();
                c.else_();
                below(1);
                c.if_(T_I32);
                c.i32c(9);
                c.else_();
                below(4);
                c.if_(T_I32);
                c.i32c(20);
                c.else_();
                below(8);
                c.if_(T_I32);
                c.i32c(34);
                c.else_();
                c.i32c(1);
                c.set(L_FS);
                long_way(11);
                c.end();
                c.end();
                c.end();
                c.end();
            } else {
                below(4);
                c.if_(T_I32);
                c.i32c(16);
                c.else_();
                below(8);
                c.if_(T_I32);
                c.i32c(30);
                c.else_();
                c.i32c(1);
                c.set(L_FS);
                long_way(7);
                c.end();
                c.end();
            }
            c.set(L_V);

            c.get(L_REM);
            c.get(L_V);
            c.o(op::I32_SUB);
            c.set(L_REM);

            // The diagnostics count it with the stand-in's calls.
            const standin::counters &counted = standin::counters_at(static_cast<std::size_t>(found));
            const u32 calls = static_cast<u32>(reinterpret_cast<std::uintptr_t>(&counted.calls.value));
            const u32 instructions = static_cast<u32>(reinterpret_cast<std::uintptr_t>(&counted.instructions.value));
            c.i32c(0);
            c.i32c(0);
            c.i64_load(calls);
            c.i64c(1);
            c.o(op::I64_ADD);
            c.i64_store(calls);
            c.i32c(0);
            c.i32c(0);
            c.i64_load(instructions);
            c.get(L_V);
            c.o(op::I64_EXTEND_I32_U);
            c.o(op::I64_ADD);
            c.i64_store(instructions);

            // r2: the quotient less its lowest bit. r12: half of what was
            // left before the last two steps, less the divisor.
            shr_u(L_T0, 1);
            set_reg(2);
            c.get(L_A);
            c.get(L_P);
            c.get(L_T0);
            c.i32c(~3U);
            c.o(op::I32_AND);
            c.o(op::I32_MUL);
            c.o(op::I32_SUB);
            c.i32c(1);
            c.o(op::I32_SHR_U);
            c.get(L_P);
            c.o(op::I32_SUB);
            set_reg(12);

            // The last trial subtraction: what was left before the last
            // step (L_FA) less the divisor, in L_FR; its overflow flag.
            c.get(L_A);
            c.get(L_P);
            c.get(L_T0);
            c.i32c(~1U);
            c.o(op::I32_AND);
            c.o(op::I32_MUL);
            c.o(op::I32_SUB);
            c.tee(L_FA);
            c.get(L_P);
            c.o(op::I32_SUB);
            c.set(L_FR);
            c.get(L_FA);
            c.get(L_P);
            c.o(op::I32_XOR);
            c.get(L_FA);
            c.get(L_FR);
            c.o(op::I32_XOR);
            c.o(op::I32_AND);
            c.i32c(31);
            c.o(op::I32_SHR_U);
            c.set(L_FV);

            c.get(L_FS);
            c.if_();
            // The long way: r3 all ones where the signs differ, its sign
            // and zero flags, the dividend's sign in the carry.
            c.i32c(0);
            c.get(L_FB);
            c.o(op::I32_SUB);
            set_reg(3);
            set_nz(L_R0 + 3);
            c.get(L_XPC);
            c.set(L_FC);
            negated_if(L_T1, L_XPC);
            set_reg(1);
            negated_if(L_T0, L_FB);
            set_reg(0);
            c.else_();
            // The short way: the subtraction's flags, r3 left alone.
            set_nz(L_FR);
            c.get(L_FA);
            c.get(L_P);
            c.o(op::I32_GE_U);
            c.set(L_FC);
            c.get(L_T1);
            set_reg(1);
            c.get(L_T0);
            set_reg(0);
            c.end();
            fl_set_ |= F_N | F_Z | F_C | F_V;
            fs_ = flag_state();

            // Back to whoever called, inside the function where that is.
            c.get(L_R0 + 14);
            c.set(L_T0);
            goto_return(L_T0, true, first, static_cast<int>(b.count));
            store_tflag_bit0(L_T0);
            c.get(L_T0);
            c.i32c(~1U);
            c.o(op::I32_AND);
            c.set(L_XPC);
            exit_dyn(static_cast<int>(b.count));
            in_cond_--;
            c.end();
            fs_ = flag_state();
        }

        // In front of the block's own code: call the stand-in, as the
        // interpreter's synthetic instruction does. It reads and leaves the
        // flags and the program counter in the state, so those go there
        // first (the registers are there already). Where it did the
        // routine's work, the function ends at once: the registers in its
        // locals are no longer the state's, and the state says where the
        // guest goes on. Where it declines, nothing has changed and the
        // block's code follows.
        void compiler::gen_standin(const block &b, const int found) {
            // The interpreter runs it when the slice has room for one more
            // instruction, whatever the routine's length.
            c.get(L_REM);
            c.i32c(1);
            c.o(op::I32_LT_S);
            c.if_hint(false);
            c.i32c(b.pc);
            c.set(L_XPC);
            c.br_label(exit_label_);
            c.end();

            if (limits_.written_out && limits_.direct_steps && mode_ == 2 && b.count && !thumb_
                && standin::routine_at(static_cast<std::size_t>(found)).written_out != 0
                && !standin::hooked(found, cpu_, b.pc)) {
                gen_division(b, found);
            }

            // A stand-in reads and writes the state: every register goes
            // there first (and is therefore loaded at entry, see build()).
            has_standin_ = mode_ == 1;
            // The routine's code is what the function relies on too: a
            // change to it must throw the function away (forget_code).
            for (const standin::stretch &part : standin::routine_at(found).code) {
                if (!part.length) {
                    break;
                }
                const u32 from = (b.pc & ~1U) + static_cast<u32>(part.offset);
                standin_spans_.emplace_back(from, from + part.length);
            }
            for (int r = 0; mode_ == 1 && r < 15; r++) {
                push_state(c);
                c.get(L_R0 + r);
                c.i32_store(4 * r);
            }

            fl_used_ |= F_N | F_Z | F_C | F_V;
            push_state(c);
            c.get(L_FN);
            c.i32c(31);
            c.o(op::I32_SHR_U);
            c.i32_store(at_.nflag - at_.reg);
            push_state(c);
            c.get(L_FZ);
            c.o(op::I32_EQZ);
            c.i32_store(at_.zflag - at_.reg);
            push_state(c);
            c.get(L_FC);
            c.i32_store(at_.cflag - at_.reg);
            push_state(c);
            c.get(L_FV);
            c.i32_store(at_.vflag - at_.reg);
            push_state(c);
            c.i32c(b.pc);
            c.i32_store(4 * 15);

            count_exit(MIX_STANDIN);
            c.i32c(static_cast<u32>(found));
            c.i32c(at_.cpu);
            c.i32c(b.pc);
            c.call(FUNC_STANDIN);
            c.tee(L_T0);
            c.if_();
            // It did the work of that many instructions, and the state is
            // what it left: nothing of this function's is stored over it.
            if (limits_.direct_steps) {
                // The next function gets the room and the flags from this
                // one, not from the state: both as the stand-in left them.
                c.get(L_REM);
                c.get(L_T0);
                c.o(op::I32_SUB);
                c.set(L_REM);
                c.get(L_N);
                c.get(L_REM0);
                c.o(op::I32_ADD);
                c.get(L_REM);
                c.o(op::I32_SUB);
                c.set(L_T0);
                push_state(c);
                c.i32_load(at_.nflag - at_.reg);
                c.i32c(31);
                c.o(op::I32_SHL);
                c.set(L_FN);
                push_state(c);
                c.i32_load(at_.zflag - at_.reg);
                c.o(op::I32_EQZ);
                c.set(L_FZ);
                push_state(c);
                c.i32_load(at_.cflag - at_.reg);
                c.set(L_FC);
                push_state(c);
                c.i32_load(at_.vflag - at_.reg);
                c.set(L_FV);
            } else {
                c.get(L_N);
                c.get(L_REM0);
                c.o(op::I32_ADD);
                c.get(L_REM);
                c.o(op::I32_SUB);
                c.get(L_T0);
                c.o(op::I32_ADD);
                c.set(L_T0);
            }
            push_state(c);
            c.i32_load(4 * 15);
            c.set(L_XPC);

            if (limits_.direct_steps && limits_.standin_returns && mode_ == 2) {
                // The routine has returned to whoever called it. Where that
                // was a call from inside this function, go on there instead
                // of leaving the function to come back through the block
                // map: the flags are in their locals again, the room left
                // is counted, and every block loads the registers it reads
                // from the state (settings::registers 2). As for a return
                // the function compiles itself (goto_return), three callers
                // at most are compared.
                const u32 here = key_of(b.pc, thumb_);
                int compared = 0;
                for (const call_site &site : calls_) {
                    if (site.target != here || !block_of_key_.count(site.back) || compared >= 3) {
                        continue;
                    }
                    bool again = false;
                    for (const call_site &before : calls_) {
                        if (&before == &site) {
                            break;
                        }
                        again = again || (before.target == here && before.back == site.back);
                    }
                    if (again) {
                        continue;
                    }

                    c.get(L_XPC);
                    push_state(c);
                    c.i32_load(at_.tflag - at_.reg);
                    c.o(op::I32_OR);
                    c.i32c(site.back);
                    c.o(op::I32_EQ);
                    c.if_();
                    count_exit(MIX_STANDIN_BACK);
                    // (Nothing of the block's length to give back: it is
                    // taken off the room only behind the stand-in.)
                    goto_key(site.back, static_cast<int>(b.count));
                    c.end();
                    compared++;
                }

                // A stand-in for a loop leaves at the instruction after
                // the loop's block, which is this function's too more
                // often than not.
                const u32 after = b.count ? key_of(insts_[b.first + b.count - 1].pc + insts_[b.first + b.count - 1].size, thumb_) : 0;
                if (!compared && b.count && block_of_key_.count(after)) {
                    c.get(L_XPC);
                    push_state(c);
                    c.i32_load(at_.tflag - at_.reg);
                    c.o(op::I32_OR);
                    c.i32c(after);
                    c.o(op::I32_EQ);
                    c.if_();
                    count_exit(MIX_STANDIN_BACK);
                    goto_key(after, static_cast<int>(b.count));
                    c.end();
                }
            }

            c.br_label(link_label_);
            c.end();
        }

        // Whether the block gets a loop of its own (settings::self_loops):
        // its last instruction branches to its first, it is made of
        // instructions that neither call out nor have a stand-in, and the
        // registers are in the state with late stores. `touched`: every
        // register an instruction of it may name (more rather than fewer:
        // a register that is not used costs nothing), `written`: those it
        // may write.
        bool compiler::self_loop(const block &b, u32 &touched, u32 &written) {
            if (!limits_.self_loops || !late_ || !b.count || standin_at(b.pc) >= 0) {
                return false;
            }
            const dinst &last = insts_[b.first + b.count - 1];
            const flow to = classify(last, b.count > 1 ? &insts_[b.first + b.count - 2] : nullptr);
            if (!to.ends || !to.has_target || to.call || to.target != key_of(b.pc, b.thumb)) {
                return false;
            }
            touched = 0;
            written = 0;
            for (std::size_t k = 0; k < b.count; k++) {
                const dinst &d = insts_[b.first + k];
                switch (d.idx) {
                case IDX_NONE:
                case IDX_SWI:
                case IDX_LDREX:
                case IDX_LDREXB:
                case IDX_LDREXH:
                case IDX_STREX:
                case IDX_STREXB:
                case IDX_STREXH:
                    return false;
                default:
                    break;
                }
                const u32 w = d.w;
                written |= writes_of(d);
                touched |= writes_of(d);
                if (d.idx < IDX_T_B) {
                    touched |= (1U << ((w >> 16) & 15)) | (1U << ((w >> 12) & 15)) | (1U << ((w >> 8) & 15)) | (1U << (w & 15));
                    if (d.idx == IDX_LDM || d.idx == IDX_STM) {
                        touched |= w & 0xFFFF;
                    }
                }
            }
            touched &= 0x7FFF;
            written &= 0x7FFF;
            return true;
        }

        void compiler::gen_block(const int index) {
            block &b = blocks_[index];
            cur_block_ = index;
            thumb_ = b.thumb;
            known_ = known_regs();
            fs_ = flag_state();
            blk_def_ = 0;
            blk_loaded_ = 0;
            blk_dirty_ = 0;
            in_cond_ = 0;
            acc_bases_ = 0;
            self_label_ = -1;
            self_regs_ = 0;
            plan_groups(b);

            // settings::select_conditions: which conditional instructions of
            // the block are done without a branch. A branch the host
            // foresees costs next to nothing and one it does not costs
            // fifteen instructions' time; a select costs the same either
            // way, a little. What cannot be foreseen in the games read is
            // an instruction on the carry (sublo after adcs, subhs after
            // rsbs): a step of a division by shifting and subtracting, a
            // quotient bit each, 8 to 9% of all the instructions MotoGP and
            // Spider-Man 2 run. What can be is the rest: clamps on a signed
            // comparison, a flag of a texture that is the same for a whole
            // span (Mega Monsters and Splinter Cell ran 3 and 4% slower
            // with every conditional instruction a select). So: the two
            // conditions on the carry (HS is 2, LO 3), or all fourteen with
            // settings::select_lone. Which instructions qualify is
            // gen_inst's to say.
            select_conds_ = !limits_.select_conditions ? 0 : limits_.select_lone ? 0x3FFFU : ((1U << 2) | (1U << 3));

            u32 touched = 0;
            u32 written = 0;
            if (self_loop(b, touched, written)) {
                // A loop of its own: the registers it names are loaded in
                // front of it and stay in their locals while it goes
                // round; the ones it writes go to the state on every way
                // out of it, the rare ones too, and on none round it. The
                // block's own checks (room in the slice, a request to stop)
                // are made on every turn as before.
                for (int r = 0; r < 15; r++) {
                    if (touched & (1U << r)) {
                        push_state(c);
                        c.i32_load(4 * r);
                        c.set(L_R0 + r);
                    }
                }
                blk_loaded_ = touched;
                blk_dirty_ = written;
                self_regs_ = touched;
                self_label_ = c.loop();
                gen_block_code(b);
                c.end();
                self_label_ = -1;
                self_regs_ = 0;
                return;
            }
            gen_block_code(b);
        }

        void compiler::gen_block_code(block &b) {
            if (limits_.names) {
                // A mark for whoever reads the code: where this block is
                // from. A store to a word nobody reads, because the host's
                // compiler keeps that and a reader of its machine code
                // finds the blocks by it.
                c.i32c(0);
                c.i32c(key_of(b.pc, b.thumb));
                c.i32_store(at_.exit_counts + 4 * MIX_MARK);
            }
            count_exit(MIX_BLOCK);

            const int standin = standin_at(b.pc);
            if (standin >= 0) {
                gen_standin(b, standin);
                b.standin = true;
            }

            // The interpreter ends a slice in front of the first instruction
            // the budget has no room for. A block therefore runs only when
            // there is room for all of it; otherwise the interpreter takes
            // over right here and ends the slice at the exact instruction.
            c.get(L_REM);
            c.i32c(static_cast<u32>(b.count));
            c.o(op::I32_SUB);
            c.tee(L_REM);
            c.i32c(0);
            c.o(op::I32_LT_S);
            c.if_hint(false);
            flush_regs(true); // nothing, but in a loop of the block's own
            add_n(0);
            c.i32c(b.pc);
            c.set(L_XPC);
            c.br_label(exit_label_);
            c.end();

            if (limits_.count_blocks) {
                // How often the block ran (settings::count_blocks).
                if (const u32 counter = block_run_counter(key_of(b.pc, b.thumb), region_key_, static_cast<u32>(b.count))) {
                    c.i32c(0);
                    c.i32c(0);
                    c.i32_load(counter);
                    c.i32c(1);
                    c.o(op::I32_ADD);
                    c.i32_store(counter);
                }
            }

            // settings::group_copies: the groups through registers the block
            // has not written before them are looked up here, at its start,
            // where their bases already hold what the accesses will use. If
            // any of their pages was not found (not known yet, the group
            // runs into the next page, or the page may not be read or
            // written as the group does), the block runs a copy compiled as
            // without those groups; otherwise one in which each of their
            // accesses is a plain load or store. Nothing can take a page
            // away before the block ends (see gen_group). The misses are
            // one test together, so with several such groups the copy for a
            // miss drops them all, also those whose pages were found.
            // Keeping those (each access asking its own group there) was
            // tried and left out: in four games a block ran this copy once
            // in 450 to 23,000 group lookups, and a kept group served 6
            // accesses in 100,000 at most. A block with a stand-in in front
            // of it has no such group (plan_groups).
            bool copies = false;
            for (const access_group &g : groups_) {
                copies = copies || g.hoisted;
            }
            if (!copies) {
                gen_block_insts(b);
                return;
            }
            const dinst &first = insts_[b.first];
            bool any = false;
            for (const access_group &g : groups_) {
                if (!g.hoisted) {
                    continue;
                }
                gen_group(g, first);
                c.get(g.local);
                c.o(op::I32_EQZ);
                if (any) {
                    c.o(op::I32_OR);
                }
                any = true;
            }
            const copy_point at{ known_, fs_, blk_loaded_, blk_def_, blk_dirty_, acc_bases_, in_cond_ };
            c.if_hint(false);
            {
                count_exit(MIX_SECOND_COPY);
                // The rare copy needs no hints of its own: the host takes
                // everything behind a branch hinted unlikely for rare.
                const bool hinting = c.hinting;
                c.hinting = false;
                copy_ = 2;
                gen_block_insts(b);
                c.hinting = hinting;
            }
            known_ = at.known;
            fs_ = at.fs;
            blk_loaded_ = at.blk_loaded;
            blk_def_ = at.blk_def;
            blk_dirty_ = at.blk_dirty;
            acc_bases_ = at.acc_bases;
            in_cond_ = at.in_cond;
            c.else_();
            copy_ = 1;
            gen_block_insts(b);
            copy_ = 0;
            c.end();
        }

        // The block's instructions, from the first to where it ends.
        void compiler::gen_block_insts(block &b) {
            for (std::size_t k = 0; k < b.count; k++) {
                const dinst &d = insts_[b.first + k];
                const dinst *prev = k ? &insts_[b.first + k - 1] : nullptr;

                for (const access_group &g : groups_) {
                    if (g.first == static_cast<int>(k) && !(copy_ && g.hoisted)) {
                        gen_group(g, d);
                    }
                }

                if (late_ && blk_dirty_ && !stays_inside(d)) {
                    // An instruction that may leave the block in its middle
                    // (a load or a store that the interpreter has to take,
                    // a call out) or that ends it: what the instructions
                    // before it wrote goes to the state first, so that no
                    // rare way out has to carry it there. (Kept alive for
                    // the rare ways out, the host's compiler puts the
                    // values in its stack frame: a store each all the same,
                    // and a load more. Sega Rally ran 11% slower so.)
                    flush_regs(false);
                }

                const snapshot before = save();
                const result r = gen_inst(d, static_cast<int>(k), prev);

                if (r == R_UNSUP) {
                    restore(before);
                    exit_at(static_cast<int>(k), d.pc, d.idx);
                    return;
                }

                b.compiled = k + 1;
                track(d);
                if (r == R_END) {
                    return;
                }
                if (r == R_END_FALLS) {
                    goto_pc(d.pc + d.size, static_cast<int>(k + 1));
                    return;
                }
            }

            const dinst &last = insts_[b.first + b.count - 1];
            goto_pc(last.pc + last.size, static_cast<int>(b.count));
        }

        bool compiler::build(const u32 entry_key, region &out) {
            // A block that starts with an instruction of the interpreter's (a
            // system call, a hooked address) is refused before any work is
            // done: after a flush many of them get hot in the same frame.
            thumb_ = entry_key & 1;
            region_key_ = entry_key;
            dinst first;
            decode(entry_key & ~1U, first);
            if (!has_code_for(first.idx) && standin_at(entry_key & ~1U) < 0) {
                return false;
            }

            if (!scan(entry_key)) {
                return false;
            }

            const int count = static_cast<int>(blocks_.size());

            // settings::registers 3: registers in locals for the whole
            // function (0) where the region has a loop, so that going round
            // it loads nothing; in the state, per block (2), where it does
            // not, so that a function entered for a few blocks loads only
            // what those read.
            mode_ = limits_.registers;
            if (mode_ == 3) {
                mode_ = 2;
                for (int i = 0; i < count && mode_ == 2; i++) {
                    const block &b = blocks_[i];
                    if (!b.count) {
                        continue;
                    }
                    const dinst &last = insts_[b.first + b.count - 1];
                    const flow f = classify(last, b.count > 1 ? &insts_[b.first + b.count - 2] : nullptr);
                    const auto to = f.has_target ? block_of_key_.find(f.target) : block_of_key_.end();
                    if (to != block_of_key_.end() && to->second <= i) {
                        mode_ = 0;
                    }
                }
            }

            late_ = limits_.late_stores && mode_ == 2;

            // The blocks' code, with the dispatcher in front.
            c.hinting = limits_.branch_hints;
            link_label_ = c.block();
            exit_label_ = c.block();
            head_label_ = c.loop();
            for (int i = count - 1; i >= 0; i--) {
                blocks_[i].label = c.block();
            }
            c.get(L_BLK);
            c.u8(0x0E); // br_table
            c.uleb(static_cast<u32>(count));
            for (int i = 0; i < count; i++) {
                c.uleb(static_cast<u32>(i));
            }
            c.uleb(0);
            for (int i = 0; i < count; i++) {
                c.end();
                gen_block(i);
            }
            c.end();
            c.end();

            const int entry = block_of_key_[entry_key];
            if (blocks_[entry].compiled == 0 && !blocks_[entry].standin) {
                return false;
            }

            // What comes before it, now that it is known what the code reads.
            code_writer pre;
            pre.i32c(at_.reg);
            pre.set(L_STATE);
            const bool direct = limits_.direct_steps;
            if (direct) {
                // The room the slice has left comes with the call
                // (settings::direct_steps): from the function before, or
                // from the runtime, which works it out as below.
                pre.get(L_PREM);
                pre.tee(L_REM);
                pre.set(L_REM0);
            } else {
                // The room the slice has left: the budget less what was
                // executed, brought into 32 bits (a slice has millions of
                // instructions at most; none left, or the budget already
                // overrun, is "no room").
                push_state(pre);
                pre.i64_load(at_.num_to_execute - at_.reg);
                pre.get(L_N);
                pre.o(op::I64_EXTEND_I32_U);
                pre.o(op::I64_SUB);
                pre.set(L_L0);
                pre.i32c(0x7FFFFFFFU);
                pre.get(L_L0);
                pre.o(op::I32_WRAP_I64);
                pre.i32c(~0U);
                pre.get(L_L0);
                pre.i64c(0);
                pre.o(op::I64_GE_S);
                pre.select();
                pre.get(L_L0);
                pre.i64c(0x7FFFFFFF);
                pre.o(op::I64_GT_S);
                pre.select();
                pre.tee(L_REM);
                pre.set(L_REM0);
            }

            // A register that is written on some path only must hold its
            // old value on the others, since the exit stores it either way.
            const u32 regs_loaded = mode_ == 2 ? 0 : has_standin_ ? 0x7FFFU : mode_ == 1 ? (regs_read_ | regs_written_) : regs_read_;
            for (int r = 0; r < 15; r++) {
                if (regs_loaded & (1U << r)) {
                    push_state(pre);
                    pre.i32_load(4 * r);
                    pre.set(L_R0 + r);
                }
            }

            const std::uint8_t loaded = fl_used_ | fl_set_;
            if (direct) {
                // The flags come with the call as well.
                if (loaded & F_N) {
                    pre.get(L_PF);
                    pre.set(L_FN);
                }
                if (loaded & F_Z) {
                    pre.get(L_PFZ);
                    pre.set(L_FZ);
                }
                if (loaded & F_C) {
                    pre.get(L_PF);
                    pre.i32c(1);
                    pre.o(op::I32_AND);
                    pre.set(L_FC);
                }
                if (loaded & F_V) {
                    pre.get(L_PF);
                    pre.i32c(1);
                    pre.o(op::I32_SHR_U);
                    pre.i32c(1);
                    pre.o(op::I32_AND);
                    pre.set(L_FV);
                }
            }
            if (!direct && (loaded & F_N)) {
                push_state(pre);
                pre.i32_load(at_.nflag - at_.reg);
                pre.i32c(31);
                pre.o(op::I32_SHL);
                pre.set(L_FN);
            }
            if (!direct && (loaded & F_Z)) {
                push_state(pre);
                pre.i32_load(at_.zflag - at_.reg);
                pre.o(op::I32_EQZ);
                pre.set(L_FZ);
            }
            if (!direct && (loaded & F_C)) {
                push_state(pre);
                pre.i32_load(at_.cflag - at_.reg);
                pre.set(L_FC);
            }
            if (!direct && (loaded & F_V)) {
                push_state(pre);
                pre.i32_load(at_.vflag - at_.reg);
                pre.set(L_FV);
            }

            // And after it.
            code_writer post;
            post.hinting = limits_.branch_hints;
            for (int r = 0; r < 15; r++) {
                if (mode_ == 1 && (regs_written_ & (1U << r))) {
                    push_state(post);
                    post.get(L_R0 + r);
                    post.i32_store(4 * r);
                }
            }
            // The flags as the state has them, from the function's locals
            // or, for one it never touched, from what it was called with.
            const auto push_n = [&]() {
                post.get((loaded & F_N) ? L_FN : L_PF);
            };
            const auto push_z = [&]() {
                post.get((loaded & F_Z) ? L_FZ : L_PFZ);
            };
            const auto push_c_bit = [&]() {
                if (loaded & F_C) {
                    post.get(L_FC);
                } else {
                    post.get(L_PF);
                    post.i32c(1);
                    post.o(op::I32_AND);
                }
            };
            const auto push_v_bit = [&]() {
                if (loaded & F_V) {
                    post.get(L_FV);
                } else {
                    post.get(L_PF);
                    post.i32c(1);
                    post.o(op::I32_SHR_U);
                    post.i32c(1);
                    post.o(op::I32_AND);
                }
            };
            // The program counter and the flags to the state. Without
            // settings::direct_steps: the flags this function may have set,
            // and in front of the way on, because the next function reads
            // them there. With it: all of them, and only where compiled code
            // is left for good, because they came with the call and whoever
            // set them last may not have told the state.
            const auto store_state = [&]() {
                push_state(post);
                post.get(L_XPC);
                post.i32_store(4 * 15);
                if (direct || (fl_set_ & F_N)) {
                    push_state(post);
                    push_n();
                    post.i32c(31);
                    post.o(op::I32_SHR_U);
                    post.i32_store(at_.nflag - at_.reg);
                }
                if (direct || (fl_set_ & F_Z)) {
                    push_state(post);
                    push_z();
                    post.o(op::I32_EQZ);
                    post.i32_store(at_.zflag - at_.reg);
                }
                if (direct || (fl_set_ & F_C)) {
                    push_state(post);
                    push_c_bit();
                    post.i32_store(at_.cflag - at_.reg);
                }
                if (direct || (fl_set_ & F_V)) {
                    push_state(post);
                    push_v_bit();
                    post.i32_store(at_.vflag - at_.reg);
                }
            };
            if (!direct) {
                store_state();
            }
            // The instructions executed: the budget's room that was used up.
            post.get(L_N);
            post.get(L_REM0);
            post.o(op::I32_ADD);
            post.get(L_REM);
            post.o(op::I32_SUB);

            // On to the function that has the block at the new Reg[15], when
            // there is one in the runtime's table, by a tail call: what the
            // runtime's loop does, without the way out and in again. Only
            // when something ran here: a function that could not start (no
            // room in the slice, a stop, an instruction of the interpreter's)
            // must come back to the interpreter.
            post.set(L_T0);
            post.u8(0x0B); // $link: a stand-in's way out arrives here, with L_T0 and L_XPC its own
            const bool linking = limits_.link && at_.map;
            // The key of the block at L_XPC: the address, even (Thumb) or a
            // multiple of four (ARM), with the Thumb flag in bit 0.
            const auto push_key = [&]() {
                post.get(L_XPC);
                push_state(post);
                post.i32_load(at_.tflag - at_.reg);
                post.tee(L_T1);
                post.i32c(1);
                post.o(op::I32_SHL);
                post.i32c(0xFFFFFFFCU);
                post.o(op::I32_OR);
                post.o(op::I32_AND);
                post.get(L_T1);
                post.o(op::I32_OR);
            };
            const auto count_step = [&]() {
                post.i32c(0);
                post.i32c(0);
                post.i32_load(at_.linked);
                post.i32c(1);
                post.o(op::I32_ADD);
                post.i32_store(at_.linked);
            };
            if (linking && direct) {
                post.get(L_REM);
                post.i32c(0);
                post.o(op::I32_GT_S);
                post.if_hint(true);
                post.get(L_T0);
                post.get(L_N);
                post.o(op::I32_NE);
                post.if_hint(true);
                // The next function does not read the budget: a stop asked
                // for by another thread (the budget set to zero) is seen here.
                push_state(post);
                post.i64_load(at_.num_to_execute - at_.reg);
                post.o(op::I64_EQZ);
                post.o(op::I32_EQZ);
                post.if_hint(true);
                {
                    // The block's key: known since the function was compiled
                    // (goto_key), or made now.
                    post.get(L_LK);
                    post.o(op::I32_EQZ);
                    post.if_();
                    push_key();
                    post.set(L_KEY);
                    post.end();
                    // Its entry in the block map, as map_slot() finds it.
                    // The address space is the one the runtime says the
                    // processor looks blocks up in now, not one this
                    // function was compiled with: a function may be kept
                    // for every address space that maps its code alike.
                    post.get(L_KEY);
                    post.i32c(1);
                    post.o(op::I32_SHR_U);
                    post.get(L_KEY);
                    post.i32c(at_.map_bits + 1);
                    post.o(op::I32_SHR_U);
                    post.o(op::I32_XOR);
                    post.i32c(0);
                    post.i32_load(at_.asid_mix);
                    post.o(op::I32_XOR);
                    post.i32c((1U << at_.map_bits) - 1);
                    post.o(op::I32_AND);
                    post.i32c(4);
                    post.o(op::I32_SHL);
                    post.tee(L_P);
                    post.i32_load(at_.map);
                    post.get(L_KEY);
                    post.o(op::I32_EQ);
                    post.if_();
                    post.get(L_P);
                    post.i32_load(at_.map + 4);
                    post.i32c(0);
                    post.i32_load(at_.asid);
                    post.o(op::I32_EQ);
                    post.if_();
                    {
                        count_step();
                        post.get(L_T0);
                        post.get(L_P);
                        post.i32_load(at_.map + 12);
                        post.get(L_REM);
                        // The flags: N in bit 31, C in bit 0, V in bit 1.
                        if (loaded & (F_N | F_C | F_V)) {
                            push_n();
                            post.i32c(0x80000000U);
                            post.o(op::I32_AND);
                            push_c_bit();
                            post.o(op::I32_OR);
                            push_v_bit();
                            post.i32c(1);
                            post.o(op::I32_SHL);
                            post.o(op::I32_OR);
                        } else {
                            post.get(L_PF);
                        }
                        push_z();
                        post.get(L_P);
                        post.i32_load(at_.map + 8);
                        post.return_call_indirect(REGION_TYPE);
                    }
                    post.end();
                    post.end();
                }
                post.end();
                post.end();
                post.end();
            } else if (linking) {
                post.get(L_T0);
                post.get(L_N);
                post.o(op::I32_NE);
                post.get(L_REM);
                post.i32c(0);
                post.o(op::I32_GT_S);
                post.o(op::I32_AND);
                post.if_hint(true);
                {
                    push_key();
                    post.tee(L_T1);
                    // Its entry: runtime.cpp's map_slot().
                    post.i32c(1);
                    post.o(op::I32_SHR_U);
                    post.get(L_T1);
                    post.i32c(at_.map_bits + 1);
                    post.o(op::I32_SHR_U);
                    post.o(op::I32_XOR);
                    post.i32c(0);
                    post.i32_load(at_.asid_mix);
                    post.o(op::I32_XOR);
                    post.i32c((1U << at_.map_bits) - 1);
                    post.o(op::I32_AND);
                    post.i32c(4);
                    post.o(op::I32_SHL);
                    post.tee(L_P);
                    post.i32_load(at_.map);
                    post.get(L_T1);
                    post.o(op::I32_EQ);
                    post.if_();
                    {
                        post.get(L_P);
                        post.i32_load(at_.map + 4);
                        post.i32c(0);
                        post.i32_load(at_.asid);
                        post.o(op::I32_EQ);
                        post.if_();
                        {
                            count_step();
                            post.get(L_T0);
                            post.get(L_P);
                            post.i32_load(at_.map + 12);
                            // What only a function with direct steps reads.
                            post.i32c(0);
                            post.i32c(0);
                            post.i32c(0);
                            post.get(L_P);
                            post.i32_load(at_.map + 8);
                            post.return_call_indirect(REGION_TYPE);
                        }
                        post.end();
                    }
                    post.end();
                }
                post.end();
            }
            if (direct) {
                store_state();
            }
            post.get(L_T0);

            out.function.i32_locals = L_I32_END - REGION_PARAMS;
            out.function.i64_locals = L_I64_END - L_I32_END;
            out.function.append(pre);
            out.function.append(c);
            out.function.append(post);

            out.entry_blk = static_cast<u32>(entry);
            out.insts = max_pass_;
            out.blocks = static_cast<u32>(count);
            if (limits_.names) {
                static const char digits[] = "0123456789abcdef";
                out.function.name = "j_";
                for (int shift = 28; shift >= 0; shift -= 4) {
                    out.function.name += digits[(entry_key >> shift) & 15];
                }
            }
            out.pages.clear();
            out.spans.clear();
            for (const dinst &d : insts_) {
                for (const u32 page : { d.pc >> 12, (d.pc + d.size - 1) >> 12 }) {
                    if (std::find(out.pages.begin(), out.pages.end(), page) == out.pages.end()) {
                        out.pages.push_back(page);
                    }
                }
                out.spans.emplace_back(d.pc & ~1U, (d.pc & ~1U) + d.size);
            }
            for (const auto &span : standin_spans_) {
                out.spans.push_back(span);
                for (u32 page = span.first >> 12; page <= (span.second - 1) >> 12; page++) {
                    if (std::find(out.pages.begin(), out.pages.end(), page) == out.pages.end()) {
                        out.pages.push_back(page);
                    }
                }
            }
            std::sort(out.spans.begin(), out.spans.end());
            std::vector<std::pair<u32, u32>> merged;
            for (const auto &span : out.spans) {
                if (!merged.empty() && span.first <= merged.back().second) {
                    merged.back().second = std::max(merged.back().second, span.second);
                } else {
                    merged.push_back(span);
                }
            }
            out.spans = std::move(merged);
            out.entries.clear();
            for (int i = 0; i < count; i++) {
                if (blocks_[i].compiled || blocks_[i].standin) {
                    out.entries.push_back({ key_of(blocks_[i].pc, blocks_[i].thumb), static_cast<u32>(i) });
                }
            }
            return true;
        }
    }

    bool compile_region(ARMul_State *cpu, const std::uint32_t key, const layout &where, const settings &limits,
        const std::function<bool(std::uint32_t)> &compiled, region &out) {
        compiler job(cpu, where, limits, compiled);
        return job.build(key, out);
    }

    bool decoder_matches() {
        static const struct {
            std::uint32_t word;
            int idx;
        } samples[] = {
            { 0xE0000000, IDX_AND }, { 0xE1C00000, IDX_BIC }, { 0xE0200000, IDX_EOR }, { 0xE0800000, IDX_ADD },
            { 0xE0600000, IDX_RSB }, { 0xE0E00000, IDX_RSC }, { 0xE0C00000, IDX_SBC }, { 0xE0A00000, IDX_ADC },
            { 0xE0400000, IDX_SUB }, { 0xE1800000, IDX_ORR }, { 0xE1E00000, IDX_MVN }, { 0xE3A00000, IDX_MOV },
            { 0xE1A00001, IDX_CPY }, { 0xE1500000, IDX_CMP }, { 0xE1100000, IDX_TST }, { 0xE1300000, IDX_TEQ },
            { 0xE1700000, IDX_CMN }, { 0xE0000091, IDX_MUL }, { 0xE0200091, IDX_MLA }, { 0xE0810092, IDX_UMULL },
            { 0xE0C10092, IDX_SMULL }, { 0xE0A10092, IDX_UMLAL }, { 0xE0E10092, IDX_SMLAL }, { 0xE5900000, IDX_LDR },
            { 0x05900000, IDX_LDRCOND }, { 0xE5800000, IDX_STR }, { 0xE5D00000, IDX_LDRB }, { 0xE5C00000, IDX_STRB },
            { 0xE1D000B0, IDX_LDRH }, { 0xE1C000B0, IDX_STRH }, { 0xE1D000D0, IDX_LDRSB }, { 0xE1D000F0, IDX_LDRSH },
            { 0xE8BD0001, IDX_LDM }, { 0xE92D0001, IDX_STM }, { 0xEA000000, IDX_BBL }, { 0xE12FFF1E, IDX_BX },
            { 0xE12FFF3E, IDX_BLX_REG }, { 0xFA000000, IDX_BLX_IMM }, { 0xEF000000, IDX_SWI }, { 0xE16F0F10, IDX_CLZ },
            { 0xE1910F9F, IDX_LDREX }, { 0xE1D10F9F, IDX_LDREXB }, { 0xE1F10F9F, IDX_LDREXH },
            { 0xE1810F92, IDX_STREX }, { 0xE1C10F92, IDX_STREXB }, { 0xE1E10F92, IDX_STREXH },
            { 0xE6AF0070, IDX_SXTB }, { 0xE6EF0070, IDX_UXTB }, { 0xE6BF0070, IDX_SXTH }, { 0xE6FF0070, IDX_UXTH },
            { 0xE10F0000, IDX_MRS }, { 0xE129F000, IDX_MSR }, { 0xF5D0F000, IDX_PLD }
        };

        // The MSR forms with an immediate are spread over five rows.
        for (const std::uint32_t word : { 0xE328F000U, 0xE321F000U, 0xE322F000U, 0xE324F000U, 0xE368F000U }) {
            int idx = -1;
            if (decode_arm_instruction(word, &idx) != ARMDecodeStatus::SUCCESS || !is_msr(idx)) {
                return false;
            }
        }

        for (const auto &sample : samples) {
            int idx = -1;
            if (decode_arm_instruction(sample.word, &idx) != ARMDecodeStatus::SUCCESS || idx != sample.idx) {
                return false;
            }
        }
        return true;
    }
}

#endif
