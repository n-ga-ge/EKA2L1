// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

struct ARMul_State;

// Host code that stands in for guest routines the interpreter would otherwise
// run instruction by instruction: the firmware's division, its per-pixel
// bitmap calls, a search loop of its font store, the pixel loop of the
// emulator's own screen driver.
//
// A stand-in is found when a block of guest code is translated: the block's
// first address is looked up in a table, and the guest's bytes there (and at
// whatever else the stand-in relies on, a routine it calls for instance) must
// have the hash the table gives. The interpreter then puts a synthetic
// instruction in front of the block, which calls the stand-in each time the
// block is entered. The table holds addresses and hashes, never guest code.
//
// The contract of a stand-in, which tools/standins in the arcade repository
// tests against the guest's own code on random inputs:
//
//  - It either does the whole routine or nothing. Before it changes a
//    register or a byte it has made sure it can finish: every page it reads
//    or writes is one the guest has and may use that way (asked for as the
//    interpreter asks, through its page cache and on a miss the memory
//    manager, but without raising a fault), and its inputs are ones it
//    handles. Otherwise it declines, and the guest's own code runs as if the
//    stand-in were not there, with the faults that code would raise.
//  - Having run, it leaves what the routine leaves at the instruction after
//    it: every register (the scratch ones too: callers written in assembly
//    use them), the flags, the Thumb state, guest memory. The one exception
//    is the stack below the stack pointer, where the routine saves registers
//    and a stand-in does not.
//  - It says how many guest instructions it stood in for, so that a thread's
//    time slice and the instruction counters mean what they meant.
namespace eka2l1::arm::standin {
    /// Runs a stand-in for the routine at `pc`. Returns the guest instructions
    /// it stood in for (never 0) with the program counter where the guest goes
    /// on, or 0 with nothing changed.
    using handler = std::uint32_t (*)(ARMul_State *cpu, std::uint32_t pc);

    /// Guest code a stand-in relies on: `length` bytes at `offset` from the
    /// routine's first instruction, with this hash (hash_bytes).
    struct stretch {
        std::int32_t offset;
        std::uint32_t length;
        std::uint64_t hash;
    };

    /// A word of the guest's code that must hold an address inside that code:
    /// the word at `offset` from the routine's first instruction is the
    /// address of `target` from it. For what the loader relocates, a jump
    /// table for instance, which no hash can cover.
    struct link {
        std::int32_t offset;
        std::int32_t target;
    };

    inline constexpr std::size_t MAX_STRETCHES = 8;
    inline constexpr std::size_t MAX_LINKS = 2;

    struct routine {
        /// For people: the diagnostics and the tests show it.
        const char *name;

        /// Where the firmware has the routine, or 0 for code that is loaded
        /// wherever there is room (found by `first_word`, then the hashes).
        std::uint32_t address;

        /// The first four bytes of the routine, for routines without an address.
        std::uint32_t first_word;

        bool thumb;
        handler run;

        /// The first stretch starts at offset 0; a length of 0 ends the list.
        stretch code[MAX_STRETCHES];

        /// An offset of 0 ends the list.
        link links[MAX_LINKS];

        /// A routine so short that the recompiler's code for it is quicker
        /// than a call of its stand-in from that code (the call is some
        /// fifteen nanoseconds; the routine a dozen or two instructions):
        /// compiled code runs the routine itself, and the stand-in is the
        /// interpreter's alone (wasmjit::settings::short_standins).
        bool short_one = false;

        /// A routine the recompiler has written out as code of its own, which
        /// it puts in place of the call (WRITTEN_OUT_*, or 0 for none): for
        /// one that is called so often that the call itself is what is left.
        std::uint8_t written_out = 0;
    };

    /// routine::written_out. The ARM runtime's signed division is a divide
    /// instruction and what the routine leaves beside the quotient.
    enum : std::uint8_t {
        WRITTEN_OUT_ARM_DIVISION = 1,
        WRITTEN_OUT_ARM_UDIVISION = 2 // its unsigned entry
    };

    /// A count that the thread that runs the guest adds to and others read
    /// now and then (the diagnostics): a plain word, which a reader may see a
    /// count behind. Not a std::atomic: its store is a locked instruction in
    /// a WebAssembly build with threads, and two of them a call were a fair
    /// part of what a stand-in for a short routine costs.
    struct tally {
        std::uint64_t value = 0;

        std::uint64_t load(std::memory_order = std::memory_order_relaxed) const {
            return value;
        }

        void store(const std::uint64_t to, std::memory_order = std::memory_order_relaxed) {
            value = to;
        }

        std::uint64_t fetch_add(const std::uint64_t by, std::memory_order = std::memory_order_relaxed) {
            const std::uint64_t was = value;
            value = was + by;
            return was;
        }
    };

    struct counters {
        /// Blocks translated that start with the routine.
        tally found{};

        /// Calls the stand-in did, calls it left to the guest's code, and the
        /// guest instructions the calls it did stood in for.
        tally calls{};
        tally declined{};
        tally instructions{};
    };

    std::size_t count();
    const routine &routine_at(std::size_t index);
    counters &counters_at(std::size_t index);

    /// For code that stands in for a routine without calling run(): the byte
    /// that is not zero while the stand-ins are switched on, and whether a
    /// hook lies in the code the routine's stand-in replaces (run() declines
    /// then).
    const void *switch_byte();
    bool hooked(int index, const ARMul_State *cpu, std::uint32_t pc);

    /// The switch for all of them. Off, a call costs one test and the guest's
    /// code runs. It can be flipped at any time from any thread.
    bool enabled();
    void set_enabled(bool on);

    /// The index of the stand-in for the code at `pc` in the address space the
    /// core is in, or -1. Reads guest memory, raises nothing.
    int find(ARMul_State *cpu, std::uint32_t pc);

    /// Whether `addr` is in the code stand-in `index` relies on when its
    /// routine is at `pc`. A debug hook there would never be reached, so the
    /// interpreter leaves a routine with a hook in it to its own code.
    bool covers(int index, std::uint32_t pc, std::uint32_t addr);

    /// What the interpreter's synthetic instruction calls: see `handler`.
    std::uint32_t run(int index, ARMul_State *cpu, std::uint32_t pc);

    /// FNV-1a, 64 bits.
    std::uint64_t hash_bytes(const std::uint8_t *bytes, std::size_t length);

#if defined(EKA2L1_DYNCOM_DIFFTEST)
    /// For the recompiler's differential test, which has no firmware to find
    /// a routine of the table in: one more routine, the test's own (its
    /// index is count()), or none again with null. It is looked for by its
    /// address.
    void set_test_routine(const routine *made_up);
#endif
}
