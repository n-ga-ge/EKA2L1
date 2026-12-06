// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The stand-ins and their table (cpu/dyncom/standin.h has the contract).
//
// Each is written from the routine it stands in for, path by path, so that
// the scratch registers and the flags come out as the routine leaves them,
// and each counts the instructions of the path it took. The comments say what
// a routine does in this file's own words: the firmware's code is not quoted
// here, nor anywhere else in the repository. tools/standins in the arcade
// repository runs each stand-in against the guest's own code; one that is
// changed must pass it again.
//
// Adding one: write it here, add its line to ROUTINES with the hashes that
// `tools/standins/sig.py` prints, add a case generator to the test.
#include "standin_detail.h"

#include <algorithm>

namespace eka2l1::arm::standin {
    namespace {
        using namespace detail;

        // ---------------------------------------------------------------
        // The N-Gage firmware's integer division (EUSER.DLL). ARM9 has no
        // divide instruction, so every `/` and `%` a game or the firmware
        // compiles is a call of one of these four.
        // ---------------------------------------------------------------

        /// The routine the other three call: r0 / r1, unsigned, the quotient
        /// in r3 and the remainder in r0. Returns the instructions it takes,
        /// or 0 for a division by zero, which the routine reports itself.
        std::uint32_t euser_divide(ARMul_State *cpu) {
            const std::uint32_t dividend = cpu->Reg[0];
            const std::uint32_t divisor = cpu->Reg[1];

            if (divisor == 0) {
                return 0;
            }

            // Six instructions look a divisor up to 16 up in a table of
            // routines for particular divisors, and enter the one there is.
            std::uint32_t count = 6;

            switch (divisor) {
            case 1:
            case 2:
            case 4:
            case 8:
            case 16: {
                // A shift and a mask, three instructions. r2 is not touched,
                // and the flags are those of the table entry tested for zero:
                // an address in the firmware, so only the carry is set.
                cpu->Reg[3] = dividend / divisor;
                cpu->Reg[0] = dividend & (divisor - 1);
                cpu->NFlag = 0;
                cpu->ZFlag = 0;
                cpu->CFlag = 1;
                cpu->VFlag = 0;
                return count + 3;
            }

            case 5:
            case 7:
            case 10: {
                // The quotient is estimated with shifts and adds (a series for
                // the reciprocal), which can come out one too low; a last
                // subtraction, whose flags the routine returns with, tells,
                // and the estimate is corrected. r2 is left holding the
                // estimate times the divisor, or half of that for 10.
                std::uint32_t quotient = dividend;
                std::uint32_t remainder = dividend - divisor;

                if (divisor == 7) {
                    quotient >>= 1;
                    quotient += quotient >> 3;
                    quotient += quotient >> 6;
                    quotient += quotient >> 12;
                    quotient += quotient >> 24;
                    quotient >>= 2;
                    cpu->Reg[2] = (quotient << 3) - quotient;
                    remainder = subs(cpu, remainder, cpu->Reg[2]);
                    count += 13;
                } else {
                    quotient -= quotient >> 2;
                    quotient += quotient >> 4;
                    quotient += quotient >> 8;
                    quotient += quotient >> 16;
                    quotient >>= (divisor == 10) ? 3 : 2;
                    cpu->Reg[2] = quotient + (quotient << 2);
                    remainder = subs(cpu, remainder, (divisor == 10) ? (cpu->Reg[2] << 1) : cpu->Reg[2]);
                    count += 12;
                }

                if (cpu->NFlag) {
                    remainder += divisor;
                } else {
                    quotient++;
                }

                cpu->Reg[3] = quotient;
                cpu->Reg[0] = remainder;
                return count;
            }

            default:
                break;
            }

            // The general case is a shift-and-subtract division, eight bits of
            // the quotient a round. First the divisor is moved up a byte at a
            // time while it still fits under the dividend (three instructions
            // a try); that is the number of rounds after the first.
            std::uint32_t shifted = divisor;
            std::uint32_t rounds = 0;

            count++;

            for (;;) {
                count += 3;

                const std::uint32_t before = shifted;
                if (before <= (dividend >> 8)) {
                    shifted <<= 8;
                    rounds++;
                }

                if (before >= (dividend >> 8)) {
                    break;
                }
            }

            // The first round is entered at the first bit of the quotient that
            // can be set, found by up to seven comparisons of two instructions
            // each; a step of a round is three instructions, and the step the
            // round is entered at lacks its first one.
            std::uint32_t entry = 0;
            for (std::uint32_t k = 1; k <= 7; k++) {
                if (shifted > (dividend >> k)) {
                    entry = k;
                    break;
                }
            }

            if (entry == 1) {
                count += 2 + 3;
            } else if (entry) {
                count += 2 * entry + 2 + 3 * (entry - 1);
            } else {
                count += 14 + 1 + 24;
            }

            // Two instructions end a round, a further round is 27, the return
            // is one. The routine ends when the divisor is back where it
            // started, and returns with the flags of that comparison: equal.
            count += 2 + rounds * 27 + 1;

            cpu->Reg[0] = dividend % divisor;
            cpu->Reg[2] = divisor;
            cpu->Reg[3] = dividend / divisor;
            cpu->NFlag = 0;
            cpu->ZFlag = 1;
            cpu->CFlag = 1;
            cpu->VFlag = 0;
            return count;
        }

