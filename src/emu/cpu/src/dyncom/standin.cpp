// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Finding and calling the stand-ins (cpu/dyncom/standin.h). The stand-ins
// themselves and their table are in standin_routines.cpp.
#include "standin_detail.h"

#include <cpu/arm_interface.h>

#include <algorithm>
#include <unordered_map>
#include <vector>

namespace eka2l1::arm::standin {
    // standin_routines.cpp
    extern const routine ROUTINES[];
    extern const std::size_t ROUTINE_COUNT;

    namespace {
        std::atomic<bool> switched_on{ true };

#if defined(EKA2L1_DYNCOM_DIFFTEST)
        const routine *test_routine = nullptr; // standin.h, set_test_routine()
#endif

        // The routine with an index: one of the table or, in the
        // differential test, the test's own behind it.
        const routine &entry(const std::size_t index) {
#if defined(EKA2L1_DYNCOM_DIFFTEST)
            if (index == ROUTINE_COUNT && test_routine) {
                return *test_routine;
            }
#endif
            return ROUTINES[index];
        }

        struct index_tables {
            std::unordered_multimap<std::uint32_t, int> by_address;
            std::unordered_multimap<std::uint32_t, int> by_first_word;
            std::vector<counters> stats;

            index_tables()
                : stats(ROUTINE_COUNT + 1) {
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
        return entry(index);
    }

#if defined(EKA2L1_DYNCOM_DIFFTEST)
    void set_test_routine(const routine *made_up) {
        test_routine = made_up;
    }
#endif

    counters &counters_at(const std::size_t index) {
        return tables().stats[index];
    }

    bool enabled() {
        return switched_on.load(std::memory_order_relaxed);
    }

    const void *switch_byte() {
        static_assert(sizeof(switched_on) == 1, "compiled code reads the switch as a byte");
        return &switched_on;
    }

    bool hooked(const int index, const ARMul_State *cpu, const std::uint32_t pc) {
        const std::uint32_t at = pc & ~1U;
        for (const stretch &part : entry(static_cast<std::size_t>(index)).code) {
            if (part.length == 0) {
                break;
            }
            const std::uint32_t first = at + static_cast<std::uint32_t>(part.offset);
            const auto hook = std::lower_bound(cpu->hook_addrs.begin(), cpu->hook_addrs.end(), first);
            if (hook != cpu->hook_addrs.end() && *hook - first < part.length) {
                return true;
            }
        }
        return false;
    }

    void set_enabled(const bool on) {
        switched_on.store(on, std::memory_order_relaxed);
    }

    int find(ARMul_State *cpu, const std::uint32_t pc) {
        index_tables &index = tables();

#if defined(EKA2L1_DYNCOM_DIFFTEST)
        if (test_routine && test_routine->address == pc && matches(cpu, *test_routine, pc)) {
            index.stats[ROUTINE_COUNT].found.fetch_add(1, std::memory_order_relaxed);
            return static_cast<int>(ROUTINE_COUNT);
        }
#endif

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
        for (const stretch &part : entry(static_cast<std::size_t>(index)).code) {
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
        // While the stores are watched (arm::core::watch_stores) the
        // routine's own code runs: a stand-in's stores are not seen.
        if (!switched_on.load(std::memory_order_relaxed) || cpu->store_watch) {
            return 0;
        }

        counters &stats = tables().stats[static_cast<std::size_t>(index)];

        // A routine with a hook anywhere in the code its stand-in replaces
        // runs its own code, so that the hook is reached. Asked here, at
        // every call, and not where the block was translated: a hook may
        // come after that, into a part of the routine that is not the
        // block's, and one that went must let the stand-in back in. (The
        // hooks are few and kept in order.)
        if (!cpu->hook_addrs.empty()) {
            const std::uint32_t at = pc & ~1U;
            for (const stretch &part : entry(static_cast<std::size_t>(index)).code) {
                if (part.length == 0) {
                    break;
                }
                const std::uint32_t first = at + static_cast<std::uint32_t>(part.offset);
                const auto hook = std::lower_bound(cpu->hook_addrs.begin(), cpu->hook_addrs.end(), first);
                if (hook != cpu->hook_addrs.end() && *hook - first < part.length) {
                    stats.declined.store(stats.declined.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                    return 0;
                }
            }
        }

        const std::uint32_t instructions = entry(static_cast<std::size_t>(index)).run(cpu, pc);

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
