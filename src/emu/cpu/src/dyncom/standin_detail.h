// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cpu/12l1r/tlb.h>
#include <cpu/arm_interface.h>
#include <cpu/dyncom/armstate.h>
#include <cpu/dyncom/standin.h>

#include <cstdint>
#include <cstring>

// What the stand-ins are written with: guest memory through the interpreter's
// page cache, and the flags as ARM instructions set them.
namespace eka2l1::arm::standin::detail {
    /// The page cache's entry for the page of an address, or null when the
    /// page is not in it.
    inline const r12l1::tlb_entry *cached_page(ARMul_State *cpu, const std::uint32_t addr) {
        r12l1::tlb *cache = cpu->mem_cache_;
        const std::uint32_t page = addr & ~static_cast<std::uint32_t>(cache->page_mask);
        const r12l1::tlb_entry &entry = cache->entries[(addr >> cache->page_bits) & r12l1::TLB_ENTRY_MASK];

        // An entry is of this page when it names it for any kind of access.
        if (entry.host_base && ((entry.read_addr == page) || (entry.write_addr == page) || (entry.execute_addr == page))) {
            return &entry;
        }

        return nullptr;
    }

    /// The entry for the page of an address, asked for as the interpreter
    /// asks when its cache misses: through the core's reader of a byte, which
    /// is the emulator's memory manager. That puts a page the guest has in
    /// the cache with the permissions the guest has for it, and says no for
    /// one it has not; unlike the interpreter's own read it raises nothing
    /// then, so the fault is left for the guest's code to take.
    inline const r12l1::tlb_entry *page_of(ARMul_State *cpu, const std::uint32_t addr) {
        if (const r12l1::tlb_entry *entry = cached_page(cpu, addr)) {
            return entry;
        }

        core *parent = cpu->parent();
        std::uint8_t byte = 0;

        if (!parent || !parent->read_8bit || !parent->read_8bit(addr, &byte)) {
            return nullptr;
        }

        return cached_page(cpu, addr);
    }

    /// Host memory of `length` guest bytes at `addr`, when they are in one page
    /// that the guest may read. Null otherwise: the stand-in then declines.
    inline std::uint8_t *readable(ARMul_State *cpu, const std::uint32_t addr, const std::uint32_t length) {
        const std::uint32_t mask = static_cast<std::uint32_t>(cpu->mem_cache_->page_mask);
        const std::uint32_t in_page = addr & mask;

        if (in_page + length > mask + 1) {
            return nullptr;
        }

        const r12l1::tlb_entry *entry = page_of(cpu, addr);
        if (!entry || (entry->read_addr != (addr & ~mask))) {
            return nullptr;
        }

        return entry->host_base + in_page;
    }

    /// The same for bytes the guest may read and write.
    inline std::uint8_t *writable(ARMul_State *cpu, const std::uint32_t addr, const std::uint32_t length) {
        const std::uint32_t mask = static_cast<std::uint32_t>(cpu->mem_cache_->page_mask);
        const std::uint32_t in_page = addr & mask;

        if (in_page + length > mask + 1) {
            return nullptr;
        }

        const r12l1::tlb_entry *entry = page_of(cpu, addr);
        if (!entry || (entry->read_addr != (addr & ~mask)) || (entry->write_addr != (addr & ~mask))) {
            return nullptr;
        }

        return entry->host_base + in_page;
    }

    /// Whether every page of a range, which may span pages, can be had with
    /// readable() or writable(). An empty range can.
    inline bool range_ok(ARMul_State *cpu, const std::uint32_t addr, const std::uint32_t length, const bool write) {
        if (length == 0) {
            return true;
        }

        const std::uint32_t last = addr + length - 1;
        if (last < addr) {
            return false;
        }

        const std::uint32_t page = static_cast<std::uint32_t>(cpu->mem_cache_->page_mask) + 1;
        for (std::uint32_t at = addr & ~(page - 1);; at += page) {
            if (!(write ? writable(cpu, at, 1) : readable(cpu, at, 1))) {
                return false;
            }
            if (at >= (last & ~(page - 1))) {
                return true;
            }
        }
    }

    inline bool overlap(const std::uint32_t a, const std::uint32_t a_length, const std::uint32_t b, const std::uint32_t b_length) {
        return (static_cast<std::uint64_t>(a) < static_cast<std::uint64_t>(b) + b_length)
            && (static_cast<std::uint64_t>(b) < static_cast<std::uint64_t>(a) + a_length);
    }

    template <typename T>
    inline T get(const std::uint8_t *host) {
        T value;
        std::memcpy(&value, host, sizeof(T));
        return value;
    }

    template <typename T>
    inline void put(std::uint8_t *host, const T value) {
        std::memcpy(host, &value, sizeof(T));
    }

    // The flags, as the instruction named sets them.

    inline void set_nz(ARMul_State *cpu, const std::uint32_t value) {
        cpu->NFlag = value >> 31;
        cpu->ZFlag = (value == 0) ? 1 : 0;
    }

    inline std::uint32_t adds(ARMul_State *cpu, const std::uint32_t a, const std::uint32_t b) {
        const std::uint32_t result = a + b;
        set_nz(cpu, result);
        cpu->CFlag = (result < a) ? 1 : 0;
        cpu->VFlag = ((a ^ result) & (b ^ result)) >> 31;
        return result;
    }

    /// Also `cmp`.
    inline std::uint32_t subs(ARMul_State *cpu, const std::uint32_t a, const std::uint32_t b) {
        const std::uint32_t result = a - b;
        set_nz(cpu, result);
        cpu->CFlag = (a >= b) ? 1 : 0;
        cpu->VFlag = ((a ^ b) & (a ^ result)) >> 31;
        return result;
    }

    /// `lsls rd, rs`: a shift left by the low byte of a register.
    inline std::uint32_t lsls_by_register(ARMul_State *cpu, const std::uint32_t value, const std::uint32_t by) {
        const std::uint32_t amount = by & 0xFF;
        std::uint32_t result = value;

        if (amount == 0) {
            // The carry stays.
        } else if (amount < 32) {
            cpu->CFlag = (value >> (32 - amount)) & 1;
            result = value << amount;
        } else {
            cpu->CFlag = (amount == 32) ? (value & 1) : 0;
            result = 0;
        }

        set_nz(cpu, result);
        return result;
    }

    inline bool flags_le(const ARMul_State *cpu) {
        return cpu->ZFlag || (cpu->NFlag != cpu->VFlag);
    }

    /// `bx`: go on at an address whose lowest bit says ARM or Thumb.
    inline void branch_exchange(ARMul_State *cpu, const std::uint32_t target) {
        cpu->TFlag = target & 1;
        cpu->Reg[15] = target & ~1U;
    }
}