        std::uint32_t euser_udivmod(ARMul_State *cpu, std::uint32_t) {
            const std::uint32_t count = euser_divide(cpu);
            if (!count) {
                return 0;
            }

            branch_exchange(cpu, cpu->Reg[14]);
            return count;
        }

        /// Unsigned r0 / r1 in r0. The routine keeps its return address in r12
        /// while it calls the division, and returns without putting it back
        /// in the link register, which is left pointing into the routine.
        std::uint32_t euser_udiv(ARMul_State *cpu, const std::uint32_t pc) {
            const std::uint32_t count = euser_divide(cpu);
            if (!count) {
                return 0;
            }

            cpu->Reg[12] = cpu->Reg[14];
            cpu->Reg[14] = pc + 8;
            cpu->Reg[0] = cpu->Reg[3];
            branch_exchange(cpu, cpu->Reg[12]);
            return count + 4;
        }

        /// Signed r0 / r1 in r0. Both operands are made positive, with the
        /// sign of the result kept in r12 (the divisor's sign bit, inverted
        /// all over when the dividend is negative); the quotient is negated
        /// when that is negative, and the routine returns with the flags of
        /// r12 compared with zero. Six instructions before the division and
        /// five after.
        std::uint32_t euser_sdiv(ARMul_State *cpu, std::uint32_t) {
            const std::uint32_t dividend = cpu->Reg[0];
            const std::uint32_t divisor = cpu->Reg[1];

            if (divisor == 0) {
                return 0;
            }

            const std::uint32_t sign = (divisor & 0x80000000U) ^ ((dividend & 0x80000000U) ? 0xFFFFFFFFU : 0);

            cpu->Reg[1] = (divisor & 0x80000000U) ? (0 - divisor) : divisor;
            cpu->Reg[0] = (dividend & 0x80000000U) ? (0 - dividend) : dividend;
            cpu->Reg[12] = sign;

            const std::uint32_t count = euser_divide(cpu);

            cpu->Reg[0] = (sign & 0x80000000U) ? (0 - cpu->Reg[3]) : cpu->Reg[3];
            subs(cpu, sign, 0);
            branch_exchange(cpu, cpu->Reg[14]);
            return count + 11;
        }

        /// Signed r0 % r1 in r0, with the sign of the dividend, which the
        /// routine keeps in r12 and returns with the sign and zero flags of
        /// (the carry and overflow flags stay as the division left them).
        /// Six instructions before the division and four after.
        std::uint32_t euser_smod(ARMul_State *cpu, std::uint32_t) {
            const std::uint32_t dividend = cpu->Reg[0];
            const std::uint32_t divisor = cpu->Reg[1];

            if (divisor == 0) {
                return 0;
            }

            cpu->Reg[1] = (divisor & 0x80000000U) ? (0 - divisor) : divisor;
            cpu->Reg[0] = (dividend & 0x80000000U) ? (0 - dividend) : dividend;
            cpu->Reg[12] = dividend;

            const std::uint32_t count = euser_divide(cpu);

            set_nz(cpu, dividend);
            if (dividend & 0x80000000U) {
                cpu->Reg[0] = 0 - cpu->Reg[0];
            }

            branch_exchange(cpu, cpu->Reg[14]);
            return count + 10;
        }

        // ---------------------------------------------------------------
        // The signed division of the ARM compiler's runtime library, which
        // every `/` and `%` of a program built with that compiler calls: on
        // a phone of S60 3rd Edition (N-Gage 2.0) that is every game. The
        // Nokia 5320's firmware has three copies of it, alike but for one
        // branch, and a program may carry one of its own, so the routine is
        // found by its code wherever it is.
        // ---------------------------------------------------------------

