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

// The recompiler at run time: when a region is compiled, how its function is
// handed to the host and called, and when everything is thrown away.
//
// A compiled function lives in a slot of the WebAssembly function table of
// the thread that runs the guest, so C++ calls it through an ordinary
// function pointer. The JavaScript here runs on that thread: a module is
// compiled synchronously (which a worker may do) and instantiated with the
// emulator's own memory.
//
// Compiled code is valid exactly as long as the interpreter's translated
// blocks are: both are thrown away together, by the same events (an explicit
// cache clear, code loaded or unloaded, hooks changed, a full translation
// buffer). ARMul_State::trans_gen counts those events; this side compares it.

#include "compiler.h"

#if EKA2L1_DYNCOM_WASMJIT

#include <common/log.h>
#include <cpu/arm_interface.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <vector>

#include <emscripten.h>
#include <pthread.h>

// The function table is only there for JavaScript when something asks for it.
EM_JS_DEPS(eka2l1_wasmjit, "$wasmTable");

// 0: generated code cannot run here. 1: it can. 2: it can, on a shared memory.
EM_JS(int, eka2l1_wasmjit_js_probe, (), {
    try {
        if (typeof WebAssembly !== "object" || typeof wasmTable !== "object" || !wasmMemory) {
            return 0;
        }
        // A table that cannot grow has nowhere to put a new function.
        wasmTable.grow(1);
        // The smallest module there is: a host that forbids compiling at run
        // time (a Content-Security-Policy without 'wasm-unsafe-eval') throws.
        new WebAssembly.Module(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0]));
        var shared = typeof SharedArrayBuffer !== "undefined" && wasmMemory.buffer instanceof SharedArrayBuffer;
        return shared ? 2 : 1;
    } catch (e) {
        console.warn("recompiler: not available here: " + e);
        return 0;
    }
});

// The first of `count` new table slots, or -1.
EM_JS(int, eka2l1_wasmjit_js_grow, (int count), {
    try {
        return wasmTable.grow(count);
    } catch (e) {
        return -1;
    }
});

// Compiles the module and puts its functions "f0".. into the given slots.
EM_JS(int, eka2l1_wasmjit_js_load, (const unsigned char *bytes, int size, const unsigned int *slots, int count, int helper), {
    try {
        bytes >>>= 0;
        slots >>>= 0;
        // A copy: the compiler does not take a view of a shared memory.
        var copy = new Uint8Array(size);
        copy.set(new Uint8Array(wasmMemory.buffer, bytes, size));
        var module = new WebAssembly.Module(copy);
        var instance = new WebAssembly.Instance(module, { "e": { "m": wasmMemory, "h0": wasmTable.get(helper) } });
        var list = new Uint32Array(wasmMemory.buffer, slots, count);
        for (var i = 0; i < count; i++) {
            wasmTable.set(list[i], instance.exports["f" + i]);
        }
        return 1;
    } catch (e) {
        console.warn("recompiler: module refused: " + e);
        return 0;
    }
});

EM_JS(void, eka2l1_wasmjit_js_release, (const unsigned int *slots, int count), {
    slots >>>= 0;
    var list = new Uint32Array(wasmMemory.buffer, slots, count);
    for (var i = 0; i < count; i++) {
        try {
            wasmTable.set(list[i], null);
        } catch (e) {
        }
    }
});

namespace eka2l1::arm::wasmjit {
    std::uint32_t g_threshold = settings().threshold;

    namespace {
        using jit_fn = std::uint32_t (*)(std::uint32_t, std::uint32_t);

        constexpr std::uint32_t MAP_BITS = 13;
        constexpr std::uint32_t MAP_SIZE = 1U << MAP_BITS;
        constexpr std::uint32_t MAP_EMPTY = 0xFFFFFFFFU; // no key: bit 1 is never set with bit 0
        constexpr int SLOT_CHUNK = 256;

        struct map_entry {
            std::uint32_t key; // address | Thumb bit
            std::uint32_t asid;
            std::uint32_t fn;
            std::uint32_t blk;
        };

