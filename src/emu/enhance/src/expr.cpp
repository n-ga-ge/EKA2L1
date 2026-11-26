// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-2.0-or-later
#include <enhance/expr.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace eka2l1::enhance {
    enum : std::uint8_t {
        OP_NUM,
        OP_REG,
        OP_REGN,
        OP_CPSR,
        OP_I,
        OP_P,
        OP_VAR,
        OP_U8,
        OP_U16,
        OP_U32,
        OP_S8,
        OP_S16,
        OP_S32,
        OP_F32,
        OP_FX,
        OP_BITS,
        OP_MIN,
        OP_MAX,
        OP_ABS,
        OP_SEL,
        OP_SAR,
        OP_ADD,
        OP_SUB,
        OP_MUL,
        OP_DIV,
        OP_MOD,
        OP_SHL,
        OP_SHR,
        OP_AND,
        OP_OR,
        OP_XOR,
        OP_NOT,
        OP_NEG,
        OP_LNOT,
        OP_EQ,
        OP_NE,
        OP_LT,
        OP_LE,
        OP_GT,
        OP_GE,
        OP_LAND,
        OP_LOR
    };

    std::uint32_t name_table::slot(const std::string &name) {
        const auto found = std::find(names.begin(), names.end(), name);
        if (found != names.end()) {
            return static_cast<std::uint32_t>(found - names.begin());
        }

        names.push_back(name);
        return static_cast<std::uint32_t>(names.size() - 1);
    }

    static std::uint32_t to_u32(const double value) {
        if (!std::isfinite(value)) {
            return 0;
        }

        // Wrap the way a 32-bit register does, for negative values too.
        return static_cast<std::uint32_t>(static_cast<std::int64_t>(value));
    }

    struct parser {
        const std::string &text;
        name_table &names;
        expr &out;
        std::size_t pos = 0;

        [[noreturn]] void fail(const std::string &what) const {
            throw std::runtime_error(what + " at character " + std::to_string(pos + 1) + " of `" + text + "`");
        }

        void skip() {
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) {
                pos++;
            }
        }

        bool take(const char *token) {
            skip();
            const std::size_t length = std::strlen(token);
            if (text.compare(pos, length, token) != 0) {
                return false;
            }

            pos += length;
            return true;
        }

        // A one-character operator that is not the start of a longer one.
        bool take_single(const char op, const char *not_followed_by) {
            skip();
            if (pos >= text.size() || text[pos] != op) {
                return false;
            }

            if (pos + 1 < text.size() && std::strchr(not_followed_by, text[pos + 1]) && text[pos + 1] != '\0') {
                return false;
            }

            pos++;
            return true;
        }

        std::int32_t add(const std::uint8_t op, const std::int32_t a = -1, const std::int32_t b = -1,
            const std::int32_t c = -1, const double value = 0) {
            expr::node n;
            n.op = op;
            n.a = a;
            n.b = b;
            n.c = c;
            n.value = value;
            out.nodes_.push_back(n);
            return static_cast<std::int32_t>(out.nodes_.size() - 1);
        }

        std::int32_t logical_or() {
            std::int32_t left = logical_and();
            while (take("||")) {
                left = add(OP_LOR, left, logical_and());
            }
            return left;
        }

        std::int32_t logical_and() {
            std::int32_t left = bit_or();
            while (take("&&")) {
                left = add(OP_LAND, left, bit_or());
            }
            return left;
        }

        std::int32_t bit_or() {
            std::int32_t left = bit_xor();
            while (take_single('|', "|")) {
                left = add(OP_OR, left, bit_xor());
            }
            return left;
        }

        std::int32_t bit_xor() {
            std::int32_t left = bit_and();
            while (take_single('^', "")) {
                left = add(OP_XOR, left, bit_and());
            }
            return left;
        }

        std::int32_t bit_and() {
            std::int32_t left = equality();
            while (take_single('&', "&")) {
                left = add(OP_AND, left, equality());
            }
            return left;
        }

        std::int32_t equality() {
            std::int32_t left = relational();
            for (;;) {
                if (take("==")) {
                    left = add(OP_EQ, left, relational());
                } else if (take("!=")) {
                    left = add(OP_NE, left, relational());
                } else {
                    return left;
                }
            }
        }

        std::int32_t relational() {
            std::int32_t left = shift();
            for (;;) {
                if (take("<=")) {
                    left = add(OP_LE, left, shift());
                } else if (take(">=")) {
                    left = add(OP_GE, left, shift());
                } else if (take_single('<', "<")) {
                    left = add(OP_LT, left, shift());
                } else if (take_single('>', ">")) {
                    left = add(OP_GT, left, shift());
                } else {
                    return left;
                }
            }
        }

        std::int32_t shift() {
            std::int32_t left = additive();
            for (;;) {
                if (take("<<")) {
                    left = add(OP_SHL, left, additive());
                } else if (take(">>")) {
                    left = add(OP_SHR, left, additive());
                } else {
                    return left;
                }
            }
        }

        std::int32_t additive() {
            std::int32_t left = multiplicative();
            for (;;) {
                if (take("+")) {
                    left = add(OP_ADD, left, multiplicative());
                } else if (take("-")) {
                    left = add(OP_SUB, left, multiplicative());
                } else {
                    return left;
                }
            }
        }

        std::int32_t multiplicative() {
            std::int32_t left = unary();
            for (;;) {
                if (take("*")) {
                    left = add(OP_MUL, left, unary());
                } else if (take("/")) {
                    left = add(OP_DIV, left, unary());
                } else if (take("%")) {
                    left = add(OP_MOD, left, unary());
                } else {
                    return left;
                }
            }
        }

        std::int32_t unary() {
            if (take("-")) {
                return add(OP_NEG, unary());
            }
            if (take("~")) {
                return add(OP_NOT, unary());
            }
            if (take_single('!', "=")) {
                return add(OP_LNOT, unary());
            }
            if (take("+")) {
                return unary();
            }
            return primary();
        }

        std::int32_t call(const std::uint8_t op, const int arguments) {
            std::int32_t args[3] = { -1, -1, -1 };
            if (!take("(")) {
                fail("expected `(`");
            }

            for (int n = 0; n < arguments; n++) {
                if (n && !take(",")) {
                    fail("expected `,`");
                }
                args[n] = logical_or();
            }

            if (!take(")")) {
                fail("expected `)`");
            }

            return add(op, args[0], args[1], args[2]);
        }

        std::int32_t primary() {
            skip();
            if (pos >= text.size()) {
                fail("unexpected end");
            }

            const char c = text[pos];
            if (c == '(') {
                pos++;
                const std::int32_t inner = logical_or();
                if (!take(")")) {
                    fail("expected `)`");
                }
                return inner;
            }

            if (std::isdigit(static_cast<unsigned char>(c)) || c == '.') {
                const char *start = text.c_str() + pos;
                char *end = nullptr;
                double value = 0;
                if (c == '0' && pos + 1 < text.size() && (text[pos + 1] == 'x' || text[pos + 1] == 'X')) {
                    value = static_cast<double>(std::strtoull(start, &end, 16));
                } else {
                    value = std::strtod(start, &end);
                }

                if (end == start) {
                    fail("bad number");
                }

                pos += static_cast<std::size_t>(end - start);
                return add(OP_NUM, -1, -1, -1, value);
            }

            if (c == '$') {
                pos++;
                const std::size_t start = pos;
                while (pos < text.size() && (std::isalnum(static_cast<unsigned char>(text[pos])) || text[pos] == '_')) {
                    pos++;
                }
                if (pos == start) {
                    fail("expected a variable name");
                }
                return add(OP_VAR, -1, -1, -1, names.slot(text.substr(start, pos - start)));
            }

            if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
                const std::size_t start = pos;
                while (pos < text.size() && (std::isalnum(static_cast<unsigned char>(text[pos])) || text[pos] == '_')) {
                    pos++;
                }
                const std::string word = text.substr(start, pos - start);

                if (word == "i") {
                    return add(OP_I);
                }
                if (word == "p") {
                    return add(OP_P);
                }
                if (word == "sp") {
                    return add(OP_REG, -1, -1, -1, 13);
                }
                if (word == "lr") {
                    return add(OP_REG, -1, -1, -1, 14);
                }
                if (word == "pc") {
                    return add(OP_REG, -1, -1, -1, 15);
                }
                if (word == "cpsr") {
                    return add(OP_CPSR);
                }
                if (word.size() >= 2 && word.size() <= 3 && word[0] == 'r' && std::isdigit(static_cast<unsigned char>(word[1]))
                    && (word.size() == 2 || std::isdigit(static_cast<unsigned char>(word[2])))) {
                    const int index = std::atoi(word.c_str() + 1);
                    if (index > 15) {
                        fail("no register " + word);
                    }
                    return add(OP_REG, -1, -1, -1, index);
                }

                static const struct {
                    const char *name;
                    std::uint8_t op;
                    int arguments;
                } functions[] = {
                    { "u8", OP_U8, 1 }, { "u16", OP_U16, 1 }, { "u32", OP_U32, 1 }, { "s8", OP_S8, 1 },
                    { "s16", OP_S16, 1 }, { "s32", OP_S32, 1 }, { "f32", OP_F32, 1 }, { "reg", OP_REGN, 1 },
                    { "fx", OP_FX, 2 }, { "bits", OP_BITS, 1 }, { "min", OP_MIN, 2 }, { "max", OP_MAX, 2 },
                    { "abs", OP_ABS, 1 }, { "sel", OP_SEL, 3 }, { "sar", OP_SAR, 2 }
                };

                for (const auto &function : functions) {
                    if (word == function.name) {
                        return call(function.op, function.arguments);
                    }
                }

                pos = start;
                fail("unknown name `" + word + "`");
            }

            fail("unexpected character");
        }
    };

    // The program `eval` runs: the expression as steps on a stack, in the
    // order they are worked out, so that no step calls another. A read takes
    // the constant added to its address with it, a constant operand is part
    // of its operation, `fx` by a constant is a multiplication, and a part of
    // the expression that is written several times (a depth all the texture
    // coordinates divide by, say) is worked out once and kept. What is not
    // worked out when the expression is walked (the other branch of `sel`,
    // the right side of `&&` and `||` when the left decides, the dividend of
    // a division by zero) is not worked out here either: a read there could
    // fail, and a failed read drops the draw.
    enum : std::uint8_t {
        S_K,
        S_REG,
        S_CPSR,
        S_I,
        S_P,
        S_VAR,
        S_KEPT,
        S_KEEP,
        S_REGN,
        S_U8,
        S_U16,
        S_U32,
        S_S8,
        S_S16,
        S_S32,
        S_F32,
        S_U8_AT,
        S_U16_AT,
        S_U32_AT,
        S_S8_AT,
        S_S16_AT,
        S_S32_AT,
        S_F32_AT,
        S_BITS,
        S_ABS,
        S_NOT,
        S_NEG,
        S_LNOT,
        S_BOOL,
        S_FX,
        S_MIN,
        S_MAX,
        S_SAR,
        S_ADD,
        S_SUB,
        S_MUL,
        S_SHL,
        S_SHR,
        S_AND,
        S_OR,
        S_XOR,
        S_EQ,
        S_NE,
        S_LT,
        S_LE,
        S_GT,
        S_GE,
        S_ADD_K,
        S_SUB_K,
        S_K_SUB,
        S_MUL_K,
        S_DIV_K,
        S_MOD_K,
        S_SHL_K,
        S_SHR_K,
        S_AND_K,
        S_OR_K,
        S_XOR_K,
        S_EQ_K,
        S_NE_K,
        S_LT_K,
        S_LE_K,
        S_GT_K,
        S_GE_K,
        S_DIVISOR,
        S_DIV,
        S_MOD,
        S_ELSE,
        S_JUMP,
        S_AND_THEN,
        S_OR_ELSE
    };

    // Values a program may have on its stack, and parts it may keep. An
    // expression that needs more is walked as before.
    static constexpr int PROGRAM_STACK = 48;
    static constexpr std::uint32_t PROGRAM_KEPT = 16;
    // A part is kept when it is at least this many operations.
    static constexpr int KEPT_FROM = 3;

    struct program_builder {
        using node = expr::node;
        using step = expr::step;

        expr &out;
        std::vector<step> code;
        // What each node is, as text: two nodes with the same text are the
        // same part of the expression.
        std::vector<std::string> keys;
        std::vector<int> sizes;
        std::map<std::string, int> times;
        std::map<std::string, std::uint32_t> kept;
        int depth = 0, deepest = 0;
        // Above zero inside a part that is not always worked out.
        int conditional = 0;
        bool fits = true;

        explicit program_builder(expr &target)
            : out(target) {
        }

        const node &at(const std::int32_t index) const {
            return out.nodes_[static_cast<std::size_t>(index)];
        }

        bool is_number(const std::int32_t index) const {
            return index >= 0 && at(index).op == OP_NUM;
        }

        void describe(const std::int32_t index) {
            if (index < 0 || !keys[index].empty()) {
                return;
            }

            const node &n = at(index);
            std::string key = "(" + std::to_string(n.op);
            int size = 1;

            if (n.op == OP_NUM || n.op == OP_REG || n.op == OP_VAR) {
                std::uint64_t raw;
                std::memcpy(&raw, &n.value, 8);
                key += ":" + std::to_string(raw);
            }

            for (const std::int32_t child : { n.a, n.b, n.c }) {
                if (child >= 0) {
                    describe(child);
                    key += " " + keys[child];
                    size += sizes[child];
                }
            }

            keys[index] = key + ")";
            sizes[index] = size;
            times[keys[index]]++;
        }

        void put(const std::uint8_t op, const int moves, const double k = 0, const std::uint32_t arg = 0, const std::uint8_t base = 0) {
            step s;
            s.op = op;
            s.base = base;
            s.arg = arg;
            s.k = k;
            code.push_back(s);

            depth += moves;
            deepest = std::max(deepest, depth);
        }

        std::size_t jump(const std::uint8_t op, const int moves) {
            put(op, moves);
            return code.size() - 1;
        }

        void land(const std::size_t from) {
            code[from].arg = static_cast<std::uint32_t>(code.size());
        }

        void read(const node &n) {
            static const std::uint8_t plain[] = { S_U8, S_U16, S_U32, S_S8, S_S16, S_S32, S_F32 };
            static const std::uint8_t direct[] = { S_U8_AT, S_U16_AT, S_U32_AT, S_S8_AT, S_S16_AT, S_S32_AT, S_F32_AT };
            const int kind = n.op - OP_U8;

            // The address: something, or something plus a constant.
            std::int32_t from = n.a;
            double added = 0;
            const node &address = at(n.a);
            if (address.op == OP_ADD && is_number(address.b)) {
                from = address.a;
                added = at(address.b).value;
            } else if (address.op == OP_ADD && is_number(address.a)) {
                from = address.b;
                added = at(address.a).value;
            }

            const node &source = at(from);
            if (source.op == OP_REG) {
                put(direct[kind], 1, added, 0, static_cast<std::uint8_t>(source.value));
            } else if (source.op == OP_P) {
                put(direct[kind], 1, added, 0, 16);
            } else {
                emit(from);
                put(plain[kind], 0, added);
            }
        }

        // Two operands, the second maybe a constant.
        void pair(const node &n, const std::uint8_t both, const std::uint8_t with_constant, const bool bits, const bool either_side) {
            if (with_constant != both && is_number(n.b)) {
                emit(n.a);
                const double k = at(n.b).value;
                put(with_constant, 0, k, bits ? to_u32(k) : 0);
            } else if (with_constant != both && either_side && is_number(n.a)) {
                emit(n.b);
                const double k = at(n.a).value;
                put(with_constant, 0, k, bits ? to_u32(k) : 0);
            } else {
                emit(n.a);
                emit(n.b);
                put(both, -1);
            }
        }

        void emit(const std::int32_t index) {
            const node &n = at(index);
            const std::string &key = keys[index];
            const bool repeated = sizes[index] >= KEPT_FROM && times[key] > 1;

            if (repeated) {
                const auto known = kept.find(key);
                if (known != kept.end()) {
                    put(S_KEPT, 1, 0, known->second);
                    return;
                }
            }

            emit_node(n);

            // Kept only where it is always worked out: a later use must find it.
            if (repeated && conditional == 0 && kept.size() < PROGRAM_KEPT) {
                const std::uint32_t slot = static_cast<std::uint32_t>(kept.size());
                kept.emplace(key, slot);
                put(S_KEEP, 0, 0, slot);
            }
        }

        void emit_node(const node &n) {
            switch (n.op) {
            case OP_NUM:
                put(S_K, 1, n.value);
                break;
            case OP_REG:
                put(S_REG, 1, 0, 0, static_cast<std::uint8_t>(n.value));
                break;
            case OP_REGN:
                emit(n.a);
                put(S_REGN, 0);
                break;
            case OP_CPSR:
                put(S_CPSR, 1);
                break;
            case OP_I:
                put(S_I, 1);
                break;
            case OP_P:
                put(S_P, 1);
                break;
            case OP_VAR:
                put(S_VAR, 1, 0, static_cast<std::uint32_t>(n.value));
                break;
            case OP_U8:
            case OP_U16:
            case OP_U32:
            case OP_S8:
            case OP_S16:
            case OP_S32:
            case OP_F32:
                read(n);
                break;
            case OP_FX: {
                // By a whole constant it is a multiplication by a power of
                // two, which gives the same value.
                const double by = is_number(n.b) ? at(n.b).value : NAN;
                if (by == std::floor(by) && by >= -64 && by <= 64) {
                    emit(n.a);
                    put(S_MUL_K, 0, std::ldexp(1.0, -static_cast<int>(by)));
                } else {
                    emit(n.a);
                    emit(n.b);
                    put(S_FX, -1);
                }
                break;
            }
            case OP_BITS:
                emit(n.a);
                put(S_BITS, 0);
                break;
            case OP_ABS:
                emit(n.a);
                put(S_ABS, 0);
                break;
            case OP_NOT:
                emit(n.a);
                put(S_NOT, 0);
                break;
            case OP_NEG:
                emit(n.a);
                put(S_NEG, 0);
                break;
            case OP_LNOT:
                emit(n.a);
                put(S_LNOT, 0);
                break;
            case OP_MIN:
                pair(n, S_MIN, S_MIN, false, false);
                break;
            case OP_MAX:
                pair(n, S_MAX, S_MAX, false, false);
                break;
            case OP_SAR:
                pair(n, S_SAR, S_SAR, false, false);
                break;
            case OP_ADD:
                pair(n, S_ADD, S_ADD_K, false, true);
                break;
            case OP_SUB:
                if (is_number(n.a) && !is_number(n.b)) {
                    emit(n.b);
                    put(S_K_SUB, 0, at(n.a).value);
                } else {
                    pair(n, S_SUB, S_SUB_K, false, false);
                }
                break;
            case OP_MUL:
                pair(n, S_MUL, S_MUL_K, false, true);
                break;
            case OP_SHL:
            case OP_SHR:
                if (is_number(n.b)) {
                    emit(n.a);
                    put(n.op == OP_SHL ? S_SHL_K : S_SHR_K, 0, 0, to_u32(at(n.b).value) & 31);
                } else {
                    emit(n.a);
                    emit(n.b);
                    put(n.op == OP_SHL ? S_SHL : S_SHR, -1);
                }
                break;
            case OP_AND:
                pair(n, S_AND, S_AND_K, true, true);
                break;
            case OP_OR:
                pair(n, S_OR, S_OR_K, true, true);
                break;
            case OP_XOR:
                pair(n, S_XOR, S_XOR_K, true, true);
                break;
            case OP_EQ:
                pair(n, S_EQ, S_EQ_K, false, true);
                break;
            case OP_NE:
                pair(n, S_NE, S_NE_K, false, true);
                break;
            case OP_LT:
                pair(n, S_LT, S_LT_K, false, false);
                break;
            case OP_LE:
                pair(n, S_LE, S_LE_K, false, false);
                break;
            case OP_GT:
                pair(n, S_GT, S_GT_K, false, false);
                break;
            case OP_GE:
                pair(n, S_GE, S_GE_K, false, false);
                break;
            case OP_DIV:
            case OP_MOD:
                if (is_number(n.b)) {
                    const double by = at(n.b).value;
                    if (by == 0) {
                        put(S_K, 1, 0);
                    } else {
                        emit(n.a);
                        put(n.op == OP_DIV ? S_DIV_K : S_MOD_K, 0, by);
                    }
                } else {
                    emit(n.b);
                    const std::size_t none = jump(S_DIVISOR, 0);
                    conditional++;
                    emit(n.a);
                    conditional--;
                    put(n.op == OP_DIV ? S_DIV : S_MOD, -1);
                    land(none);
                }
                break;
            case OP_SEL: {
                emit(n.a);
                const std::size_t other = jump(S_ELSE, -1);
                conditional++;
                emit(n.b);
                const std::size_t done = jump(S_JUMP, 0);
                land(other);
                depth--;
                emit(n.c);
                conditional--;
                land(done);
                break;
            }
            case OP_LAND:
            case OP_LOR: {
                emit(n.a);
                const std::size_t decided = jump(n.op == OP_LAND ? S_AND_THEN : S_OR_ELSE, -1);
                conditional++;
                emit(n.b);
                conditional--;
                put(S_BOOL, 0);
                land(decided);
                break;
            }
            default:
                fits = false;
                break;
            }
        }

        void build() {
            if (out.root_ < 0) {
                return;
            }

            keys.assign(out.nodes_.size(), std::string());
            sizes.assign(out.nodes_.size(), 0);
            describe(out.root_);

            // One value of room for what is under the first one put.
            depth = 1;
            deepest = 1;
            emit(out.root_);

            if (fits && deepest < PROGRAM_STACK) {
                out.code_ = std::move(code);
            }
        }
    };

    expr expr::compile(const std::string &text, name_table &names) {
        expr result;
        result.text_ = text;

        parser p{ text, names, result };
        result.root_ = p.logical_or();
        p.skip();
        if (p.pos != text.size()) {
            p.fail("unexpected text");
        }

        program_builder(result).build();
        return result;
    }

    double expr::eval(eval_context &ctx) const {
        if (!code_.empty()) {
            return run(ctx);
        }

        return root_ < 0 ? 0 : eval_node(root_, ctx);
    }

    double expr::eval_tree(eval_context &ctx) const {
        return root_ < 0 ? 0 : eval_node(root_, ctx);
    }

    template <typename T>
    static inline double load(eval_context &ctx, const std::uint32_t addr) {
        T v;
        if (!ctx.read || !ctx.read(ctx.opaque, addr, &v, sizeof(T))) {
            ctx.fault = true;
            return 0;
        }
        return v;
    }

    double expr::run(eval_context &ctx) const {
        double stack[PROGRAM_STACK];
        double kept[PROGRAM_KEPT];
        // `top` is the value on top of the stack; `sp` points at the one below it.
        double *sp = stack;
        double top = 0;

        const step *const first = code_.data();
        const step *const end = first + code_.size();

        for (const step *pc = first; pc != end; pc++) {
            const step &s = *pc;

            switch (s.op) {
            case S_K:
                *sp++ = top;
                top = s.k;
                break;
            case S_REG:
                *sp++ = top;
                top = ctx.regs[s.base];
                break;
            case S_CPSR:
                *sp++ = top;
                top = ctx.cpsr;
                break;
            case S_I:
                *sp++ = top;
                top = ctx.i;
                break;
            case S_P:
                *sp++ = top;
                top = ctx.p;
                break;
            case S_VAR:
                *sp++ = top;
                top = (ctx.vars && s.arg < ctx.vars->size()) ? (*ctx.vars)[s.arg] : 0;
                break;
            case S_KEPT:
                *sp++ = top;
                top = kept[s.arg];
                break;
            case S_KEEP:
                kept[s.arg] = top;
                break;
            case S_REGN:
                top = ctx.regs[to_u32(top) & 15];
                break;

            // A read whose address is what is on the stack, plus a constant.
            case S_U8:
                top = load<std::uint8_t>(ctx, to_u32(top + s.k));
                break;
            case S_U16:
                top = load<std::uint16_t>(ctx, to_u32(top + s.k));
                break;
            case S_U32:
                top = load<std::uint32_t>(ctx, to_u32(top + s.k));
                break;
            case S_S8:
                top = load<std::int8_t>(ctx, to_u32(top + s.k));
                break;
            case S_S16:
                top = load<std::int16_t>(ctx, to_u32(top + s.k));
                break;
            case S_S32:
                top = load<std::int32_t>(ctx, to_u32(top + s.k));
                break;
            case S_F32:
                top = load<float>(ctx, to_u32(top + s.k));
                break;

            // The same from a register or `p`, plus a constant.
            case S_U8_AT:
                *sp++ = top;
                top = load<std::uint8_t>(ctx, to_u32((s.base < 16 ? ctx.regs[s.base] : ctx.p) + s.k));
                break;
            case S_U16_AT:
                *sp++ = top;
                top = load<std::uint16_t>(ctx, to_u32((s.base < 16 ? ctx.regs[s.base] : ctx.p) + s.k));
                break;
            case S_U32_AT:
                *sp++ = top;
                top = load<std::uint32_t>(ctx, to_u32((s.base < 16 ? ctx.regs[s.base] : ctx.p) + s.k));
                break;
            case S_S8_AT:
                *sp++ = top;
                top = load<std::int8_t>(ctx, to_u32((s.base < 16 ? ctx.regs[s.base] : ctx.p) + s.k));
                break;
            case S_S16_AT:
                *sp++ = top;
                top = load<std::int16_t>(ctx, to_u32((s.base < 16 ? ctx.regs[s.base] : ctx.p) + s.k));
                break;
            case S_S32_AT:
                *sp++ = top;
                top = load<std::int32_t>(ctx, to_u32((s.base < 16 ? ctx.regs[s.base] : ctx.p) + s.k));
                break;
            case S_F32_AT:
                *sp++ = top;
                top = load<float>(ctx, to_u32((s.base < 16 ? ctx.regs[s.base] : ctx.p) + s.k));
                break;

            case S_BITS: {
                const std::uint32_t raw = to_u32(top);
                float v;
                std::memcpy(&v, &raw, 4);
                top = v;
                break;
            }
            case S_ABS:
                top = std::fabs(top);
                break;
            case S_NOT:
                top = static_cast<std::uint32_t>(~to_u32(top));
                break;
            case S_NEG:
                top = -top;
                break;
            case S_LNOT:
                top = (top == 0);
                break;
            case S_BOOL:
                top = (top != 0);
                break;

            // Two values: the first is below the top.
            case S_FX:
                --sp;
                top = std::ldexp(*sp, -static_cast<int>(top));
                break;
            case S_MIN:
                --sp;
                top = std::min(*sp, top);
                break;
            case S_MAX:
                --sp;
                top = std::max(*sp, top);
                break;
            case S_SAR:
                --sp;
                top = static_cast<std::int32_t>(to_u32(*sp)) >> (to_u32(top) & 31);
                break;
            case S_ADD:
                --sp;
                top = *sp + top;
                break;
            case S_SUB:
                --sp;
                top = *sp - top;
                break;
            case S_MUL:
                --sp;
                top = *sp * top;
                break;
            case S_SHL:
                --sp;
                top = static_cast<std::uint32_t>(to_u32(*sp) << (to_u32(top) & 31));
                break;
            case S_SHR:
                --sp;
                top = to_u32(*sp) >> (to_u32(top) & 31);
                break;
            case S_AND:
                --sp;
                top = to_u32(*sp) & to_u32(top);
                break;
            case S_OR:
                --sp;
                top = to_u32(*sp) | to_u32(top);
                break;
            case S_XOR:
                --sp;
                top = to_u32(*sp) ^ to_u32(top);
                break;
            case S_EQ:
                --sp;
                top = (*sp == top);
                break;
            case S_NE:
                --sp;
                top = (*sp != top);
                break;
            case S_LT:
                --sp;
                top = (*sp < top);
                break;
            case S_LE:
                --sp;
                top = (*sp <= top);
                break;
            case S_GT:
                --sp;
                top = (*sp > top);
                break;
            case S_GE:
                --sp;
                top = (*sp >= top);
                break;

            // The second value a constant.
            case S_ADD_K:
                top = top + s.k;
                break;
            case S_SUB_K:
                top = top - s.k;
                break;
            case S_K_SUB:
                top = s.k - top;
                break;
            case S_MUL_K:
                top = top * s.k;
                break;
            case S_DIV_K:
                top = top / s.k;
                break;
            case S_MOD_K:
                top = std::fmod(top, s.k);
                break;
            case S_SHL_K:
                top = static_cast<std::uint32_t>(to_u32(top) << s.arg);
                break;
            case S_SHR_K:
                top = to_u32(top) >> s.arg;
                break;
            case S_AND_K:
                top = to_u32(top) & s.arg;
                break;
            case S_OR_K:
                top = to_u32(top) | s.arg;
                break;
            case S_XOR_K:
                top = to_u32(top) ^ s.arg;
                break;
            case S_EQ_K:
                top = (top == s.k);
                break;
            case S_NE_K:
                top = (top != s.k);
                break;
            case S_LT_K:
                top = (top < s.k);
                break;
            case S_LE_K:
                top = (top <= s.k);
                break;
            case S_GT_K:
                top = (top > s.k);
                break;
            case S_GE_K:
                top = (top >= s.k);
                break;

            // A division: the divisor is on top; without one the result is
            // zero and the dividend is not worked out.
            case S_DIVISOR:
                if (top == 0) {
                    top = 0;
                    pc = first + s.arg - 1;
                }
                break;
            case S_DIV:
                --sp;
                top = top / *sp;
                break;
            case S_MOD:
                --sp;
                top = std::fmod(top, *sp);
                break;

            // What is worked out only when it is needed.
            case S_ELSE:
                if (top == 0) {
                    pc = first + s.arg - 1;
                }
                top = *--sp;
                break;
            case S_JUMP:
                pc = first + s.arg - 1;
                break;
            case S_AND_THEN:
                if (top == 0) {
                    top = 0;
                    pc = first + s.arg - 1;
                } else {
                    top = *--sp;
                }
                break;
            case S_OR_ELSE:
                if (top != 0) {
                    top = 1;
                    pc = first + s.arg - 1;
                } else {
                    top = *--sp;
                }
                break;

            default:
                return 0;
            }
        }

        return top;
    }

    double expr::eval_node(const std::int32_t index, eval_context &ctx) const {
        const node &n = nodes_[static_cast<std::size_t>(index)];

        auto memory = [&](const std::uint32_t size, void *out) {
            const std::uint32_t addr = to_u32(eval_node(n.a, ctx));
            if (!ctx.read || !ctx.read(ctx.opaque, addr, out, size)) {
                ctx.fault = true;
                std::memset(out, 0, size);
            }
        };

        switch (n.op) {
        case OP_NUM:
            return n.value;
        case OP_REG:
            return ctx.regs[static_cast<int>(n.value)];
        case OP_REGN:
            return ctx.regs[to_u32(eval_node(n.a, ctx)) & 15];
        case OP_CPSR:
            return ctx.cpsr;
        case OP_I:
            return ctx.i;
        case OP_P:
            return ctx.p;
        case OP_VAR: {
            const std::size_t slot = static_cast<std::size_t>(n.value);
            return (ctx.vars && slot < ctx.vars->size()) ? (*ctx.vars)[slot] : 0;
        }
        case OP_U8: {
            std::uint8_t v;
            memory(1, &v);
            return v;
        }
        case OP_U16: {
            std::uint16_t v;
            memory(2, &v);
            return v;
        }
        case OP_U32: {
            std::uint32_t v;
            memory(4, &v);
            return v;
        }
        case OP_S8: {
            std::int8_t v;
            memory(1, &v);
            return v;
        }
        case OP_S16: {
            std::int16_t v;
            memory(2, &v);
            return v;
        }
        case OP_S32: {
            std::int32_t v;
            memory(4, &v);
            return v;
        }
        case OP_F32: {
            float v;
            memory(4, &v);
            return v;
        }
        case OP_FX:
            return std::ldexp(eval_node(n.a, ctx), -static_cast<int>(eval_node(n.b, ctx)));
        case OP_BITS: {
            const std::uint32_t raw = to_u32(eval_node(n.a, ctx));
            float v;
            std::memcpy(&v, &raw, 4);
            return v;
        }
        case OP_MIN:
            return std::min(eval_node(n.a, ctx), eval_node(n.b, ctx));
        case OP_MAX:
            return std::max(eval_node(n.a, ctx), eval_node(n.b, ctx));
        case OP_ABS:
            return std::fabs(eval_node(n.a, ctx));
        case OP_SEL:
            return eval_node(n.a, ctx) != 0 ? eval_node(n.b, ctx) : eval_node(n.c, ctx);
        case OP_SAR:
            return static_cast<std::int32_t>(to_u32(eval_node(n.a, ctx))) >> (to_u32(eval_node(n.b, ctx)) & 31);
        case OP_ADD:
            return eval_node(n.a, ctx) + eval_node(n.b, ctx);
        case OP_SUB:
            return eval_node(n.a, ctx) - eval_node(n.b, ctx);
        case OP_MUL:
            return eval_node(n.a, ctx) * eval_node(n.b, ctx);
        case OP_DIV: {
            const double divisor = eval_node(n.b, ctx);
            return divisor == 0 ? 0 : eval_node(n.a, ctx) / divisor;
        }
        case OP_MOD: {
            const double divisor = eval_node(n.b, ctx);
            return divisor == 0 ? 0 : std::fmod(eval_node(n.a, ctx), divisor);
        }
        case OP_SHL:
            return static_cast<std::uint32_t>(to_u32(eval_node(n.a, ctx)) << (to_u32(eval_node(n.b, ctx)) & 31));
        case OP_SHR:
            return to_u32(eval_node(n.a, ctx)) >> (to_u32(eval_node(n.b, ctx)) & 31);
        case OP_AND:
            return to_u32(eval_node(n.a, ctx)) & to_u32(eval_node(n.b, ctx));
        case OP_OR:
            return to_u32(eval_node(n.a, ctx)) | to_u32(eval_node(n.b, ctx));
        case OP_XOR:
            return to_u32(eval_node(n.a, ctx)) ^ to_u32(eval_node(n.b, ctx));
        case OP_NOT:
            return static_cast<std::uint32_t>(~to_u32(eval_node(n.a, ctx)));
        case OP_NEG:
            return -eval_node(n.a, ctx);
        case OP_LNOT:
            return eval_node(n.a, ctx) == 0;
        case OP_EQ:
            return eval_node(n.a, ctx) == eval_node(n.b, ctx);
        case OP_NE:
            return eval_node(n.a, ctx) != eval_node(n.b, ctx);
        case OP_LT:
            return eval_node(n.a, ctx) < eval_node(n.b, ctx);
        case OP_LE:
            return eval_node(n.a, ctx) <= eval_node(n.b, ctx);
        case OP_GT:
            return eval_node(n.a, ctx) > eval_node(n.b, ctx);
        case OP_GE:
            return eval_node(n.a, ctx) >= eval_node(n.b, ctx);
        case OP_LAND:
            return eval_node(n.a, ctx) != 0 && eval_node(n.b, ctx) != 0;
        case OP_LOR:
            return eval_node(n.a, ctx) != 0 || eval_node(n.b, ctx) != 0;
        default:
            return 0;
        }
    }
}