        /// r0 / r1: the quotient in r0, the remainder in r1 with the sign of
        /// the dividend.
        ///
        /// The routine divides the two magnitudes by shifting and
        /// subtracting, a quotient bit a step. Operands that are both
        /// positive take a short way for quotients under 2, under 16 and
        /// under 256, which leaves r3 alone and returns with the flags of the
        /// last trial subtraction. Everything else (an operand negative, or a
        /// larger quotient) takes the long way: the divisor is shifted up six
        /// bits at a time, at most four times, until the quotient fits; then
        /// come rounds of six steps, one more than the shifts, with the
        /// divisor shifted back between them. That way ends by setting the
        /// signs from r3, in which the two operands' signs were kept (zero
        /// when both were positive), so it returns r3 as all ones or zero,
        /// with the sign and zero flags of that and the dividend's sign in
        /// the carry; the overflow flag is the last trial subtraction's.
        ///
        /// Either way r2 is left with the quotient's magnitude less its
        /// lowest bit, and r12 with what the last step compared: half of what
        /// was left of the dividend before the last two steps, less the
        /// divisor. A division by zero is the routine's own business.
        std::uint32_t rvct_divide(ARMul_State *cpu, const bool unsigned_entry) {
            const std::uint32_t n = cpu->Reg[0];
            const std::uint32_t d = cpu->Reg[1];

            if (d == 0) {
                return 0;
            }

            const bool with_signs = !unsigned_entry && (((n | d) & 0x80000000U) != 0);
            const bool n_negative = with_signs && ((n & 0x80000000U) != 0);
            const bool d_negative = with_signs && ((d & 0x80000000U) != 0);
            const std::uint32_t dividend = n_negative ? (0 - n) : n;
            const std::uint32_t divisor = d_negative ? (0 - d) : d;
            const std::uint32_t quotient = dividend / divisor;
            const std::uint32_t remainder = dividend % divisor;

            // What was left of the dividend before the last two steps, and
            // before the last one.
            const std::uint32_t before_two = dividend - divisor * (quotient & ~3U);
            const std::uint32_t before_one = dividend - divisor * (quotient & ~1U);

            std::uint32_t count = 0;
            bool long_way = true;
            bool shifted = false;

            if (unsigned_entry) {
                // Three instructions, then the short ways' last three or
                // seven steps, or two more and the long way.
                if ((dividend >> 4) < divisor) {
                    count = 16;
                    long_way = false;
                } else if ((dividend >> 8) < divisor) {
                    count = 30;
                    long_way = false;
                } else {
                    count = 7;
                    shifted = true;
                }
            } else if (!with_signs) {
                if ((dividend >> 1) < divisor) {
                    count = 9;
                    long_way = false;
                } else if ((dividend >> 4) < divisor) {
                    count = 20;
                    long_way = false;
                } else if ((dividend >> 8) < divisor) {
                    count = 34;
                    long_way = false;
                } else {
                    count = 11;
                    shifted = true;
                }
            } else if ((dividend >> 4) < divisor) {
                // The long way's end with two steps of a round and no shift.
                count = 25;
            } else if ((dividend >> 8) < divisor) {
                // And with one whole round.
                count = 39;
            } else {
                count = 10;
                shifted = true;
            }

            if (shifted) {
                // The shifts: four instructions for each of the first two,
                // eight for the third and the fourth together. No shift
                // overflows: the divisor was at most the dividend's top 24
                // bits each time one was made.
                std::uint32_t shifts = 1;
                const std::uint32_t top = dividend >> 8;
                if (top < (divisor << 6)) {
                    count += 4;
                } else if (top < (divisor << 12)) {
                    shifts = 2;
                    count += 8;
                } else {
                    shifts = (top < (divisor << 18)) ? 3 : 4;
                    count += 16;
                }

                // A round is 19 instructions, going round again one more,
                // and the end ten.
                count += (shifts + 1) * 19 + shifts + 10;
            }

            cpu->Reg[2] = quotient >> 1;
            cpu->Reg[12] = (before_two >> 1) - divisor;

            // The last trial subtraction: all four flags on the short way,
            // the overflow flag on the long one.
            subs(cpu, before_one, divisor);

            if (long_way) {
                const bool differ = n_negative != d_negative;
                cpu->Reg[3] = differ ? 0xFFFFFFFFU : 0;
                set_nz(cpu, cpu->Reg[3]);
                cpu->CFlag = n_negative ? 1 : 0;
                cpu->Reg[0] = differ ? (0 - quotient) : quotient;
                cpu->Reg[1] = n_negative ? (0 - remainder) : remainder;
            } else {
                cpu->Reg[0] = quotient;
                cpu->Reg[1] = remainder;
            }

            branch_exchange(cpu, cpu->Reg[14]);
            return count;
        }

        std::uint32_t rvct_idivmod(ARMul_State *cpu, std::uint32_t) {
            return rvct_divide(cpu, false);
        }

        /// The unsigned division of the same library: an entry of its own
        /// behind the signed routine, three instructions that go on in that
        /// routine's code as operands that are both positive do, without the
        /// way for quotients under 2 and for operands of any size.
        std::uint32_t rvct_uidivmod(ARMul_State *cpu, std::uint32_t) {
            return rvct_divide(cpu, true);
        }

        // ---------------------------------------------------------------
        // The N-Gage 2.0 runtime's back buffer (ngibackbuffer.dll, which
        // comes with the N-Gage application and is loaded into every game):
        // a game that draws 16-bit pixels has them turned into the screen's
        // 32-bit ones here, a line at a time, on every frame. The library is
        // loaded wherever there is room, so the loop is found by its code.
        // ---------------------------------------------------------------