        settings g_settings;
        std::atomic<bool> g_wanted{ false };
        std::atomic<int> g_available{ -1 };
        std::uint32_t g_exit_counts[EXIT_SLOTS];

        // The counters as other threads may read them.
        std::atomic<std::uint64_t> g_published[12];

        std::uint32_t map_slot(const std::uint32_t key, const std::uint32_t asid) {
            return ((key >> 1) ^ (key >> (MAP_BITS + 1)) ^ (asid * 0x9E3779B1U)) & (MAP_SIZE - 1);
        }

        // What generated code calls when its own TLB check misses: the host
        // address of a guest address, or null. It does what the interpreter's
        // slow path does up to the point where that would raise a fault: the
        // memory system looks the page up and puts it in the TLB.
        std::uint32_t host_pointer(const std::uint32_t cpu_address, const std::uint32_t address) {
            ARMul_State *cpu = reinterpret_cast<ARMul_State *>(static_cast<std::uintptr_t>(cpu_address));
            r12l1::tlb *tlb = cpu->mem_cache_;

            std::uint8_t *host = tlb->lookup(address);
            if (!host) {
                std::uint8_t unused = 0;
                if (!cpu->parent()->read_8bit(address, &unused)) {
                    return 0;
                }
                host = tlb->lookup(address);
            }
            return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(host));
        }
    }

    struct state {
        std::uint32_t gen = 0;
        layout where{};
        bool shared = false;
        pthread_t owner{};

        std::vector<map_entry> map;
        std::vector<std::uint32_t> free_slots;
        std::vector<std::uint32_t> used_slots;

        std::int64_t budget = 0;
        std::uint32_t slices = 0;
        std::uint64_t published_regions = ~0ULL;
        counters n;

        void clear_map() {
            map.assign(MAP_SIZE, { MAP_EMPTY, MAP_EMPTY, 0, 0 });
        }

        void put(const std::uint32_t key, const std::uint32_t asid, const std::uint32_t fn, const std::uint32_t blk) {
            map[map_slot(key, asid)] = { key, asid, fn, blk };
        }

        const map_entry *find(const std::uint32_t key, const std::uint32_t asid) const {
            const map_entry &e = map[map_slot(key, asid)];
            return (e.key == key && e.asid == asid) ? &e : nullptr;
        }

        std::uint32_t take_slot() {
            if (free_slots.empty()) {
                const int first = eka2l1_wasmjit_js_grow(SLOT_CHUNK);
                if (first <= 0) {
                    return 0;
                }
                for (int i = SLOT_CHUNK - 1; i >= 0; i--) {
                    free_slots.push_back(static_cast<std::uint32_t>(first + i));
                }
            }
            const std::uint32_t slot = free_slots.back();
            free_slots.pop_back();
            return slot;
        }

        // Everything compiled so far belongs to translations that are gone.
        void sync(ARMul_State *cpu) {
            if (gen == cpu->trans_gen) {
                return;
            }
            gen = cpu->trans_gen;
            if (!used_slots.empty()) {
                eka2l1_wasmjit_js_release(used_slots.data(), static_cast<int>(used_slots.size()));
                free_slots.insert(free_slots.end(), used_slots.rbegin(), used_slots.rend());
                used_slots.clear();
            }
            clear_map();
            n.flushes++;
            n.live = 0;
        }

        void publish() {
            const std::uint64_t values[12] = { n.regions, n.region_insts, n.module_bytes, n.compile_us, n.compile_us_max,
                n.refused, n.failed, n.deferred, n.flushes, n.live, n.calls, n.insts };
            for (int i = 0; i < 12; i++) {
                g_published[i].store(values[i], std::memory_order_relaxed);
            }
            published_regions = n.regions;
        }
    };

    settings &tune() {
        return g_settings;
    }

    void set_enabled(const bool on) {
        g_wanted.store(on, std::memory_order_relaxed);
    }

    bool enabled() {
        return g_wanted.load(std::memory_order_relaxed) && g_available.load(std::memory_order_relaxed) != 0;
    }

    bool available() {
        return g_available.load(std::memory_order_relaxed) != 0;
    }

    counters totals() {
        counters c;
        std::uint64_t v[12];
        for (int i = 0; i < 12; i++) {
            v[i] = g_published[i].load(std::memory_order_relaxed);
        }
        c.regions = v[0];
        c.region_insts = v[1];
        c.module_bytes = v[2];
        c.compile_us = v[3];
        c.compile_us_max = v[4];
        c.refused = v[5];
        c.failed = v[6];
        c.deferred = v[7];
        c.flushes = v[8];
        c.live = v[9];
        c.calls = v[10];
        c.insts = v[11];
        return c;
    }

    const std::uint32_t *exit_counts() {
        return g_exit_counts;
    }

    static state *create(ARMul_State *cpu) {
        const int probe = decoder_matches() ? eka2l1_wasmjit_js_probe() : 0;
        g_available.store(probe ? 1 : 0, std::memory_order_relaxed);
        if (!probe) {
            LOG_WARN(CPU_DYNCOM, "The recompiler cannot run here; guest code stays interpreted");
            return nullptr;
        }

        static_assert(sizeof(r12l1::tlb_entry) == 16, "generated code indexes the TLB by 16 bytes");
        static_assert(sizeof(std::uintptr_t) == 4, "generated code is for a 32-bit memory");

        const auto address = [](const void *p) {
            return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(p));
        };

        state *j = new state;
        j->gen = cpu->trans_gen;
        j->shared = probe == 2;
        j->owner = pthread_self();
        j->clear_map();

        r12l1::tlb *tlb = cpu->mem_cache_;
        j->where.cpu = address(cpu);
        j->where.reg = address(&cpu->Reg[0]);
        j->where.nflag = address(&cpu->NFlag);
        j->where.zflag = address(&cpu->ZFlag);
        j->where.cflag = address(&cpu->CFlag);
        j->where.vflag = address(&cpu->VFlag);
        j->where.tflag = address(&cpu->TFlag);
        j->where.num_to_execute = address(&cpu->NumInstrsToExecute);
        j->where.tlb = address(&tlb->entries[0]);
        j->where.page_bits = static_cast<std::uint32_t>(tlb->page_bits);
        j->where.exit_counts = address(&g_exit_counts[0]);

        // The entry's fields as generated code reads them.
        const r12l1::tlb_entry *first = &tlb->entries[0];
        if (address(&first->read_addr) != j->where.tlb || address(&first->write_addr) != j->where.tlb + 4
            || address(&first->host_base) != j->where.tlb + 12 || j->where.page_bits < 8 || j->where.page_bits > 20) {
            delete j;
            g_available.store(0, std::memory_order_relaxed);
            return nullptr;
        }
        return j;
    }

    void slice_begin(ARMul_State *cpu) {
        if (!g_wanted.load(std::memory_order_relaxed)) {
            cpu->jit = nullptr;
            return;
        }

        if (!cpu->jit_state) {
            if (g_available.load(std::memory_order_relaxed) == 0 || !cpu->mem_cache_) {
                cpu->jit = nullptr;
                return;
            }
            cpu->jit_state = create(cpu);
            if (!cpu->jit_state) {
                return;
            }
        }

        state *j = cpu->jit_state;
        // The function table is the thread's own: compiled code can only be
        // called from the thread that made it.
        if (!pthread_equal(j->owner, pthread_self())) {
            cpu->jit = nullptr;
            return;
        }

        g_threshold = g_settings.threshold ? g_settings.threshold : 1;
        j->budget = g_settings.slice_bytes;
        cpu->jit = j;
    }

    void slice_end(ARMul_State *cpu) {
        state *j = cpu->jit_state;
        if (!j || !cpu->jit) {
            return;
        }
        // The counters are for people; they need not be fresh to the slice.
        if (j->n.regions != j->published_regions || (++j->slices & 31) == 0) {
            j->publish();
        }
    }

    void destroy(ARMul_State *cpu) {
        state *j = cpu->jit_state;
        cpu->jit = nullptr;
        cpu->jit_state = nullptr;
        if (!j) {
            return;
        }
        if (pthread_equal(j->owner, pthread_self()) && !j->used_slots.empty()) {
            eka2l1_wasmjit_js_release(j->used_slots.data(), static_cast<int>(j->used_slots.size()));
        }
        delete j;
    }

    bool hot(ARMul_State *cpu, block_header *h, std::uint32_t &num_instrs) {
        state *j = cpu->jit;
        j->sync(cpu);

        const std::uint32_t thumb = cpu->TFlag ? 1 : 0;
        const std::uint32_t pc = cpu->Reg[15];
        const std::uint32_t asid = cpu->instruction_cache_asid;

        // Already a block of an earlier region?
        if (const map_entry *e = j->find(pc | thumb, asid)) {
            h->fn = HEADER_COMPILED | e->fn;
            h->blk = e->blk;
            return run(cpu, h, num_instrs);
        }

        if (j->budget <= 0) {
            // Enough compiled for this time slice. The block asks again the
            // next time it is entered.
            h->fn = g_threshold - 1;
            j->n.deferred++;
            return false;
        }

        const auto started = std::chrono::steady_clock::now();

        region r;
        if (!compile_region(cpu, pc, thumb != 0, j->where, g_settings, r)) {
            h->fn = HEADER_NEVER;
            j->n.refused++;
            return false;
        }

        const std::vector<std::uint8_t> module = build_module({ r.function }, 1, j->shared);
        const std::uint32_t slot = j->take_slot();
        const int helper = static_cast<int>(reinterpret_cast<std::uintptr_t>(&host_pointer));

        if (!slot || !eka2l1_wasmjit_js_load(module.data(), static_cast<int>(module.size()), &slot, 1, helper)) {
            if (slot) {
                j->free_slots.push_back(slot);
            }
            h->fn = HEADER_NEVER;
            j->n.failed++;
            return false;
        }

        j->used_slots.push_back(slot);
        for (const region::entry &e : r.entries) {
            j->put(e.pc | thumb, asid, slot, e.blk);
        }
        h->fn = HEADER_COMPILED | slot;
        h->blk = r.entry_blk;

        const std::uint64_t us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started).count());
        j->budget -= static_cast<std::int64_t>(module.size());
        j->n.regions++;
        j->n.live++;
        j->n.region_insts += r.insts;
        j->n.module_bytes += module.size();
        j->n.compile_us += us;
        if (us > j->n.compile_us_max) {
            j->n.compile_us_max = us;
        }

        return run(cpu, h, num_instrs);
    }

    bool run(ARMul_State *cpu, block_header *h, std::uint32_t &num_instrs) {
        // Compiled code is user mode, little endian code. Anything else is
        // the interpreter's. The mode is the interpreter's own field: a
        // thread's status register comes from the kernel with the mode bits
        // clear, and the interpreter never reads them.
        if (cpu->Mode != USER32MODE || (cpu->Cpsr & EBIT) || !cpu->NirqSig) {
            return false;
        }

        state *j = cpu->jit;
        const std::uint32_t asid = cpu->instruction_cache_asid;
        const std::uint32_t before = num_instrs;
        std::uint32_t n = before;
        std::uint32_t fn = h->fn & ~HEADER_COMPILED;
        std::uint32_t blk = h->blk;

        for (;;) {
            const std::uint32_t after = reinterpret_cast<jit_fn>(static_cast<std::uintptr_t>(fn))(n, blk);
            if (after == n) {
                // Nothing ran: the slice is nearly over, or the instruction
                // at Reg[15] is the interpreter's.
                break;
            }
            n = after;

            // On to the function that has the block at the new Reg[15], when
            // there is one, without a detour through the interpreter.
            const std::uint32_t thumb = cpu->TFlag;
            const std::uint32_t key = (cpu->Reg[15] & (thumb ? ~1U : ~3U)) | thumb;
            const map_entry &e = j->map[map_slot(key, asid)];
            if (e.key != key || e.asid != asid) {
                break;
            }
            fn = e.fn;
            blk = e.blk;
        }

        j->n.calls++;
        j->n.insts += n - before;
        num_instrs = n;
        return n != before;
    }
}

#endif
