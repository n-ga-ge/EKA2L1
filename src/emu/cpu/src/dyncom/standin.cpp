// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Finding and calling the stand-ins (cpu/dyncom/standin.h). The stand-ins
// themselves and their table are in standin_routines.cpp.
#include "standin_detail.h"

#include <common/platform.h>
#include <cpu/arm_interface.h>

#if EKA2L1_PLATFORM(WEB)
#include <common/webdiag/speed.h>
#endif

#include <unordered_map>
#include <vector>

namespace eka2l1::arm::standin {
    // standin_routines.cpp
    extern const routine ROUTINES[];
    extern const std::size_t ROUTINE_COUNT;

    namespace {
        std::atomic<bool> switched_on{ true };

        struct index_tables {
            std::unordered_multimap<std::uint32_t, int> by_address;
            std::unordered_multimap<std::uint32_t, int> by_first_word;
            std::vector<counters> stats;

            index_tables()
                : stats(ROUTINE_COUNT) {
                for (std::size_t i = 0; i < ROUTINE_COUNT; i++) {
                    if (ROUTINES[i].address) {
                        by_address.emplace(ROUTINES[i].address, static_cast<int>(i));
                    } else {
                        by_first_word.emplace(ROUTINES[i].first_word, static_cast<int>(i));
                    }
                }
            }
        };

        index_tables &tables() {
            static index_tables instance;
            return instance;
        }

        /// Guest bytes for the lookup, without raising anything: through the
        /// page cache, else through the core's reader of code.
        bool read_guest(ARMul_State *cpu, std::uint32_t addr, std::uint8_t *out, std::uint32_t length) {
            core *parent = cpu->parent();

            while (length) {
                const std::uint32_t page_left = static_cast<std::uint32_t>(cpu->mem_cache_->page_mask) + 1
                    - (addr & static_cast<std::uint32_t>(cpu->mem_cache_->page_mask));
                const std::uint32_t chunk = (length < page_left) ? length : page_left;

                if (const std::uint8_t *host = detail::readable(cpu, addr, chunk)) {
                    std::memcpy(out, host, chunk);
                } else {
                    // Four bytes at a time is all the core's reader of code
                    // offers; a word that would leave the page is given up on.
                    for (std::uint32_t done = 0; done < chunk; done += 4) {
                        std::uint32_t word = 0;
                        if ((chunk - done < 4) || !parent || !parent->read_code || !parent->read_code(addr + done, &word)) {
                            return false;
                        }
                        std::memcpy(out + done, &word, 4);
                    }
                }

                addr += chunk;
                out += chunk;
                length -= chunk;
            }

            return true;
        }

        bool matches(ARMul_State *cpu, const routine &candidate, const std::uint32_t pc) {
            if (candidate.thumb != (cpu->TFlag != 0)) {
                return false;
            }

            std::uint8_t bytes[1024];

            for (const stretch &part : candidate.code) {
                if (part.length == 0) {
                    break;
                }

                if ((part.length > sizeof(bytes)) || !read_guest(cpu, pc + static_cast<std::uint32_t>(part.offset), bytes, part.length)
                    || (hash_bytes(bytes, part.length) != part.hash)) {
                    return false;
                }
            }

            for (const link &pointer : candidate.links) {
                if (pointer.offset == 0) {
                    break;
                }

                std::uint32_t word = 0;
                if (!read_guest(cpu, pc + static_cast<std::uint32_t>(pointer.offset), reinterpret_cast<std::uint8_t *>(&word), 4)
                    || (word != pc + static_cast<std::uint32_t>(pointer.target))) {
                    return false;
                }
            }

            return true;
        }
    }

    std::uint64_t hash_bytes(const std::uint8_t *bytes, const std::size_t length) {
        std::uint64_t value = 0xCBF29CE484222325ULL;
        for (std::size_t i = 0; i < length; i++) {
            value = (value ^ bytes[i]) * 0x100000001B3ULL;
        }
        return value;
    }

    std::size_t count() {
        return ROUTINE_COUNT;
    }

    const routine &routine_at(const std::size_t index) {
        return ROUTINES[index];
    }

    counters &counters_at(const std::size_t index) {
        return tables().stats[index];
    }

    bool enabled() {
        return switched_on.load(std::memory_order_relaxed);
    }

    void set_enabled(const bool on) {
        switched_on.store(on, std::memory_order_relaxed);
    }

    int find(ARMul_State *cpu, const std::uint32_t pc) {
        index_tables &index = tables();

        const auto at_address = index.by_address.equal_range(pc);
        for (auto it = at_address.first; it != at_address.second; ++it) {
            if (matches(cpu, ROUTINES[it->second], pc)) {
                index.stats[it->second].found.fetch_add(1, std::memory_order_relaxed);
                return it->second;
            }
        }

        if (index.by_first_word.empty()) {
            return -1;
        }

        std::uint32_t first = 0;
        if (!read_guest(cpu, pc, reinterpret_cast<std::uint8_t *>(&first), 4)) {
            return -1;
        }

        const auto with_word = index.by_first_word.equal_range(first);
        for (auto it = with_word.first; it != with_word.second; ++it) {
            if (matches(cpu, ROUTINES[it->second], pc)) {
                index.stats[it->second].found.fetch_add(1, std::memory_order_relaxed);
                return it->second;
            }
        }

        return -1;
    }

    bool covers(const int index, const std::uint32_t pc, const std::uint32_t addr) {
        for (const stretch &part : ROUTINES[index].code) {
            if (part.length == 0) {
                break;
            }

            if (addr - (pc + static_cast<std::uint32_t>(part.offset)) < part.length) {
                return true;
            }
        }

        return false;
    }

    std::uint32_t run(const int index, ARMul_State *cpu, const std::uint32_t pc) {
        if (!switched_on.load(std::memory_order_relaxed)) {
            return 0;
        }

        counters &stats = tables().stats[static_cast<std::size_t>(index)];
#if EKA2L1_PLATFORM(WEB)
        // The emulator's own work, timed by sample (common/webdiag/speed.h).
        const std::uint32_t instructions = [&]() {
            const eka2l1::webdiag::speed_system_call_scope timed(static_cast<std::uint32_t>(index), eka2l1::webdiag::speed_standins, false);
            return ROUTINES[index].run(cpu, pc);
        }();
#else
        const std::uint32_t instructions = ROUTINES[index].run(cpu, pc);
#endif

        // One thread runs the guest, so a plain load and store does for a count.
        if (instructions) {
            stats.calls.store(stats.calls.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            stats.instructions.store(stats.instructions.load(std::memory_order_relaxed) + instructions, std::memory_order_relaxed);
        } else {
            stats.declined.store(stats.declined.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        }

        return instructions;
    }
}