        /// The loop over a line: r0 the 16-bit pixels, read a word (two
        /// pixels) at a time, r1 the pixels left, two fewer every turn, r2
        /// where the 32-bit pixels go. A turn is 20 instructions; it leaves
        /// r3 at the second pixel it wrote, and in r12 and lr parts of that
        /// pixel as it was being put together. The loop ends when the count
        /// reaches zero, with the flags of that subtraction, so a count that
        /// is odd or zero is not one this does; nor are words that are not
        /// at multiples of four, or lines that lie over each other.
        std::uint32_t ngi_line_565_to_888(ARMul_State *cpu, const std::uint32_t pc) {
            const std::uint32_t source = cpu->Reg[0];
            const std::uint32_t pixels = cpu->Reg[1];
            const std::uint32_t target = cpu->Reg[2];
            const std::uint32_t turns = pixels / 2;

            if ((pixels == 0) || (pixels & 1) || (pixels > 0x100000) || ((source | target) & 3)
                || overlap(source, 4 * turns, target, 8 * turns)
                || !range_ok(cpu, source, 4 * turns, false) || !range_ok(cpu, target, 8 * turns, true)) {
                return 0;
            }

            const std::uint32_t page = static_cast<std::uint32_t>(cpu->mem_cache_->page_mask) + 1;
            std::uint32_t last = 0;
            std::uint32_t turns_done = turns;

            for (std::uint32_t done = 0; done < turns;) {
                const std::uint32_t from = source + 4 * done;
                const std::uint32_t to = target + 8 * done;

                if (page - (to & (page - 1)) < 8) {
                    // A turn whose two pixels lie in two pages.
                    const std::uint8_t *in = readable(cpu, from, 4);
                    std::uint8_t *first = writable(cpu, to, 4);
                    std::uint8_t *second = writable(cpu, to + 4, 4);

                    if (!in || !first || !second) {
                        turns_done = done;
                        break;
                    }

                    last = get<std::uint32_t>(in);
                    put<std::uint32_t>(first, ((last & 0xF800U) << 8) | ((last & 0x7E0U) << 5) | ((last & 0x1FU) << 3));
                    put<std::uint32_t>(second, ((last >> 27) << 19) | ((last & 0x07E00000U) >> 11) | ((last & 0x001F0000U) >> 13));
                    done++;
                    continue;
                }

                // As many turns as stay inside the page on either side.
                const std::uint32_t run = std::min({ turns - done, (page - (from & (page - 1))) / 4, (page - (to & (page - 1))) / 8 });
                const std::uint8_t *in = readable(cpu, from, 4 * run);
                std::uint8_t *out = writable(cpu, to, 8 * run);

                if (!in || !out) {
                    // Cannot be: range_ok() had every page. What is done
                    // stays done, and the loop's own code does the rest.
                    turns_done = done;
                    break;
                }

                for (std::uint32_t n = 0; n < run; n++) {
                    last = get<std::uint32_t>(in + 4 * n);
                    put<std::uint32_t>(out + 8 * n, ((last & 0xF800U) << 8) | ((last & 0x7E0U) << 5) | ((last & 0x1FU) << 3));
                    put<std::uint32_t>(out + 8 * n + 4, ((last >> 27) << 19) | ((last & 0x07E00000U) >> 11) | ((last & 0x001F0000U) >> 13));
                }

                done += run;
            }

            if (turns_done == 0) {
                return 0;
            }

            // The state after that many turns: at the loop's end when they
            // were all of them, at its first instruction otherwise.
            const std::uint32_t left = pixels - 2 * turns_done;
            cpu->Reg[0] = source + 4 * turns_done;
            cpu->Reg[1] = left;
            cpu->Reg[2] = target + 8 * turns_done;
            cpu->Reg[3] = target + 8 * turns_done - 4;
            cpu->Reg[12] = ((last >> 27) << 19) | ((last & 0x07E00000U) >> 11);
            cpu->Reg[14] = last & 0x07E00000U;
            subs(cpu, left + 2, 2);
            cpu->Reg[15] = left ? pc : (pc + 80);
            return 20 * turns_done;
        }

        // ---------------------------------------------------------------
        // TBitmapUtil of the firmware's FBSCLI.DLL: a game that draws into a
        // bitmap one pixel at a time calls these two for every pixel.
        //
        // The object, as far as these use it: +4 the address of the word the
        // position is in, +8 the bitmap's first word, +0xc the end of its
        // words, +0x10 the bits of a pixel, +0x18 the position's bit in the
        // word, +0x1c the mask of a pixel.
        // ---------------------------------------------------------------

        /// TBitmapUtil::SetPixel(TUint32): r0 the object, r1 the colour. The
        /// pixel's bits are cleared in the word and the word stored, then the
        /// masked colour is put in and the word stored again; the routine
        /// reads the object's fields anew for the second half, and returns
        /// through r0. Nineteen instructions.
        std::uint32_t fbscli_set_pixel(ARMul_State *cpu, std::uint32_t) {
            const std::uint32_t self = cpu->Reg[0];
            std::uint8_t *fields = readable(cpu, self + 4, 0x1C);
            if (!fields) {
                return 0;
            }

            // A word that is part of the object would change the fields
            // between the two halves: left to the routine.
            const std::uint32_t word_at = get<std::uint32_t>(fields);
            std::uint8_t *word = writable(cpu, word_at, 4);
            if (!word || (word_at & 3) || overlap(word_at, 4, self + 4, 0x1C)) {
                return 0;
            }

            const std::uint32_t mask = get<std::uint32_t>(fields + 0x18);
            const std::uint32_t shift = get<std::uint32_t>(fields + 0x14);

            // Both shifts are by a register and set the carry; the sign and
            // zero flags at the end are those of the word as it is stored.
            const std::uint32_t cleared = get<std::uint32_t>(word) & ~lsls_by_register(cpu, mask, shift);
            const std::uint32_t result = lsls_by_register(cpu, cpu->Reg[1] & mask, shift) | cleared;
            put<std::uint32_t>(word, result);
            set_nz(cpu, result);

            cpu->Reg[1] = result;
            cpu->Reg[2] = mask;
            cpu->Reg[3] = word_at;
            cpu->Reg[0] = cpu->Reg[14];
            branch_exchange(cpu, cpu->Reg[14]);
            return 19;
        }

