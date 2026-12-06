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

// A writer for WebAssembly's binary format: just the instructions and the
// sections the recompiler needs. It knows nothing about ARM.

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace eka2l1::arm::wasmjit {
    class byte_writer {
    public:
        std::vector<std::uint8_t> d;

        void u8(const std::uint8_t v) {
            d.push_back(v);
        }

        void uleb(std::uint32_t v) {
            do {
                std::uint8_t b = v & 0x7F;
                v >>= 7;
                if (v) {
                    b |= 0x80;
                }
                d.push_back(b);
            } while (v);
        }

        void sleb(std::int64_t v) {
            for (;;) {
                const std::uint8_t b = v & 0x7F;
                v >>= 7; // arithmetic
                if ((v == 0 && !(b & 0x40)) || (v == -1 && (b & 0x40))) {
                    d.push_back(b);
                    return;
                }
                d.push_back(b | 0x80);
            }
        }

        void name(const std::string &s) {
            uleb(static_cast<std::uint32_t>(s.size()));
            d.insert(d.end(), s.begin(), s.end());
        }

        void append(const byte_writer &o) {
            d.insert(d.end(), o.d.begin(), o.d.end());
        }

        void section(const std::uint8_t id, const byte_writer &content) {
            u8(id);
            uleb(static_cast<std::uint32_t>(content.d.size()));
            append(content);
        }
    };

    enum : std::uint8_t {
        T_I32 = 0x7F,
        T_I64 = 0x7E,
        T_VOID = 0x40
    };

    // One function body's instructions. `depth` counts the open blocks, so a
    // label is the depth at which its block was opened and a branch to it is
    // `depth - label - 1` levels out.
    class code_writer : public byte_writer {
    public:
        int depth = 0;

        // Branch hints, when `hinting`: where in `d` an `if` begins that is
        // known to be likely (1) or unlikely (0) to be entered, in order.
        bool hinting = false;
        std::vector<std::pair<std::uint32_t, std::uint8_t>> hints;

        // Control
        int block(const std::uint8_t type = T_VOID) {
            u8(0x02);
            u8(type);
            return depth++;
        }
        int loop(const std::uint8_t type = T_VOID) {
            u8(0x03);
            u8(type);
            return depth++;
        }
        int if_(const std::uint8_t type = T_VOID) {
            u8(0x04);
            u8(type);
            return depth++;
        }
        // An `if` whose body is rarely or mostly entered.
        int if_hint(const bool likely, const std::uint8_t type = T_VOID) {
            if (hinting) {
                hints.emplace_back(static_cast<std::uint32_t>(d.size()), static_cast<std::uint8_t>(likely ? 1 : 0));
            }
            return if_(type);
        }
        void else_() {
            u8(0x05);
        }
        void end() {
            u8(0x0B);
            depth--;
        }
        void br_label(const int label) {
            u8(0x0C);
            uleb(static_cast<std::uint32_t>(depth - label - 1));
        }
        void br_if_label(const int label) {
            u8(0x0D);
            uleb(static_cast<std::uint32_t>(depth - label - 1));
        }
        void ret() {
            u8(0x0F);
        }
        void call(const std::uint32_t func) {
            u8(0x10);
            uleb(func);
        }
        // A tail call through table 0 of a function of the given type.
        void return_call_indirect(const std::uint32_t type) {
            u8(0x13);
            uleb(type);
            uleb(0);
        }
        void unreachable() {
            u8(0x00);
        }
        void drop() {
            u8(0x1A);
        }
        void select() {
            u8(0x1B);
        }

        // Locals
        void get(const std::uint32_t local) {
            u8(0x20);
            uleb(local);
        }
        void set(const std::uint32_t local) {
            u8(0x21);
            uleb(local);
        }
        void tee(const std::uint32_t local) {
            u8(0x22);
            uleb(local);
        }

        // Memory. The address operand is on the stack; `offset` is added to it.
        void mem(const std::uint8_t op, const std::uint32_t align_log2, const std::uint32_t offset) {
            u8(op);
            uleb(align_log2);
            uleb(offset);
        }
        void i32_load(const std::uint32_t offset, const std::uint32_t align = 2) {
            mem(0x28, align, offset);
        }
        void i64_load(const std::uint32_t offset, const std::uint32_t align = 3) {
            mem(0x29, align, offset);
        }
        void i32_load8_s(const std::uint32_t offset) {
            mem(0x2C, 0, offset);
        }
        void i32_load8_u(const std::uint32_t offset) {
            mem(0x2D, 0, offset);
        }
        void i32_load16_s(const std::uint32_t offset) {
            mem(0x2E, 0, offset);
        }
        void i32_load16_u(const std::uint32_t offset) {
            mem(0x2F, 0, offset);
        }
        void i32_store(const std::uint32_t offset, const std::uint32_t align = 2) {
            mem(0x36, align, offset);
        }
        void i64_store(const std::uint32_t offset, const std::uint32_t align = 3) {
            mem(0x37, align, offset);
        }
        void i32_store8(const std::uint32_t offset) {
            mem(0x3A, 0, offset);
        }
        void i32_store16(const std::uint32_t offset) {
            mem(0x3B, 0, offset);
        }

        // Constants
        void i32c(const std::uint32_t v) {
            u8(0x41);
            sleb(static_cast<std::int32_t>(v));
        }
        void i64c(const std::uint64_t v) {
            u8(0x42);
            sleb(static_cast<std::int64_t>(v));
        }

        // Plain operators, by opcode.
        enum op : std::uint8_t {
            I32_EQZ = 0x45,
            I32_EQ = 0x46,
            I32_NE = 0x47,
            I32_LT_S = 0x48,
            I32_LT_U = 0x49,
            I32_GT_S = 0x4A,
            I32_GT_U = 0x4B,
            I32_LE_S = 0x4C,
            I32_LE_U = 0x4D,
            I32_GE_S = 0x4E,
            I32_GE_U = 0x4F,
            I64_EQZ = 0x50,
            I64_GT_S = 0x55,
            I64_GT_U = 0x56,
            I64_GE_S = 0x59,
            I32_CLZ = 0x67,
            I32_ADD = 0x6A,
            I32_SUB = 0x6B,
            I32_MUL = 0x6C,
            I32_DIV_U = 0x6E,
            I32_REM_U = 0x70,
            I32_AND = 0x71,
            I32_OR = 0x72,
            I32_XOR = 0x73,
            I32_SHL = 0x74,
            I32_SHR_S = 0x75,
            I32_SHR_U = 0x76,
            I32_ROTL = 0x77,
            I32_ROTR = 0x78,
            I64_ADD = 0x7C,
            I64_SUB = 0x7D,
            I64_MUL = 0x7E,
            I64_AND = 0x83,
            I64_OR = 0x84,
            I64_SHL = 0x86,
            I64_SHR_S = 0x87,
            I64_SHR_U = 0x88,
            I32_WRAP_I64 = 0xA7,
            I64_EXTEND_I32_S = 0xAC,
            I64_EXTEND_I32_U = 0xAD,
            I32_EXTEND8_S = 0xC0,
            I32_EXTEND16_S = 0xC1
        };

        void o(const std::uint8_t opcode) {
            u8(opcode);
        }
    };

    struct module_function {
        // Locals after the parameters: how many i32, then how many i64.
        std::uint32_t i32_locals = 0;
        std::uint32_t i64_locals = 0;
        byte_writer body; // without the final `end`
        std::string name; // for the module's name section, when it has one
        // Branch hints: an offset into `body` and 1 (likely) or 0, in order.
        std::vector<std::pair<std::uint32_t, std::uint8_t>> hints;

        void append(const code_writer &w) {
            const std::uint32_t base = static_cast<std::uint32_t>(body.d.size());
            for (const auto &hint : w.hints) {
                hints.emplace_back(base + hint.first, hint.second);
            }
            body.append(w);
        }
    };

    // A module of functions of five i32 parameters and an i32 result
    // (REGION_TYPE). It imports a memory as "e"."m" and six functions:
    // "e"."h0", "e"."h2" and "e"."h4" of the type (i32, i32) -> i32,
    // "e"."h1", "e"."h3" and "e"."h5" of the type (i32, i32, i32) -> i32;
    // with `table`, also the
    // table its functions are called through, as "e"."t" (for tail calls
    // from one of them to another). Its own functions are exported as "f0",
    // "f1", ... Function index space: h0 to h5, then the functions.
    constexpr std::uint32_t MODULE_IMPORTS = 6;
    constexpr std::uint32_t REGION_TYPE = 2; // the type's index in the module
    constexpr std::uint32_t REGION_PARAMS = 5;

    inline std::vector<std::uint8_t> build_module(const std::vector<module_function> &funcs, const bool shared_memory,
        const bool table = false, const bool names = false) {
        const std::uint32_t import_count = MODULE_IMPORTS;

        byte_writer out;
        for (const std::uint8_t b : { 0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00 }) {
            out.u8(b);
        }

        {
            byte_writer s; // types
            s.uleb(3);
            for (const std::uint32_t params : { 2U, 3U, REGION_PARAMS }) {
                s.u8(0x60);
                s.uleb(params);
                for (std::uint32_t i = 0; i < params; i++) {
                    s.u8(T_I32);
                }
                s.uleb(1);
                s.u8(T_I32);
            }
            out.section(1, s);
        }
        {
            byte_writer s; // imports
            s.uleb(1 + import_count + (table ? 1 : 0));
            if (table) {
                s.name("e");
                s.name("t");
                s.u8(0x01);
                s.u8(0x70); // funcref
                s.u8(0x00); // no maximum
                s.uleb(0);
            }
            s.name("e");
            s.name("m");
            s.u8(0x02);
            if (shared_memory) {
                // A shared memory must state a maximum, and the imported one's
                // may not exceed it: 65536 pages is all of a 32-bit memory.
                s.u8(0x03);
                s.uleb(0);
                s.uleb(65536);
            } else {
                s.u8(0x00);
                s.uleb(0);
            }
            for (std::uint32_t i = 0; i < import_count; i++) {
                s.name("e");
                s.name("h" + std::to_string(i));
                s.u8(0x00);
                s.uleb((i & 1) ? 1 : 0); // the odd ones have type 1, the even ones type 0
            }
            out.section(2, s);
        }
        {
            byte_writer s; // functions
            s.uleb(static_cast<std::uint32_t>(funcs.size()));
            for (std::size_t i = 0; i < funcs.size(); i++) {
                s.uleb(REGION_TYPE);
            }
            out.section(3, s);
        }
        {
            byte_writer s; // exports
            s.uleb(static_cast<std::uint32_t>(funcs.size()));
            for (std::size_t i = 0; i < funcs.size(); i++) {
                s.name("f" + std::to_string(i));
                s.u8(0x00);
                s.uleb(import_count + static_cast<std::uint32_t>(i));
            }
            out.section(7, s);
        }
        // The bodies first: a branch hint names its branch by the offset
        // from where the function's locals are declared.
        std::vector<byte_writer> bodies;
        std::vector<std::uint32_t> code_starts;
        std::uint32_t hinted = 0;
        for (const module_function &f : funcs) {
            byte_writer body;
            const std::uint32_t groups = (f.i32_locals ? 1 : 0) + (f.i64_locals ? 1 : 0);
            body.uleb(groups);
            if (f.i32_locals) {
                body.uleb(f.i32_locals);
                body.u8(T_I32);
            }
            if (f.i64_locals) {
                body.uleb(f.i64_locals);
                body.u8(T_I64);
            }
            code_starts.push_back(static_cast<std::uint32_t>(body.d.size()));
            body.append(f.body);
            body.u8(0x0B);
            bodies.push_back(std::move(body));
            hinted += f.hints.empty() ? 0 : 1;
        }
        if (hinted) {
            // The custom section "metadata.code.branch_hint", in front of
            // the code: per function its hints, each the branch's offset,
            // the size of the hint (one byte) and the hint.
            byte_writer s;
            s.name("metadata.code.branch_hint");
            s.uleb(hinted);
            for (std::size_t i = 0; i < funcs.size(); i++) {
                if (funcs[i].hints.empty()) {
                    continue;
                }
                s.uleb(import_count + static_cast<std::uint32_t>(i));
                s.uleb(static_cast<std::uint32_t>(funcs[i].hints.size()));
                for (const auto &hint : funcs[i].hints) {
                    s.uleb(code_starts[i] + hint.first);
                    s.uleb(1);
                    s.u8(hint.second);
                }
            }
            out.section(0, s);
        }
        {
            byte_writer s; // code
            s.uleb(static_cast<std::uint32_t>(funcs.size()));
            for (const byte_writer &body : bodies) {
                s.uleb(static_cast<std::uint32_t>(body.d.size()));
                s.append(body);
            }
            out.section(10, s);
        }
        if (names) {
            // The custom section "name", function names only: what a host's
            // profiler and a disassembler show for each function.
            byte_writer list;
            list.uleb(static_cast<std::uint32_t>(funcs.size()));
            for (std::size_t i = 0; i < funcs.size(); i++) {
                list.uleb(import_count + static_cast<std::uint32_t>(i));
                list.name(funcs[i].name.empty() ? "j" + std::to_string(i) : funcs[i].name);
            }
            byte_writer s;
            s.name("name");
            s.section(1, list);
            out.section(0, s);
        }

        return out.d;
    }
}
