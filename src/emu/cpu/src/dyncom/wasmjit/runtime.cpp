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
#include <cpu/dyncom/standin.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_map>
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

// Whether the host takes a module: asked of the smallest one that has a tail
// call, to learn whether functions can go on in one another by themselves.
EM_JS(int, eka2l1_wasmjit_js_valid, (const unsigned char *bytes, int size), {
    try {
        var copy = new Uint8Array(size);
        copy.set(new Uint8Array(wasmMemory.buffer, bytes >>> 0, size));
        return WebAssembly.validate(copy) ? 1 : 0;
    } catch (e) {
        return 0;
    }
});

// Compiles the module and puts its functions "f0".. into the given slots.
EM_JS(int, eka2l1_wasmjit_js_load, (const unsigned char *bytes, int size, const unsigned int *slots, int count, int helper, int standin, int helper_write, int system_call, int exclusive_read, int exclusive_write), {
    try {
        bytes >>>= 0;
        slots >>>= 0;
        // A copy: the compiler does not take a view of a shared memory.
        var copy = new Uint8Array(size);
        copy.set(new Uint8Array(wasmMemory.buffer, bytes, size));
        var module = new WebAssembly.Module(copy);
        var instance = new WebAssembly.Instance(module, { "e": { "m": wasmMemory, "t": wasmTable, "h0": wasmTable.get(helper), "h1": wasmTable.get(standin), "h2": wasmTable.get(helper_write), "h3": wasmTable.get(system_call), "h4": wasmTable.get(exclusive_read), "h5": wasmTable.get(exclusive_write) } });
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
    std::uint32_t g_warm = settings().threshold / 2;

    namespace {
        // A region's function: the instructions executed so far in the
        // slice and the block to start at; then the room the slice has left
        // and the flags (N in bit 31, C in bit 0, V in bit 1; and a word
        // that is zero when Z is set), which only functions compiled with
        // settings::direct_steps read.
        using jit_fn = std::uint32_t (*)(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t);

        constexpr std::uint64_t WINDOW_US = 16000;
        constexpr std::uint64_t FLUSH_NEAR_US = 2000000;
        constexpr std::uint64_t HOLD_FIRST_US = 250000;
        constexpr std::uint64_t HOLD_MOST_US = 8000000;
        constexpr std::size_t WARM_MOST = 64;

        // The host's clock, read directly. The standard library's clocks read
        // it too, but through WASI's clock_time_get, which costs one to three
        // microseconds a reading in a browser against a quarter of one
        // (common/webdiag/speed.h has the measurement).
        std::uint64_t clock_us() {
            return static_cast<std::uint64_t>(emscripten_get_now() * 1000.0);
        }
        constexpr std::uint32_t MAP_BITS = 14;
        constexpr std::uint32_t MAP_SIZE = 1U << MAP_BITS;
        constexpr std::uint32_t MAP_ASID_MIX = 0x9E3779B1U;
        constexpr std::uint32_t PAGE_ASK = 1; // a word of the page table that says "ask the helper"
        constexpr std::size_t PAGES_SET_MOST = 1U << 16;
        constexpr std::uint32_t MAP_EMPTY = 0xFFFFFFFFU; // no key: bit 1 is never set with bit 0
        // The address space that code every process maps alike is kept
        // under (state::space_of); no process has this number.
        constexpr std::uint32_t SPACE_COMMON = 0xFFFFFFF0U;
        constexpr int SLOT_CHUNK = 256;
        constexpr std::uint32_t RETRY_AFTER = 8;
        // A changed range of at most this many bytes marks its pages as
        // rewritten (settings::rewritten_threshold): what a program does to
        // its own code, not a program that is unloaded.
        constexpr std::uint64_t REWRITTEN_MOST = 64 * 1024;

        struct map_entry {
            std::uint32_t key; // address | Thumb bit
            std::uint32_t asid;
            std::uint32_t fn;
            std::uint32_t blk;
        };

        settings g_settings;
        // On unless switched off: the differential test and the reference
        // games in Chrome and Firefox are the evidence (the arcade
        // repository's docs/emulator-port.md has the numbers).
        std::atomic<bool> g_wanted{ true };
        std::atomic<int> g_available{ -1 };
        std::atomic<bool> g_direct_steps_in_use{ settings().direct_steps };
        std::uint32_t g_exit_counts[EXIT_SLOTS];

        // The counters as other threads may read them.
        constexpr int PUBLISHED = 21;
        std::atomic<std::uint64_t> g_published[PUBLISHED];

        // settings::keep_modules: what was handed to the host, for a person
        // to read. Other threads ask for it (the control API's).
        constexpr std::size_t KEPT_BYTES_MOST = 64U << 20;
        struct kept {
            std::uint32_t id;
            std::vector<std::uint8_t> bytes;
            std::vector<kept_region> regions;
        };
        std::mutex g_kept_lock;
        std::deque<kept> g_kept;
        std::size_t g_kept_bytes = 0;
        std::uint32_t g_kept_next = 0;

        // settings::count_blocks: a counter for every block compiled while
        // it was on, which that block's code adds to, and whose block it
        // is. The counters never move once they are there (compiled code
        // has their addresses) and are not handed out twice: a function
        // may outlive a flush.
        constexpr std::size_t BLOCK_RUNS_MOST = 1U << 19;
        std::mutex g_block_runs_lock;
        std::vector<std::uint32_t> g_block_runs;
        std::vector<block_run> g_block_runs_of;

        void keep_module(const std::vector<std::uint8_t> &bytes, std::vector<kept_region> regions) {
            const std::lock_guard<std::mutex> guard(g_kept_lock);
            const std::uint32_t id = g_kept_next++;
            for (kept_region &r : regions) {
                r.module = id;
            }
            g_kept_bytes += bytes.size();
            g_kept.push_back({ id, bytes, std::move(regions) });
            while (g_kept_bytes > KEPT_BYTES_MOST && g_kept.size() > 1) {
                g_kept_bytes -= g_kept.front().bytes.size();
                g_kept.pop_front();
            }
        }

        void forget_kept() {
            const std::lock_guard<std::mutex> guard(g_kept_lock);
            g_kept.clear();
            g_kept_bytes = 0;
        }

        std::uint32_t map_slot(const std::uint32_t key, const std::uint32_t asid) {
            return ((key >> 1) ^ (key >> (MAP_BITS + 1)) ^ (asid * MAP_ASID_MIX)) & (MAP_SIZE - 1);
        }

        void learn_page(ARMul_State *cpu, std::uint32_t address);

        // What generated code calls when its own page lookup does not answer:
        // the host address of a guest address that is read, or null. It does
        // what the interpreter does: a page the TLB has, under any of its
        // three tags, is used; otherwise the memory system is asked, as the
        // interpreter's slow path asks it up to the point where that would
        // raise a fault, and puts the page in the TLB.
        // The state's address, with the access's size in its low two bits
        // (1, 2, 4 or 8 bytes): compiler.cpp, push_host_ptr.
        ARMul_State *state_of(const std::uint32_t tagged) {
            return reinterpret_cast<ARMul_State *>(static_cast<std::uintptr_t>(tagged & ~3U));
        }

        // Whether an access that the TLB does not serve runs into the next
        // page: the interpreter's slow path then asks the memory system for
        // the whole access, which may refuse it for the second page; that
        // is left to the interpreter, which repeats the instruction.
        bool runs_over(const ARMul_State *cpu, const std::uint32_t tagged, const std::uint32_t address) {
            const std::uint32_t size = 1U << (tagged & 3);
            const std::uint32_t mask = static_cast<std::uint32_t>(cpu->mem_cache_->page_mask);
            return (address & mask) + size > mask + 1;
        }

        std::uint32_t host_pointer(const std::uint32_t cpu_address, const std::uint32_t address) {
            ARMul_State *cpu = state_of(cpu_address);
            r12l1::tlb *tlb = cpu->mem_cache_;

            std::uint8_t *host = tlb->lookup(address);
            if (!host) {
                if (runs_over(cpu, cpu_address, address)) {
                    return 0;
                }
                core *parent = cpu->parent();
                std::uint8_t unused = 0;
                if (!parent || !parent->read_8bit || !parent->read_8bit(address, &unused)) {
                    return 0;
                }
                host = tlb->lookup(address);
            }
            if (host) {
                learn_page(cpu, address);
            }
            return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(host));
        }

        // The same for a guest address that is written. The interpreter
        // writes through any page the TLB has; one it has not goes to the
        // memory system, which refuses a page that may not be written. So a
        // miss is tried as the slow path would: the byte there is read and
        // written back. When the write is refused, the entry the read put in
        // is taken out again, so that the interpreter, which then runs the
        // instruction, finds the TLB as it was before and raises the fault.
        // (The byte is written back with the value just read; only the
        // guest's thread writes guest memory while it runs, the kernel's
        // calls included, so nothing can come in between.)
        std::uint32_t host_pointer_write(const std::uint32_t cpu_address, const std::uint32_t address) {
            ARMul_State *cpu = state_of(cpu_address);
            r12l1::tlb *tlb = cpu->mem_cache_;

            std::uint8_t *host = tlb->lookup(address);
            if (!host) {
                if (runs_over(cpu, cpu_address, address)) {
                    return 0;
                }
                core *parent = cpu->parent();
                std::uint8_t byte = 0;
                // What the interpreter's refused write leaves: the TLB as it
                // was, the entry the read below may push out included.
                r12l1::tlb_entry &slot = tlb->entries[(address >> tlb->page_bits) & (r12l1::TLB_ENTRY_COUNT - 1)];
                const r12l1::tlb_entry before = slot;
                if (!parent || !parent->read_8bit || !parent->write_8bit || !parent->read_8bit(address, &byte)) {
                    return 0;
                }
                if (!parent->write_8bit(address, &byte)) {
                    slot = before;
                    page_dropped(cpu, address);
                    return 0;
                }
                host = tlb->lookup(address);
            }
            if (host) {
                learn_page(cpu, address);
            }
            return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(host));
        }

        // What generated code calls in front of a block that has a stand-in
        // (cpu/dyncom/standin.h): the guest instructions the stand-in did
        // the work of, with the state where the guest goes on, or 0 with
        // nothing changed.
        std::uint32_t run_standin(const std::uint32_t index, const std::uint32_t cpu_address, const std::uint32_t pc) {
            ARMul_State *cpu = reinterpret_cast<ARMul_State *>(static_cast<std::uintptr_t>(cpu_address));
            return standin::run(static_cast<int>(index), cpu, pc);
        }
    }

    struct state {
        std::uint32_t gen = 0;
        layout where{};
        bool shared = false;
        // settings::direct_steps as it was when this generation began: all
        // functions of a generation agree on it.
        bool direct_steps = true;
        pthread_t owner{};

        // Every block that has compiled code, by address space and address,
        // and in front of it a direct-mapped table of the same for the
        // lookup between two functions, which must be quick.
        std::unordered_map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t>> all;
        std::vector<map_entry> map;
        // The address space a block's code is kept under. A function made
        // only of code that every address space maps alike (settings::share)
        // is kept under SPACE_COMMON, and a process that has no function of
        // its own (none made from code only it has, which is code a game
        // wrote for itself) looks everything up there, generated code
        // included. So the ROM and the loaded programs are compiled once for
        // all processes and found by all of them through one entry. A
        // process with functions of its own has its own space; what the
        // common one holds is entered under it when it first asks (find).
        std::unordered_map<std::uint32_t, std::uint32_t> own_functions; // by address space: how many it has of its own
        std::uint32_t space_asid = MAP_EMPTY; // the address space space_of() answered for last
        std::uint32_t space_last = SPACE_COMMON;

        std::uint32_t space_of(const std::uint32_t asid) {
            if (asid != space_asid) {
                space_asid = asid;
                space_last = own_functions.count(asid) ? asid : SPACE_COMMON;
            }
            return space_last;
        }

        // A function of an address space's own was made (1) or went (-1).
        void own(const std::uint32_t asid, const int change) {
            const auto it = own_functions.find(asid);
            if (change > 0) {
                if (it == own_functions.end()) {
                    own_functions.emplace(asid, 1);
                } else {
                    it->second++;
                }
            } else if (it != own_functions.end() && --it->second == 0) {
                own_functions.erase(it);
            }
            space_asid = MAP_EMPTY;
        }
        // What generated code reads to find its way in `map` (layout::asid,
        // asid_mix, linked): the address space the processor is in, that
        // times map_slot()'s constant, and the steps it took by itself.
        std::uint32_t link_asid = 0;
        std::uint32_t link_asid_mix = 0;
        std::uint32_t linked = 0;
        std::vector<std::uint32_t> free_slots;
        std::vector<std::uint32_t> used_slots;

        // What each live function was made from, for throwing away the ones
        // made from code that changed (forget_code): its pages, and the
        // blocks it put into the map (an address space and key each).
        struct function_info {
            std::vector<std::uint32_t> pages;
            std::vector<std::pair<std::uint32_t, std::uint32_t>> spans;
            std::vector<std::uint64_t> keys;
            std::uint32_t owner = SPACE_COMMON; // the address space whose own code it is made of, or all
        };
        std::unordered_map<std::uint32_t, function_info> functions; // by table slot
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> functions_by_page;

        // The page table: for every page of the guest's address space a word
        // for reading and one for writing. PAGE_ASK (odd) sends generated
        // code to the helper; anything else (even) is what to add to a guest
        // address in the page to have the host's. A word is set from an
        // entry of the interpreter's TLB (learn_page), under the tag that
        // entry has, and taken back when the TLB is told to forget the page
        // or everything (page_dropped, pages_dropped). It outlives the
        // entry's eviction by another page, which changes nothing: the page
        // is still the guest's, and the TLB's slow path would only put the
        // same entry back. `pages_set` lists the pages that have a word.
        std::vector<std::uint32_t> pages;
        std::vector<std::uint32_t> pages_set;
        std::vector<bool> listed; // by page: on pages_set
        // By 4 KB page: its code was changed, and the interpreter forgot the
        // blocks that start in it (forget_code). Kept for good: a page that
        // was written once is likely to be written again.
        std::vector<bool> rewritten;
        std::uint32_t page_bits = 12;

        // Blocks halfway to being hot, whose regions go into the next module.
        struct warm_block {
            block_header *header;
            std::uint32_t key; // address | Thumb bit
            std::uint32_t asid;
        };
        std::vector<warm_block> warm;

        // Compiling is paid for by the frame it happens in: no more than
        // settings::window_us of it in any stretch of WINDOW_US.
        std::uint64_t window_start = 0;
        std::uint64_t window_spent = 0;
        // The clock as it was read last: once in a time slice, when the
        // first block of the slice asks to be compiled (`now_stale`, set by
        // slice_begin), and at the end of every compilation. Whether a block
        // may be compiled now is decided on this, so that putting a block
        // off costs no reading of the clock: while a game starts, tens of
        // thousands of blocks a second are put off.
        std::uint64_t now_us = 0;
        bool now_stale = true;

        std::uint64_t now() {
            if (now_stale) {
                now_us = clock_us();
                now_stale = false;
            }
            return now_us;
        }

        // Translations thrown away again and again (a game with breakpoints
        // patched into it has its code "changed" at every hit) would have
        // everything compiled again each time, for nothing. After a flush
        // that follows another within FLUSH_NEAR_US nothing is compiled for a
        // while, and for twice as long each time it goes on.
        std::uint32_t asked = 0; // compilations asked for since the last flush (settings::defer_all_but_one_in)
        std::uint64_t last_flush = 0;
        std::uint64_t hold = 0;
        std::uint64_t hold_until = 0;
        std::uint32_t slices = 0;
        std::uint64_t published_regions = ~0ULL;
        counters n;

        void clear_map() {
            map.assign(MAP_SIZE, { MAP_EMPTY, MAP_EMPTY, 0, 0 });
            all.clear();
            own_functions.clear();
            space_asid = MAP_EMPTY;
        }

        static std::uint64_t wide(const std::uint32_t key, const std::uint32_t asid) {
            return (static_cast<std::uint64_t>(asid) << 32) | key;
        }

        // A block that has code already keeps it: the older function is the
        // one the host has had time to optimise.
        bool put(const std::uint32_t key, const std::uint32_t asid, const std::uint32_t fn, const std::uint32_t blk) {
            if (!all.emplace(wide(key, asid), std::make_pair(fn, blk)).second) {
                return false;
            }
            map[map_slot(key, asid)] = { key, asid, fn, blk };
            return true;
        }

        void drop(const std::uint64_t wide_key) {
            const std::uint32_t key = static_cast<std::uint32_t>(wide_key);
            const std::uint32_t asid = static_cast<std::uint32_t>(wide_key >> 32);
            all.erase(wide_key);
            map_entry &e = map[map_slot(key, asid)];
            if (e.key == key && e.asid == asid) {
                e = { MAP_EMPTY, MAP_EMPTY, 0, 0 };
            }
        }

        // The block's entry in the quick table, filled from the full one
        // when it was pushed out, for the process `asid`. Null when the
        // block has no code. In a process with a space of its own, a block
        // that the common space has code for is entered under the
        // process's first; the function keeps that key with its own, to be
        // dropped with them.
        const map_entry *find(const std::uint32_t key, const std::uint32_t asid) {
            const std::uint32_t space = space_of(asid);
            map_entry &e = map[map_slot(key, space)];
            if (e.key == key && e.asid == space) {
                return &e;
            }
            auto it = all.find(wide(key, space));
            if (it == all.end()) {
                if (space == SPACE_COMMON) {
                    return nullptr;
                }
                const auto common = all.find(wide(key, SPACE_COMMON));
                if (common == all.end()) {
                    return nullptr;
                }
                const auto info = functions.find(common->second.first);
                if (info == functions.end()) {
                    return nullptr; // not handed to the host yet
                }
                const std::pair<std::uint32_t, std::uint32_t> code = common->second;
                it = all.emplace(wide(key, space), code).first;
                info->second.keys.push_back(wide(key, space));
                n.aliased++;
            }
            e = { key, space, it->second.first, it->second.second };
            return &e;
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
            direct_steps = g_settings.direct_steps;
            g_direct_steps_in_use.store(direct_steps, std::memory_order_relaxed);

            const std::uint64_t now = clock_us();
            if (g_settings.hold_after_flushes && last_flush && now - last_flush < FLUSH_NEAR_US) {
                hold = std::min<std::uint64_t>(std::max<std::uint64_t>(hold * 2, HOLD_FIRST_US), HOLD_MOST_US);
            } else {
                hold = 0;
            }
            last_flush = now;
            hold_until = now + hold;
            // What hot() compares hold_until with: an older reading would
            // read as a hold that was not asked for.
            now_us = now;
            now_stale = false;

            if (!used_slots.empty()) {
                eka2l1_wasmjit_js_release(used_slots.data(), static_cast<int>(used_slots.size()));
                free_slots.insert(free_slots.end(), used_slots.rbegin(), used_slots.rend());
                used_slots.clear();
            }
            functions.clear();
            functions_by_page.clear();
            clear_map();
            forget_kept();
            asked = 0;
            window_spent = 0;
            warm.clear(); // their headers went with the translations
            n.flushes++;
            n.live = 0;
        }

        void publish() {
            const std::uint64_t values[PUBLISHED] = { n.regions, n.region_insts, n.module_bytes, n.compile_us, n.compile_us_max,
                n.refused, n.failed, n.deferred, n.flushes, n.live, n.calls, n.insts, n.modules, n.chained, n.forgotten,
                n.shared, n.adopted, n.kept, n.aliased, n.unhooked, n.eager };
            for (int i = 0; i < PUBLISHED; i++) {
                g_published[i].store(values[i], std::memory_order_relaxed);
            }
            published_regions = n.regions;
        }
    };

    static std::atomic<bool> g_retune{ false };

    void retune() {
        g_retune.store(true, std::memory_order_relaxed);
    }

    settings &tune() {
        return g_settings;
    }

    bool direct_steps_in_use() {
        return g_direct_steps_in_use.load(std::memory_order_relaxed);
    }

    void set_enabled(const bool on) {
        g_wanted.store(on, std::memory_order_relaxed);
    }

    bool wanted() {
        return g_wanted.load(std::memory_order_relaxed);
    }

    bool enabled() {
        return g_wanted.load(std::memory_order_relaxed) && g_available.load(std::memory_order_relaxed) != 0;
    }

    bool available() {
        return g_available.load(std::memory_order_relaxed) != 0;
    }

    counters totals() {
        counters c;
        std::uint64_t v[PUBLISHED];
        for (int i = 0; i < PUBLISHED; i++) {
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
        c.modules = v[12];
        c.chained = v[13];
        c.forgotten = v[14];
        c.shared = v[15];
        c.adopted = v[16];
        c.kept = v[17];
        c.aliased = v[18];
        c.unhooked = v[19];
        c.eager = v[20];
        return c;
    }

    const std::uint32_t *exit_counts() {
        return g_exit_counts;
    }

    std::uint32_t block_run_counter(const std::uint32_t key, const std::uint32_t region, const std::uint32_t insts) {
        const std::lock_guard<std::mutex> guard(g_block_runs_lock);
        if (g_block_runs.empty()) {
            g_block_runs.resize(BLOCK_RUNS_MOST);
            g_block_runs_of.reserve(BLOCK_RUNS_MOST);
        }
        if (g_block_runs_of.size() >= BLOCK_RUNS_MOST) {
            return 0;
        }
        g_block_runs_of.push_back({ key, region, insts, 0 });
        return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&g_block_runs[g_block_runs_of.size() - 1]));
    }

    std::size_t block_runs(block_run *out, const std::size_t most, const bool zero) {
        const std::lock_guard<std::mutex> guard(g_block_runs_lock);
        std::vector<block_run> ran;
        for (std::size_t i = 0; i < g_block_runs_of.size(); i++) {
            if (const std::uint32_t runs = g_block_runs[i]) {
                ran.push_back(g_block_runs_of[i]);
                ran.back().runs = runs;
            }
        }
        std::sort(ran.begin(), ran.end(), [](const block_run &a, const block_run &b) {
            return static_cast<std::uint64_t>(a.runs) * a.insts > static_cast<std::uint64_t>(b.runs) * b.insts;
        });
        for (std::size_t i = 0; out && i < ran.size() && i < most; i++) {
            out[i] = ran[i];
        }
        if (zero) {
            std::fill(g_block_runs.begin(), g_block_runs.end(), 0U);
        }
        return ran.size();
    }

    std::size_t kept_regions(kept_region *out, const std::size_t most) {
        const std::lock_guard<std::mutex> guard(g_kept_lock);
        std::size_t count = 0;
        for (const kept &k : g_kept) {
            for (const kept_region &r : k.regions) {
                if (out && count < most) {
                    out[count] = r;
                }
                count++;
            }
        }
        return count;
    }

    std::size_t kept_module(const std::uint32_t module, std::uint8_t *out, const std::size_t most) {
        const std::lock_guard<std::mutex> guard(g_kept_lock);
        for (const kept &k : g_kept) {
            if (k.id == module) {
                if (out && most >= k.bytes.size()) {
                    std::memcpy(out, k.bytes.data(), k.bytes.size());
                }
                return k.bytes.size();
            }
        }
        return 0;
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
        j->direct_steps = g_settings.direct_steps;
        g_direct_steps_in_use.store(j->direct_steps, std::memory_order_relaxed);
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
        j->where.cpsr = address(&cpu->Cpsr);
        j->where.num_to_execute = address(&cpu->NumInstrsToExecute);
        j->where.tlb = address(&tlb->entries[0]);
        j->where.page_bits = static_cast<std::uint32_t>(tlb->page_bits);
        j->where.exit_counts = address(&g_exit_counts[0]);

        // With tail calls a function goes on in the next one by itself.
        {
            module_function probe_function;
            code_writer w;
            for (std::uint32_t i = 0; i < REGION_PARAMS; i++) {
                w.get(i);
            }
            w.i32c(0);
            w.return_call_indirect(REGION_TYPE);
            probe_function.append(w);
            const std::vector<std::uint8_t> module = build_module({ probe_function }, j->shared, true);
            if (eka2l1_wasmjit_js_valid(module.data(), static_cast<int>(module.size()))) {
                j->where.map = address(j->map.data());
                j->where.map_bits = MAP_BITS;
                j->where.asid = address(&j->link_asid);
                j->where.asid_mix = address(&j->link_asid_mix);
                j->where.linked = address(&j->linked);
            }
        }

        // The helpers find the access's size in the state address's low bits.
        if (j->where.cpu & 3) {
            delete j;
            g_available.store(0, std::memory_order_relaxed);
            return nullptr;
        }

        // Generated code reaches the state's fields as offsets from Reg[0].
        for (const std::uint32_t field : { j->where.nflag, j->where.zflag, j->where.cflag, j->where.vflag, j->where.tflag,
                 j->where.cpsr, j->where.num_to_execute }) {
            if (field < j->where.reg) {
                delete j;
                g_available.store(0, std::memory_order_relaxed);
                return nullptr;
            }
        }

        // The entry's fields as generated code reads them.
        const r12l1::tlb_entry *first = &tlb->entries[0];
        if (address(&first->read_addr) != j->where.tlb || address(&first->write_addr) != j->where.tlb + 4
            || address(&first->host_base) != j->where.tlb + 12 || j->where.page_bits < 8 || j->where.page_bits > 20) {
            delete j;
            g_available.store(0, std::memory_order_relaxed);
            return nullptr;
        }

        // The page table: two words for each page of the 32-bit address space.
        j->page_bits = j->where.page_bits;
        j->pages.assign(static_cast<std::size_t>(2) << (32 - j->page_bits), PAGE_ASK);
        j->listed.assign(static_cast<std::size_t>(1) << (32 - j->page_bits), false);
        j->rewritten.assign(static_cast<std::size_t>(1) << (32 - 12), false);
        j->where.pages = address(j->pages.data());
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

        if (g_retune.exchange(false, std::memory_order_relaxed)) {
            // As dyncom_core::clear_instruction_cache() does it: the blocks
            // go, and with them their headers, which is what says that a
            // block has compiled code. The functions follow when the
            // generation is next compared.
            cpu->forget_all_blocks();
        }

        g_threshold = g_settings.threshold ? g_settings.threshold : 1;
        g_warm = g_settings.batch_regions > 1 ? g_threshold / 2 : 0;
        j->now_stale = true;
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

    namespace {
        void learn_page(ARMul_State *cpu, const std::uint32_t address) {
            state *j = cpu->jit_state;
            if (!j || j->pages.empty()) {
                return;
            }
            r12l1::tlb *tlb = cpu->mem_cache_;
            const std::uint32_t page = address >> j->page_bits;
            const std::uint32_t start = page << j->page_bits;
            const r12l1::tlb_entry &entry = tlb->entries[page & (r12l1::TLB_ENTRY_COUNT - 1)];
            if (!entry.host_base) {
                return;
            }
            const std::uint32_t offset = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(entry.host_base)) - start;
            if (offset & 1) {
                return; // cannot be told from PAGE_ASK: such a page is always asked for
            }
            const bool read = entry.read_addr == start;
            const bool write = entry.write_addr == start;
            if (!read && !write) {
                return;
            }
            // Listed first: a page with a word set is always on the list
            // that pages_dropped() goes through.
            if (!j->listed[page]) {
                if (j->pages_set.size() >= PAGES_SET_MOST) {
                    pages_dropped(cpu); // a list that only grew: start again
                }
                j->pages_set.push_back(page);
                j->listed[page] = true;
            }
            // The entry says all there is about the page now (an entry put in
            // again may have another protection).
            std::uint32_t *words = &j->pages[static_cast<std::size_t>(page) * 2];
            words[0] = read ? offset : PAGE_ASK;
            words[1] = write ? offset : PAGE_ASK;
        }
    }

    bool forget_code(ARMul_State *cpu, const std::uint32_t address, const std::uint64_t size) {
        const std::uint64_t end = std::min<std::uint64_t>(static_cast<std::uint64_t>(address) + size, 1ULL << 32);
        const std::uint32_t first_page = address >> 12;
        const std::uint32_t last_page = static_cast<std::uint32_t>((std::max<std::uint64_t>(end, static_cast<std::uint64_t>(address) + 1) - 1) >> 12);
        state *j = cpu->jit_state;
        if (!j) {
            return true;
        }
        // The function table is the owning thread's, and the functions of an
        // earlier generation are all thrown away anyway (sync): either way
        // the generation change that follows does it all, and the blocks
        // must all go with them.
        if (!pthread_equal(j->owner, pthread_self()) || j->gen != cpu->trans_gen) {
            return false;
        }

        // The blocks of these pages are about to be translated again, with
        // their counts at nothing.
        if (size <= REWRITTEN_MOST) {
            for (std::uint32_t page = first_page ? first_page - 1 : 0; page <= last_page; page++) {
                j->rewritten[page] = true;
            }
        }

        // The functions that have code in the range's pages: by the page,
        // or by the function where the range has more pages than there are
        // pages with functions (a whole program that is unloaded).
        std::vector<std::uint32_t> slots;
        if (static_cast<std::uint64_t>(last_page - first_page) < j->functions_by_page.size()) {
            for (std::uint32_t page = first_page;; page++) {
                const auto it = j->functions_by_page.find(page);
                if (it != j->functions_by_page.end()) {
                    slots.insert(slots.end(), it->second.begin(), it->second.end());
                }
                if (page == last_page) {
                    break;
                }
            }
        } else {
            for (const auto &[page, list] : j->functions_by_page) {
                if (page >= first_page && page <= last_page) {
                    slots.insert(slots.end(), list.begin(), list.end());
                }
            }
        }
        std::sort(slots.begin(), slots.end());
        slots.erase(std::unique(slots.begin(), slots.end()), slots.end());

        std::vector<std::uint32_t> gone;
        for (const std::uint32_t slot : slots) {
            const auto it = j->functions.find(slot);
            if (it == j->functions.end()) {
                continue;
            }
            // Made from the bytes that changed? A function made from other
            // code in the same page stays (a game that writes code into a
            // buffer runs code beside it).
            bool touched = false;
            for (const auto &span : it->second.spans) {
                touched = touched || (span.first < end && address < span.second);
            }
            if (!touched) {
                continue;
            }
            for (const std::uint64_t wide_key : it->second.keys) {
                j->drop(wide_key);
            }
            if (it->second.owner != SPACE_COMMON) {
                j->own(it->second.owner, -1);
            }
            // An interpreter block that is kept (its code did not change)
            // and was sent to this function counts towards a function of
            // its own again. Such a block may be any process's, so they are
            // looked for where they start: in the pages the function has
            // code in, less those whose blocks the interpreter forgets next
            // (the range's and the one before: dyncom_core::imb_range).
            for (const std::uint32_t page : it->second.pages) {
                if (page + 1 >= first_page && page <= last_page) {
                    continue;
                }
                const auto blocks = cpu->blocks_by_page.find(page);
                if (blocks == cpu->blocks_by_page.end()) {
                    continue;
                }
                for (const std::uint64_t block_key : blocks->second) {
                    const auto block = cpu->instruction_cache.find(block_key);
                    if (block != cpu->instruction_cache.end()) {
                        block_header *h = reinterpret_cast<block_header *>(&cpu->trans_cache_buf[block->second - sizeof(block_header)]);
                        if (h->fn == (HEADER_COMPILED | slot)) {
                            h->fn = 0;
                            h->blk = 0;
                            j->n.unhooked++;
                        }
                    }
                }
            }
            for (const std::uint32_t page : it->second.pages) {
                std::vector<std::uint32_t> &list = j->functions_by_page[page];
                list.erase(std::remove(list.begin(), list.end(), slot), list.end());
                if (list.empty()) {
                    j->functions_by_page.erase(page);
                }
            }
            j->functions.erase(it);
            gone.push_back(slot);
            j->n.live--;
            j->n.forgotten++;
        }

        // `gone` is in rising order, as `slots` was.
        if (!gone.empty()) {
            j->used_slots.erase(std::remove_if(j->used_slots.begin(), j->used_slots.end(), [&gone](const std::uint32_t slot) {
                return std::binary_search(gone.begin(), gone.end(), slot);
            }), j->used_slots.end());
            eka2l1_wasmjit_js_release(gone.data(), static_cast<int>(gone.size()));
            j->free_slots.insert(j->free_slots.end(), gone.begin(), gone.end());
        }

        // The interpreter moves its generation on next: that is this, seen.
        j->gen = cpu->trans_gen + 1;
        return true;
    }

    namespace {
        // What compiled code calls for a system call (compiler.cpp,
        // gen_system_call): the interpreter's SWI, from its budget's rebase
        // to its LOAD_NZCVT. The answer is the room the slice has left after
        // `executed` instructions, or ~0 (none) when compiled code must stop
        // here: the translations changed under it (the call was an IMB_Range,
        // say), or the processor is no longer where compiled code may run.
        std::uint32_t system_call(const std::uint32_t cpu_address, const std::uint32_t number, const std::uint32_t executed) {
            ARMul_State *cpu = state_of(cpu_address);
            const std::uint32_t gen = cpu->trans_gen;
            const std::uint32_t asid = cpu->instruction_cache_asid;

            cpu->NumInstrsToExecute = executed >= cpu->NumInstrsToExecute ? 0 : cpu->NumInstrsToExecute - executed;
            cpu->Cpsr = (cpu->Cpsr & 0x0fffffdf) | (cpu->NFlag << 31) | (cpu->ZFlag << 30) | (cpu->CFlag << 29) | (cpu->VFlag << 28)
                | (cpu->TFlag << 5);
            cpu->RaiseSystemCall(number);
            cpu->exmonitor()->clear_exclusive();
            cpu->NFlag = cpu->Cpsr >> 31;
            cpu->ZFlag = (cpu->Cpsr >> 30) & 1;
            cpu->CFlag = (cpu->Cpsr >> 29) & 1;
            cpu->VFlag = (cpu->Cpsr >> 28) & 1;
            cpu->TFlag = (cpu->Cpsr >> 5) & 1;

            if (cpu->trans_gen != gen) {
                // A whole flush leaves the functions of the generation before
                // in the map until they are synced away: now, so that the way
                // out finds none of them.
                if (cpu->jit_state && cpu->jit_state->gen != cpu->trans_gen) {
                    cpu->jit_state->sync(cpu);
                }
                return ~0U;
            }
            if (cpu->Mode != USER32MODE || (cpu->Cpsr & EBIT) || !cpu->NirqSig) {
                return ~0U;
            }
            // Functions go on in one another by the address space run()
            // gave them, which is the one the call began in.
            if (cpu->instruction_cache_asid != asid) {
                return ~0U;
            }
            const std::uint64_t budget = cpu->NumInstrsToExecute;
            if (budget <= executed) {
                return ~0U;
            }
            return static_cast<std::uint32_t>(std::min<std::uint64_t>(budget - executed, 0x7FFFFFFF));
        }
    }

    namespace {
        // LDREX and STREX from compiled code (compiler.cpp, gen_exclusive):
        // the interpreter's calls of the exclusive monitor. The access's
        // size is in the low bits of the state's address (0: a byte, 1: a
        // halfword, 2: a word).
        std::uint32_t exclusive_read(const std::uint32_t tagged, const std::uint32_t address) {
            ARMul_State *cpu = state_of(tagged);
            switch (tagged & 3) {
            case 0:
                return cpu->exmonitor()->exclusive_read8(cpu->parent(), address);
            case 1:
                return cpu->exmonitor()->exclusive_read16(cpu->parent(), address);
            default:
                return cpu->exmonitor()->exclusive_read32(cpu->parent(), address);
            }
        }

        std::uint32_t exclusive_write(const std::uint32_t tagged, const std::uint32_t address, const std::uint32_t value) {
            ARMul_State *cpu = state_of(tagged);
            bool done = false;
            switch (tagged & 3) {
            case 0:
                done = cpu->exmonitor()->exclusive_write8(cpu->parent(), address, static_cast<std::uint8_t>(value));
                break;
            case 1:
                done = cpu->exmonitor()->exclusive_write16(cpu->parent(), address, static_cast<std::uint16_t>(value));
                break;
            default:
                done = cpu->exmonitor()->exclusive_write32(cpu->parent(), address, value);
                break;
            }
            return done ? 0 : 1;
        }
    }

    void page_added(ARMul_State *cpu, const std::uint32_t address) {
        learn_page(cpu, address);
    }

    void page_dropped(ARMul_State *cpu, const std::uint32_t address) {
        state *j = cpu->jit_state;
        if (j && !j->pages.empty()) {
            std::uint32_t *words = &j->pages[static_cast<std::size_t>(address >> j->page_bits) * 2];
            words[0] = PAGE_ASK;
            words[1] = PAGE_ASK;
        }
    }

    void pages_dropped(ARMul_State *cpu) {
        state *j = cpu->jit_state;
        if (j && !j->pages.empty()) {
            for (const std::uint32_t page : j->pages_set) {
                j->pages[static_cast<std::size_t>(page) * 2] = PAGE_ASK;
                j->pages[static_cast<std::size_t>(page) * 2 + 1] = PAGE_ASK;
                j->listed[page] = false;
            }
            j->pages_set.clear();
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

    void translations_restarted(ARMul_State *cpu) {
        state *j = cpu->jit_state;
        // Functions of a generation that was not seen yet are thrown away
        // as ever (sync), and so is everything when another thread asks.
        if (!j || !g_settings.keep_compiled || j->gen + 1 != cpu->trans_gen || !pthread_equal(j->owner, pthread_self())) {
            return;
        }
        j->gen = cpu->trans_gen;
        j->warm.clear(); // their headers went with the translations
        j->n.kept++;
    }

    void warm(ARMul_State *cpu, block_header *h) {
        state *j = cpu->jit;
        if (j->gen != cpu->trans_gen) {
            return; // hot() comes to terms with the new translations first
        }
        // Blocks of other processes wait here until their process gets a
        // module of its own, which may be never: the oldest make room.
        if (j->warm.size() >= WARM_MOST) {
            j->warm.erase(j->warm.begin());
        }
        j->warm.push_back({ h, cpu->Reg[15] | (cpu->TFlag ? 1U : 0U), cpu->instruction_cache_asid });
    }

    void translated(ARMul_State *cpu, const std::size_t ptr) {
        state *j = cpu->jit;
        block_header *h = reinterpret_cast<block_header *>(&cpu->trans_cache_buf[ptr - sizeof(block_header)]);
        if (g_settings.adopt) {
            j->sync(cpu);
            if (const map_entry *e = j->find(cpu->Reg[15] | (cpu->TFlag ? 1U : 0U), cpu->instruction_cache_asid)) {
                h->fn = HEADER_COMPILED | e->fn;
                h->blk = e->blk;
                j->n.adopted++;
                return;
            }
        }
        // Code that is written again and again: the block was most likely
        // here before, and lost its count with its translation.
        if (j->rewritten[cpu->Reg[15] >> 12] && g_settings.rewritten_threshold < g_threshold) {
            h->fn = g_threshold - (g_settings.rewritten_threshold ? g_settings.rewritten_threshold : 1);
            j->n.eager++;
        }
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

        // On the slice's time, not the clock's (state::now_us).
        if (j->now() - j->window_start >= WINDOW_US) {
            j->window_start = j->now_us;
            j->window_spent = 0;
        }
        const bool put_off = g_settings.defer_all_but_one_in && (j->asked++ % g_settings.defer_all_but_one_in) != 0;
        if (put_off || j->window_spent >= g_settings.window_us || j->now_us < j->hold_until) {
            // Enough compiled for now (the game must get its frame out), or
            // the translations are being thrown away faster than compiling
            // pays. The block asks again after a few more entries.
            h->fn = g_threshold > RETRY_AFTER ? g_threshold - RETRY_AFTER : 0;
            j->n.deferred++;
            return false;
        }

        // Whatever comes of it, the time is taken off this frame's allowance.
        struct spent {
            state *j;
            std::uint64_t from;
            std::uint64_t us() const {
                return clock_us() - from;
            }
            ~spent() {
                const std::uint64_t end = clock_us();
                j->window_spent += end - from;
                j->now_us = end;
            }
        } timer{ j, clock_us() };

        // One module: the region of this block, then those of the blocks
        // that are on their way to being hot, each a function of its own.
        // A region's blocks are entered in the map as soon as it is
        // translated, so that the next region ends where this one begins.
        struct member {
            block_header *header;
            std::uint32_t key;
            std::uint32_t owner; // the space it is kept under: the process's, or SPACE_COMMON
            std::uint32_t entry_blk;
            std::uint32_t slot;
            std::vector<std::uint64_t> added; // what it put into the map
            std::vector<std::uint32_t> pages;
            std::vector<std::pair<std::uint32_t, std::uint32_t>> spans;
            kept_region kept; // for settings::keep_modules
        };
        std::vector<member> members;
        std::vector<module_function> functions;
        std::size_t bytes = 0;
        std::uint64_t insts = 0;

        const auto translate = [&](block_header *header, const std::uint32_t key, const std::uint32_t process) {
            // (Through find(), so that code another process had compiled
            // counts, where it is this one's too.)
            const auto compiled = [j, process](const std::uint32_t block) {
                return j->find(block, process) != nullptr;
            };

            region r;
            settings limits = g_settings;
            limits.direct_steps = j->direct_steps;
            if (!compile_region(cpu, key, j->where, limits, compiled, r)) {
                header->fn = HEADER_NEVER;
                j->n.refused++;
                return false;
            }
            const std::uint32_t slot = j->take_slot();
            if (!slot) {
                header->fn = HEADER_NEVER;
                j->n.failed++;
                return false;
            }

            // Made only of code that every process has at these addresses?
            // Then it is every process's function. Otherwise it is this
            // process's own, which from now on has a space of its own.
            bool for_all = g_settings.share && !r.spans.empty();
            for (const auto &span : r.spans) {
                for_all = for_all && cpu->shared_code(span.first, span.second - 1);
            }
            const std::uint32_t owner = for_all ? SPACE_COMMON : process;
            if (!for_all) {
                j->own(process, 1);
            }

            member m{ header, key, owner, r.entry_blk, slot, {}, std::move(r.pages), std::move(r.spans),
                { 0, 0, key, owner, r.insts, r.blocks, static_cast<std::uint32_t>(r.function.body.d.size()) } };
            for (const region::entry &e : r.entries) {
                if (j->put(e.key, owner, slot, e.blk)) {
                    m.added.push_back(state::wide(e.key, owner));
                }
            }
            bytes += r.function.body.d.size();
            insts += r.insts;
            members.push_back(std::move(m));
            functions.push_back(std::move(r.function));
            return true;
        };

        const bool first = translate(h, pc | thumb, asid);

        // The translator reads guest code as the running process sees it, so
        // only blocks of this address space can come along.
        std::vector<state::warm_block> later;
        for (const state::warm_block &w : j->warm) {
            if (w.header == h || (w.header->fn & HEADER_COMPILED)) {
                continue; // this one, or dealt with since
            }
            if (j->find(w.key, w.asid)) {
                continue; // inside a region by now; its header finds that when it is hot
            }
            if (w.asid != asid || members.size() >= g_settings.batch_regions || bytes >= g_settings.batch_bytes) {
                later.push_back(w);
                continue;
            }
            translate(w.header, w.key, w.asid);
        }
        j->warm = std::move(later);

        if (members.empty()) {
            return false;
        }

        const int helper = static_cast<int>(reinterpret_cast<std::uintptr_t>(&host_pointer));
        const int standin_helper = static_cast<int>(reinterpret_cast<std::uintptr_t>(&run_standin));
        const int helper_write = static_cast<int>(reinterpret_cast<std::uintptr_t>(&host_pointer_write));
        const int system_call_helper = static_cast<int>(reinterpret_cast<std::uintptr_t>(&system_call));
        const int exclusive_read_helper = static_cast<int>(reinterpret_cast<std::uintptr_t>(&exclusive_read));
        const int exclusive_write_helper = static_cast<int>(reinterpret_cast<std::uintptr_t>(&exclusive_write));
        std::uint64_t module_bytes = 0;

        // Hands the functions `from` to `to` to the host as one module.
        const auto load = [&](const std::size_t from, const std::size_t to) {
            std::vector<std::uint32_t> slots;
            for (std::size_t i = from; i < to; i++) {
                slots.push_back(members[i].slot);
            }
            const std::vector<module_function> part(functions.begin() + from, functions.begin() + to);
            const std::vector<std::uint8_t> module = build_module(part, j->shared, j->where.map != 0, g_settings.names);
            if (!eka2l1_wasmjit_js_load(module.data(), static_cast<int>(module.size()), slots.data(), static_cast<int>(slots.size()), helper,
                    standin_helper, helper_write, system_call_helper, exclusive_read_helper, exclusive_write_helper)) {
                return false;
            }
            if (g_settings.keep_modules) {
                std::vector<kept_region> regions;
                for (std::size_t i = from; i < to; i++) {
                    regions.push_back(members[i].kept);
                    regions.back().index = static_cast<std::uint32_t>(i - from);
                }
                keep_module(module, std::move(regions));
            }
            module_bytes += module.size();
            j->n.modules++;
            return true;
        };
        const auto give_up = [&](const member &m) {
            for (const std::uint64_t key : m.added) {
                j->drop(key);
            }
            if (m.owner != SPACE_COMMON) {
                j->own(m.owner, -1);
            }
            j->free_slots.push_back(m.slot);
            m.header->fn = HEADER_NEVER;
            j->n.failed++;
        };
        const auto link = [&](member &m) {
            j->used_slots.push_back(m.slot);
            for (const std::uint32_t page : m.pages) {
                j->functions_by_page[page].push_back(m.slot);
            }
            state::function_info &info = j->functions[m.slot];
            info.pages = std::move(m.pages);
            info.spans = std::move(m.spans);
            info.owner = m.owner;
            if (m.owner == SPACE_COMMON) {
                j->n.shared++;
            }
            info.keys.insert(info.keys.end(), m.added.begin(), m.added.end());
            m.header->fn = HEADER_COMPILED | m.slot;
            m.header->blk = m.entry_blk;
            j->n.regions++;
            j->n.live++;
        };

        bool first_linked = first;
        if (load(0, members.size())) {
            for (member &m : members) {
                link(m);
            }
        } else {
            // The host would not have the module. One function of it may be
            // to blame, so each gets a module of its own before it is given
            // up on; a block that is given up on is not tried again.
            for (std::size_t i = 0; i < members.size(); i++) {
                if (members.size() > 1 && load(i, i + 1)) {
                    link(members[i]);
                } else {
                    give_up(members[i]);
                    if (i == 0) {
                        first_linked = false;
                    }
                }
            }
        }

        const std::uint64_t us = timer.us();
        j->n.region_insts += insts;
        j->n.module_bytes += module_bytes;
        j->n.compile_us += us;
        if (us > j->n.compile_us_max) {
            j->n.compile_us_max = us;
        }

        return (first && first_linked) ? run(cpu, h, num_instrs) : false;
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
        std::uint32_t chained = 0;

        // Functions that go on in one another by themselves look blocks up
        // as find() does, in this process's space.
        const std::uint32_t space = j->space_of(asid);
        j->link_asid = space;
        j->link_asid_mix = space * MAP_ASID_MIX;
        j->linked = 0;

        for (;; chained++) {
            // The room the slice has left, in 32 bits (none: -1), and the flags.
            const std::int64_t room = static_cast<std::int64_t>(cpu->NumInstrsToExecute) - static_cast<std::int64_t>(n);
            const std::uint32_t rem = room > 0x7FFFFFFF ? 0x7FFFFFFFU : room >= 0 ? static_cast<std::uint32_t>(room) : ~0U;
            const std::uint32_t flags = (cpu->NFlag << 31) | (cpu->CFlag & 1) | ((cpu->VFlag & 1) << 1);
            const std::uint32_t after = reinterpret_cast<jit_fn>(static_cast<std::uintptr_t>(fn))(n, blk, rem, flags, cpu->ZFlag ? 0 : 1);
            // A system call made from compiled code may have changed what
            // run() requires (see above).
            if (cpu->Mode != USER32MODE || (cpu->Cpsr & EBIT) || !cpu->NirqSig) {
                n = after;
                break;
            }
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
            const map_entry *e = j->find(key, asid);
            if (!e) {
                break;
            }
            fn = e->fn;
            blk = e->blk;
        }

        j->n.calls++;
        j->n.chained += chained + j->linked;
        j->n.insts += n - before;
        num_instrs = n;
        return n != before;
    }
}

#endif