        /// TBitmapUtil::IncXPos(): r0 the object. The bit position goes up by
        /// a pixel; past the end of the word it starts over in the next word,
        /// and past the end of the bitmap's words at the first one. Eight
        /// instructions when the position stays in its word, sixteen for a
        /// new word, eighteen at the end of the bitmap.
        std::uint32_t fbscli_inc_x_pos(ARMul_State *cpu, std::uint32_t) {
            const std::uint32_t self = cpu->Reg[0];
            std::uint8_t *fields = writable(cpu, self + 4, 0x18);
            if (!fields) {
                return 0;
            }

            std::uint32_t count = 8;

            cpu->Reg[2] = self;
            cpu->Reg[1] = get<std::uint32_t>(fields + 0x0C);
            cpu->Reg[0] = adds(cpu, get<std::uint32_t>(fields + 0x14), cpu->Reg[1]);
            put<std::uint32_t>(fields + 0x14, cpu->Reg[0]);

            // The routine returns with the flags of its last comparison: this
            // one, or the one with the end of the bitmap.
            subs(cpu, cpu->Reg[0], 0x1F);

            if (!flags_le(cpu)) {
                put<std::uint32_t>(fields + 0x14, 0);
                cpu->Reg[0] = adds(cpu, get<std::uint32_t>(fields), 4);
                put<std::uint32_t>(fields, cpu->Reg[0]);
                cpu->Reg[1] = get<std::uint32_t>(fields + 0x08);
                subs(cpu, cpu->Reg[0], cpu->Reg[1]);
                count += 8;

                if (cpu->CFlag) {
                    cpu->Reg[0] = get<std::uint32_t>(fields + 0x04);
                    put<std::uint32_t>(fields, cpu->Reg[0]);
                    count += 2;
                }
            }

            branch_exchange(cpu, cpu->Reg[14]);
            return count;
        }

        // ---------------------------------------------------------------
        // The glyph cache of the firmware's font store (FNTSTR.DLL): every
        // character a game draws is looked up in a table that is walked
        // from end to end when the character is not in it.
        //
        // The cache: +4 its table of entries, +8 how many, +0xc a clock. An
        // entry: +0 the character, +0x20 the font, +0x24 the clock's value
        // when it was last found.
        // ---------------------------------------------------------------

        /// r0 the cache, r1 the font, r2 the character, r3 where an index
        /// goes: of the first free slot, else of the entry found longest ago.
        /// Returns the entry in r0, or 0.
        ///
        /// The walk starts at the slot the character's remainder by the size
        /// of the table names (the firmware's signed remainder, reached
        /// through a thunk) and wraps at the end. A slot costs 18
        /// instructions when it is free, 20 when it holds another font's
        /// character and 23 for another character of the font, one more
        /// where the walk wraps and two more where a slot becomes the
        /// candidate for the index.
        std::uint32_t fntstr_find_glyph(ARMul_State *cpu, const std::uint32_t pc) {
            const std::uint32_t self = cpu->Reg[0];
            const std::uint32_t font = cpu->Reg[1];
            const std::uint32_t code = cpu->Reg[2];
            const std::uint32_t index_at = cpu->Reg[3];

            std::uint8_t *fields = writable(cpu, self + 4, 12);
            std::uint8_t *index_out = writable(cpu, index_at, 4);
            if (!fields || !index_out || (index_at & 3) || overlap(index_at, 4, self + 4, 12)) {
                return 0;
            }

            const std::uint32_t table = get<std::uint32_t>(fields);
            const std::uint32_t entries = get<std::uint32_t>(fields + 4);

            // The routine divides by the number of entries.
            if (entries == 0) {
                return 0;
            }

            // What the routine has written to the index so far (it starts
            // with -1 for "none"). It is put there only once the stand-in
            // knows it can finish, so nothing it reads may be that word.
            std::uint32_t index_value = 0xFFFFFFFFU;

            // Fifteen instructions up to the call, two for the call, three in
            // the thunk.
            std::uint32_t count = 15 + 2 + 3;

            const std::uint32_t saved_lr = cpu->Reg[14];
            const std::uint32_t saved_r12 = cpu->Reg[12];
            const std::uint32_t saved_flags[4] = { cpu->NFlag, cpu->ZFlag, cpu->CFlag, cpu->VFlag };

            const auto undo = [&]() {
                cpu->Reg[0] = self;
                cpu->Reg[1] = font;
                cpu->Reg[2] = code;
                cpu->Reg[3] = index_at;
                cpu->Reg[12] = saved_r12;
                cpu->Reg[14] = saved_lr;
                cpu->NFlag = saved_flags[0];
                cpu->ZFlag = saved_flags[1];
                cpu->CFlag = saved_flags[2];
                cpu->VFlag = saved_flags[3];
                cpu->Reg[15] = pc;
                cpu->TFlag = 1;
                return 0U;
            };

            cpu->Reg[0] = code;
            cpu->Reg[1] = entries;
            count += euser_smod(cpu, 0);

            std::uint32_t slot = cpu->Reg[0];
            std::uint32_t oldest_stamp = 0x7FFFFFFFU;
            std::uint32_t oldest_slot = 0;
            std::uint32_t found = 0;
            count += 6;

            // A table of a negative size is not walked at all.
            if (static_cast<std::int32_t>(entries) > 0) {
                for (std::uint32_t walked = 0;;) {
                    count += 2;
                    if (static_cast<std::int32_t>(slot) >= static_cast<std::int32_t>(entries)) {
                        slot = 0;
                        count++;
                    }

                    const std::uint32_t slot_at = table + (slot << 2);
                    const std::uint8_t *slot_host = readable(cpu, slot_at, 4);
                    if (!slot_host || (slot_at & 3) || overlap(slot_at, 4, index_at, 4)) {
                        return undo();
                    }

                    const std::uint32_t entry = get<std::uint32_t>(slot_host);
                    count += 6;

                    if (entry == 0) {
                        count += 4;
                        if (index_value == 0xFFFFFFFFU) {
                            index_value = slot;
                            count += 2;
                        }
                    } else {
                        // An entry may lie across two pages, so each of its
                        // words is asked for.
                        const std::uint8_t *code_host = readable(cpu, entry, 4);
                        const std::uint8_t *font_host = readable(cpu, entry + 0x20, 4);
                        const std::uint8_t *stamp_host = readable(cpu, entry + 0x24, 4);
                        if (!code_host || !font_host || !stamp_host || (entry & 3) || overlap(entry, 0x28, index_at, 4)) {
                            return undo();
                        }

                        count += 3;
                        bool same = (get<std::uint32_t>(font_host) == font);
                        if (same) {
                            count += 3;
                            same = (get<std::uint32_t>(code_host) == code);
                        }

                        if (same) {
                            found = entry;
                            break;
                        }

                        const std::uint32_t stamp = get<std::uint32_t>(stamp_host);
                        count += 3;
                        if (static_cast<std::int32_t>(stamp) < static_cast<std::int32_t>(oldest_stamp)) {
                            oldest_stamp = stamp;
                            oldest_slot = slot;
                            count += 2;
                        }
                    }

                    walked++;
                    slot++;
                    count += 5;
                    if (static_cast<std::int32_t>(walked) >= static_cast<std::int32_t>(entries)) {
                        break;
                    }
                }
            }

            if (found) {
                // The entry is stamped with the clock, which goes on by one.
                // Six instructions, and the flags of the entry's address
                // moved into r0 with an addition of zero.
                std::uint8_t *found_stamp = writable(cpu, found + 0x24, 4);
                if (!found_stamp || overlap(found, 0x28, self + 4, 12)) {
                    return undo();
                }

                const std::uint32_t clock = get<std::uint32_t>(fields + 8);
                put<std::uint32_t>(index_out, index_value);
                put<std::uint32_t>(found_stamp, clock);
                put<std::uint32_t>(fields + 8, clock + 1);
                cpu->Reg[0] = adds(cpu, found, 0);
                count += 6;
            } else {
                // Not found: without a free slot the index is that of the
                // oldest entry. Five or six instructions; the carry and the
                // overflow flag are those of the index tested for -1, the
                // other two those of the zero returned.
                adds(cpu, index_value, 1);
                count += 5;
                if (index_value == 0xFFFFFFFFU) {
                    index_value = oldest_slot;
                    count++;
                }

                put<std::uint32_t>(index_out, index_value);
                cpu->Reg[0] = 0;
                cpu->NFlag = 0;
                cpu->ZFlag = 1;
            }

            // Six instructions restore the registers the routine saved (r3 is
            // used for r8 on the way) and return through r1; the link
            // register is left as the call of the remainder set it.
            cpu->Reg[1] = saved_lr;
            cpu->Reg[2] = slot;
            cpu->Reg[3] = cpu->Reg[8];
            cpu->Reg[12] = code;
            cpu->Reg[14] = (pc + 0x22) | 1;
            branch_exchange(cpu, saved_lr);
            return count + 6;
        }

        // ---------------------------------------------------------------
        // The emulator's own screen driver for the N-Gage (the guest library
        // scdv_v81a.dll, src/patch/scdv): a line of a bitmap goes to the
        // screen or to another bitmap through three calls a pixel
        // (CFbsDrawDevice::WriteLine in drawdvcb.cpp, WriteRgbToAddress and
        // WriteRgb of the 12-bit device, and the switch over the drawing
        // mode). This stands in for WriteLine's loop over the pixels, for
        // twelve bits a pixel and plain drawing, which is how a game's
        // picture gets to the screen through BitBlt.
        //
        // It is tied to the library as it is checked in: a rebuild changes
        // the hashes below and the stand-in is not found any more, which the
        // test says. Making WriteLine itself copy a 12-bit line in one go
        // would be the better cure; it needs the Symbian toolchain the
        // library is built with.
        // ---------------------------------------------------------------

        // Offsets in the library's code. The stand-in starts at the first
        // instruction of the loop's block and goes on at the function's end.
        constexpr std::uint32_t SCDV_LINE_LOOP = 0x2550;
        constexpr std::uint32_t SCDV_LINE_CALL_RETURN = 0x2574;
        constexpr std::uint32_t SCDV_LINE_END = 0x258C;
        constexpr std::uint32_t SCDV_COPY_PIXEL_12 = 0x2D4;
        constexpr std::uint32_t SCDV_WRITE_PIXEL_12 = 0x318;
        constexpr std::uint32_t SCDV_DRAW_MODE_PEN = 32;

        /// At the loop: r5 the device, r6 the source, r7 the destination, r9
        /// the drawing mode, r10 the number of pixels, r4 and r8 the first
        /// pixel's x. A pixel is 69 instructions.
        std::uint32_t scdv_write_line_12(ARMul_State *cpu, const std::uint32_t pc) {
            const std::uint32_t base = pc - SCDV_LINE_LOOP;
            const std::uint32_t self = cpu->Reg[5];
            const std::uint32_t pixels = cpu->Reg[10];
            std::uint32_t from = cpu->Reg[6];
            std::uint32_t to = cpu->Reg[7];

            if ((cpu->Reg[9] != SCDV_DRAW_MODE_PEN) || (pixels == 0) || (pixels > 0x10000) || (to & 1)) {
                return 0;
            }

            // The object: its class by the two functions the loop reaches
            // through the table of virtual functions, and its pixel size.
            const std::uint8_t *object = readable(cpu, self, 0x3C);
            if (!object || (self & 3)) {
                return 0;
            }

            const std::uint32_t functions = get<std::uint32_t>(object);
            const std::uint8_t *slots = readable(cpu, functions + 0xB4, 8);
            if (!slots || (functions & 3) || (get<std::uint32_t>(slots) != base + SCDV_WRITE_PIXEL_12)
                || (get<std::uint32_t>(slots + 4) != base + SCDV_COPY_PIXEL_12) || (get<std::uint32_t>(object + 0x38) != 2)) {
                return 0;
            }

            // The pixels, and nothing the loop reads again may be among those
            // it writes.
            const std::uint32_t bytes = pixels * 2;
            if (!range_ok(cpu, from, bytes, false) || !range_ok(cpu, to, bytes, true) || overlap(to, bytes, self, 0x3C)
                || overlap(to, bytes, functions + 0xB4, 8)) {
                return 0;
            }

            // A pixel: its two source bytes are read (never as a word), then
            // the pixel that is there (the driver reads it for the other
            // drawing modes), then twelve bits of the source are stored. One
            // after another from the first, so that a source overlapping the
            // destination comes out as it does in the driver.
            const std::uint32_t page = static_cast<std::uint32_t>(cpu->mem_cache_->page_mask) + 1;
            std::uint32_t last_low = 0;
            std::uint32_t last_high = 0;
            std::uint32_t last_before = 0;

            for (std::uint32_t left = pixels; left;) {
                // As many pixels as lie in one page of the source and one of
                // the destination, with one look at the page cache for each.
                const std::uint32_t run = std::min(left, std::min((page - (from & (page - 1))) / 2, (page - (to & (page - 1))) / 2));

                if (run == 0) {
                    // A pixel whose two source bytes are in two pages.
                    last_low = *readable(cpu, from, 1);
                    last_high = *readable(cpu, from + 1, 1);

                    std::uint8_t *out = writable(cpu, to, 2);
                    last_before = out[0];
                    out[0] = static_cast<std::uint8_t>(last_low);
                    out[1] = static_cast<std::uint8_t>(last_high & 0xF);

                    from += 2;
                    to += 2;
                    left--;
                    continue;
                }

                const std::uint8_t *in = readable(cpu, from, run * 2);
                std::uint8_t *out = writable(cpu, to, run * 2);

                for (std::uint32_t n = 0; n < run; n++) {
                    last_low = in[2 * n];
                    last_high = in[2 * n + 1];
                    last_before = out[2 * n];
                    out[2 * n] = static_cast<std::uint8_t>(last_low);
                    out[2 * n + 1] = static_cast<std::uint8_t>(last_high & 0xF);
                }

                from += run * 2;
                to += run * 2;
                left -= run;
            }

            // What the last pixel's three calls leave: the pixel stored, its
            // colour with eight bits a channel as the driver passes it on
            // (each four-bit channel twice), that colour's top channel, the
            // green channel of the pixel that was there; and the loop's own
            // registers, with the flags of its last comparison: equal.
            const std::uint32_t colour = ((last_high & 0xFU) * 0x11U) | (((last_low >> 4) * 0x11U) << 8) | (((last_low & 0xFU) * 0x11U) << 16);

            cpu->Reg[0] = (last_low | (last_high << 8)) & 0x0FFF;
            cpu->Reg[1] = colour;
            cpu->Reg[2] = colour & 0xFF0000U;
            cpu->Reg[3] = 2;
            cpu->Reg[12] = (last_before >> 4) * 0x11U;
            cpu->Reg[14] = base + SCDV_LINE_CALL_RETURN;
            cpu->Reg[6] = from;
            cpu->Reg[7] = to;
            cpu->Reg[8] += pixels;
            cpu->Reg[4] = cpu->Reg[8];

            cpu->NFlag = 0;
            cpu->ZFlag = 1;
            cpu->CFlag = 1;
            cpu->VFlag = 0;

            cpu->Reg[15] = base + SCDV_LINE_END;
            return 1 + pixels * 69;
        }
    }

    // The addresses are those of the one N-Gage firmware (NGAGE.ROM); another
    // firmware has other code there and the hashes keep the stand-ins off it.
    // A routine without an address is found by its first word and its hashes.
    extern const routine ROUTINES[] = {
        { "euser: signed division", 0x503A2F6C, 0, false, euser_sdiv,
            { { 0, 0x2C, 0xA7E50AAB177912AAULL }, { 0x80, 0x1E8, 0x5A34CF400A0916B2ULL } }, {} },
        { "euser: signed remainder", 0x503A2FB4, 0, false, euser_smod,
            { { 0, 0x28, 0x6A055285C7F7B386ULL }, { 0x38, 0x1E8, 0x5A34CF400A0916B2ULL } }, {} },
        { "euser: unsigned division", 0x503A2FDC, 0, false, euser_udiv,
            { { 0, 0x10, 0xD6977E18BF6CCC49ULL }, { 0x10, 0x1E8, 0x5A34CF400A0916B2ULL } }, {} },
        { "euser: unsigned division with remainder", 0x503A2FEC, 0, false, euser_udivmod,
            { { 0, 0x1E8, 0x5A34CF400A0916B2ULL } }, {} },
        // Wherever it is: up to the branch for a division by zero, which
        // differs from copy to copy, and from behind it to the end.
        { "arm runtime: signed division with remainder", 0, 0xE190C001, false, rvct_idivmod,
            { { 0, 0xE8, 0x88384FAEAD0336ADULL }, { 0xEC, 0x78, 0x04EE77DD2F89F170ULL } }, {}, false, WRITTEN_OUT_ARM_DIVISION },
        // The unsigned entry, where the firmware has one behind a copy of the
        // signed routine: 0x174 bytes behind its first instruction in one
        // copy, 0x164 in another (the third copy has none). Its three
        // branches into the routine differ with that, so each has its hash;
        // the routine's own code is checked as above.
        { "arm runtime: unsigned division with remainder", 0, 0xE071C220, false, rvct_uidivmod,
            { { 0, 0x1C, 0x270302ACFDD97012ULL }, { -0x174, 0xE8, 0x88384FAEAD0336ADULL }, { -0x174 + 0xEC, 0x78, 0x04EE77DD2F89F170ULL } },
            {}, false, WRITTEN_OUT_ARM_UDIVISION },
        { "arm runtime: unsigned division with remainder, another copy", 0, 0xE071C220, false, rvct_uidivmod,
            { { 0, 0x1C, 0x03CE99613ED1D946ULL }, { -0x164, 0xE8, 0x88384FAEAD0336ADULL }, { -0x164 + 0xEC, 0x78, 0x04EE77DD2F89F170ULL } },
            {}, false, WRITTEN_OUT_ARM_UDIVISION },
        { "ngibackbuffer: a line of 16-bit pixels to 32 bits", 0, 0xE5903000, false, ngi_line_565_to_888,
            { { 0, 80, 0x0F5F320BA776E6C6ULL } }, {} },
        // Nineteen and twelve instructions: compiled code runs them itself.
        { "fbscli: TBitmapUtil::SetPixel", 0x5055D2B0, 0, true, fbscli_set_pixel,
            { { 0, 0x26, 0x7084CE292AEFAF17ULL } }, {}, true },
        { "fbscli: TBitmapUtil::IncXPos", 0x5055D3BC, 0, true, fbscli_inc_x_pos,
            { { 0, 0x24, 0x22959EDB8508B7FDULL } }, {}, true },
        // With the thunk it calls, the word that thunk jumps through, and the
        // signed remainder that word names.
        { "fntstr: glyph cache search", 0x50554360, 0, true, fntstr_find_glyph,
            { { 0, 0x94, 0xE28C0DD27AEFC594ULL }, { 0x5055532C - 0x50554360, 0xC, 0x9FA96901011343C8ULL },
                { 0x503CC3FC - 0x50554360, 4, 0x039749038B8FE4DEULL }, { 0x503A2FB4 - 0x50554360, 0x28, 0x6A055285C7F7B386ULL },
                { 0x503A2FEC - 0x50554360, 0x1E8, 0x5A34CF400A0916B2ULL } },
            {} },
        // The loop, the two functions it calls for a pixel, and of the one
        // those call (a switch over the drawing mode) its head, the case of
        // plain drawing and its end; the switch's table is relocated, so its
        // entry for plain drawing is checked as a link.
        { "scdv: a line of 12-bit pixels", 0, 0xE088800A, false, scdv_write_line_12,
            { { 0, 0x44, 0xF9D4FA30B1AB9B17ULL },
                { static_cast<std::int32_t>(SCDV_COPY_PIXEL_12 - SCDV_LINE_LOOP), 0x44, 0x0499F58D897A2299ULL },
                { static_cast<std::int32_t>(SCDV_WRITE_PIXEL_12 - SCDV_LINE_LOOP), 0x60, 0x64B267D328A6D46FULL },
                { 0x2040 - 0x2550, 0x20, 0x8DBF3CD7FECCC1ACULL }, { 0x20E0 - 0x2550, 8, 0x7FB418DA338E5FD8ULL },
                { 0x21B0 - 0x2550, 8, 0x8520E992E6E2E48DULL }, { 0x21C0 - 0x2550, 0xC, 0x085EBAA42895459CULL } },
            { { 0x20DC - 0x2550, 0x20E0 - 0x2550 } } },
    };

    extern const std::size_t ROUTINE_COUNT = sizeof(ROUTINES) / sizeof(ROUTINES[0]);
}
