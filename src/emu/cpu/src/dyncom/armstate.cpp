// Copyright 2015 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <algorithm>
#include <common/bytes.h>
#include <common/log.h>
#include <common/platform.h>

#if EKA2L1_PLATFORM(WEB)
#include <common/webdiag/speed.h>
#include <common/webdiag/spin.h>
#endif

#include <cpu/dyncom/arm_dyncom.h>
#include <cpu/dyncom/armstate.h>
#include <cpu/dyncom/vfp/vfp.h>

ARMul_State::ARMul_State(eka2l1::arm::dyncom_core *core, PrivilegeMode initial_mode)
    : core(core) {
    flush_block_l1_cache();
    Reset();
    ChangePrivilegeMode(initial_mode);
}

void ARMul_State::ChangePrivilegeMode(std::uint32_t new_mode) {
    if (Mode == new_mode)
        return;

    if (new_mode != USERBANK) {
        switch (Mode) {
        case SYSTEM32MODE: // Shares registers with user mode
        case USER32MODE:
            Reg_usr[0] = Reg[13];
            Reg_usr[1] = Reg[14];
            break;
        case IRQ32MODE:
            Reg_irq[0] = Reg[13];
            Reg_irq[1] = Reg[14];
            Spsr[IRQBANK] = Spsr_copy;
            break;
        case SVC32MODE:
            Reg_svc[0] = Reg[13];
            Reg_svc[1] = Reg[14];
            Spsr[SVCBANK] = Spsr_copy;
            break;
        case ABORT32MODE:
            Reg_abort[0] = Reg[13];
            Reg_abort[1] = Reg[14];
            Spsr[ABORTBANK] = Spsr_copy;
            break;
        case UNDEF32MODE:
            Reg_undef[0] = Reg[13];
            Reg_undef[1] = Reg[14];
            Spsr[UNDEFBANK] = Spsr_copy;
            break;
        case FIQ32MODE:
            std::copy(Reg.begin() + 8, Reg.end() - 1, Reg_firq.begin());
            Spsr[FIQBANK] = Spsr_copy;
            break;
        }

        switch (new_mode) {
        case USER32MODE:
            Reg[13] = Reg_usr[0];
            Reg[14] = Reg_usr[1];
            Bank = USERBANK;
            break;
        case IRQ32MODE:
            Reg[13] = Reg_irq[0];
            Reg[14] = Reg_irq[1];
            Spsr_copy = Spsr[IRQBANK];
            Bank = IRQBANK;
            break;
        case SVC32MODE:
            Reg[13] = Reg_svc[0];
            Reg[14] = Reg_svc[1];
            Spsr_copy = Spsr[SVCBANK];
            Bank = SVCBANK;
            break;
        case ABORT32MODE:
            Reg[13] = Reg_abort[0];
            Reg[14] = Reg_abort[1];
            Spsr_copy = Spsr[ABORTBANK];
            Bank = ABORTBANK;
            break;
        case UNDEF32MODE:
            Reg[13] = Reg_undef[0];
            Reg[14] = Reg_undef[1];
            Spsr_copy = Spsr[UNDEFBANK];
            Bank = UNDEFBANK;
            break;
        case FIQ32MODE:
            std::copy(Reg_firq.begin(), Reg_firq.end(), Reg.begin() + 8);
            Spsr_copy = Spsr[FIQBANK];
            Bank = FIQBANK;
            break;
        case SYSTEM32MODE: // Shares registers with user mode.
            Reg[13] = Reg_usr[0];
            Reg[14] = Reg_usr[1];
            Bank = SYSTEMBANK;
            break;
        }

        // Set the mode bits in the APSR
        Cpsr = (Cpsr & ~Mode) | new_mode;
        Mode = new_mode;
    }
}

// Performs a reset
void ARMul_State::Reset() {
    VFPInit(this);

    // Set stack pointer to the top of the stack
    Reg[13] = 0x10000000;
    Reg[15] = 0;

    Cpsr = INTBITS | SVC32MODE;
    Mode = SVC32MODE;
    Bank = SVCBANK;

    ResetMPCoreCP15Registers();

    NresetSig = HIGH;
    NfiqSig = HIGH;
    NirqSig = HIGH;
    NtransSig = (Mode & 3) ? HIGH : LOW;
    abortSig = LOW;

    NumInstrs = 0;
    Emulate = RUN;
}

// Resets certain MPCore CP15 values to their ARM-defined reset values.
void ARMul_State::ResetMPCoreCP15Registers() {
    // c0
    CP15[CP15_MAIN_ID] = 0x410FB024;
    CP15[CP15_TLB_TYPE] = 0x00000800;
    CP15[CP15_PROCESSOR_FEATURE_0] = 0x00000111;
    CP15[CP15_PROCESSOR_FEATURE_1] = 0x00000001;
    CP15[CP15_DEBUG_FEATURE_0] = 0x00000002;
    CP15[CP15_MEMORY_MODEL_FEATURE_0] = 0x01100103;
    CP15[CP15_MEMORY_MODEL_FEATURE_1] = 0x10020302;
    CP15[CP15_MEMORY_MODEL_FEATURE_2] = 0x01222000;
    CP15[CP15_MEMORY_MODEL_FEATURE_3] = 0x00000000;
    CP15[CP15_ISA_FEATURE_0] = 0x00100011;
    CP15[CP15_ISA_FEATURE_1] = 0x12002111;
    CP15[CP15_ISA_FEATURE_2] = 0x11221011;
    CP15[CP15_ISA_FEATURE_3] = 0x01102131;
    CP15[CP15_ISA_FEATURE_4] = 0x00000141;

    // c1
    CP15[CP15_CONTROL] = 0x00054078;
    CP15[CP15_AUXILIARY_CONTROL] = 0x0000000F;
    CP15[CP15_COPROCESSOR_ACCESS_CONTROL] = 0x00000000;

    // c2
    CP15[CP15_TRANSLATION_BASE_TABLE_0] = 0x00000000;
    CP15[CP15_TRANSLATION_BASE_TABLE_1] = 0x00000000;
    CP15[CP15_TRANSLATION_BASE_CONTROL] = 0x00000000;

    // c3
    CP15[CP15_DOMAIN_ACCESS_CONTROL] = 0x00000000;

    // c7
    CP15[CP15_PHYS_ADDRESS] = 0x00000000;

    // c9
    CP15[CP15_DATA_CACHE_LOCKDOWN] = 0xFFFFFFF0;

    // c10
    CP15[CP15_TLB_LOCKDOWN] = 0x00000000;
    CP15[CP15_PRIMARY_REGION_REMAP] = 0x00098AA4;
    CP15[CP15_NORMAL_REGION_REMAP] = 0x44E048E0;

    // c13
    CP15[CP15_PID] = 0x00000000;
    CP15[CP15_CONTEXT_ID] = 0x00000000;
    CP15[CP15_THREAD_UPRW] = 0x00000000;
    CP15[CP15_THREAD_URO] = 0x00000000;
    CP15[CP15_THREAD_PRW] = 0x00000000;

    // c15
    CP15[CP15_PERFORMANCE_MONITOR_CONTROL] = 0x00000000;
    CP15[CP15_MAIN_TLB_LOCKDOWN_VIRT_ADDRESS] = 0x00000000;
    CP15[CP15_MAIN_TLB_LOCKDOWN_PHYS_ADDRESS] = 0x00000000;
    CP15[CP15_MAIN_TLB_LOCKDOWN_ATTRIBUTE] = 0x00000000;
    CP15[CP15_TLB_DEBUG_CONTROL] = 0x00000000;
}

void ARMul_State::RaiseException(const int type, const std::uint32_t data) {
#if EKA2L1_PLATFORM(WEB)
    const eka2l1::webdiag::speed_call_scope timed;
    // No loop that only waits on the clock comes here (webdiag/spin.h).
    if (eka2l1::webdiag::spin.other_call(eka2l1::webdiag::SPIN_LEFT_BY_EXCEPTION | (static_cast<std::uint32_t>(type) & 0xFFFF))) {
        core->stop();
    }
#endif
    core->exception_handler(static_cast<eka2l1::arm::exception_type>(type), data);
}

void ARMul_State::RaiseHook(const std::uint32_t addr) {
    if (core->hook_handler) {
#if EKA2L1_PLATFORM(WEB)
        // Timed by sample, as system calls are: a hook on a function that
        // draws a triangle is hit tens of thousands of times a second, and
        // two readings of the clock cost more than most hooks do. The kinds
        // are told apart by the hooked address, in a table of their own.
        const eka2l1::webdiag::speed_system_call_scope timed(addr, eka2l1::webdiag::speed_hooks);
        // Nor here: a hook may do anything.
        if (eka2l1::webdiag::spin.other_call(eka2l1::webdiag::SPIN_LEFT_BY_HOOK)) {
            core->stop();
        }
#endif
        core->hook_handler(addr);
    }
}

void ARMul_State::RaiseSystemCall(std::uint32_t val) {
#if EKA2L1_PLATFORM(WEB)
    const eka2l1::webdiag::speed_system_call_scope timed(val);
#endif
    core->system_call_handler(val);
}

// While the stores are watched (armstate.h) every access comes here, the
// cache the inline accessors look into being empty. An access the real cache
// serves is made as the inline accessor makes it, so that a watched run reads
// and writes exactly what an unwatched one does; one it does not serve goes
// the slow way, as it always did.
#define SERVE_WATCHED_READ(type)                                                             \
    if (store_watch) {                                                                       \
        if (const type *ptr = reinterpret_cast<const type *>(core->mem_cache()->lookup(address))) { \
            return *ptr;                                                                     \
        }                                                                                    \
    }

std::uint8_t ARMul_State::ReadMemory8Slow(std::uint32_t address) const {
    SERVE_WATCHED_READ(std::uint8_t)
    std::uint8_t value = 0;
    bool result = core->read_8bit(address, &value);

    if (!result) {
        if (core->exception_handler(eka2l1::arm::exception_type_access_violation_read, address)) {
            result = core->read_8bit(address, &value);
        }
    }

    if (!result) {
        LOG_ERROR(eka2l1::CPU_DYNCOM, "Failure reading 8bit value at 0x{:X}", address);
    }

    return value;
}

std::uint16_t ARMul_State::ReadMemory16Slow(std::uint32_t address) const {
    SERVE_WATCHED_READ(std::uint16_t)
    std::uint16_t value = 0;
    bool result = core->read_16bit(address, &value);

    if (!result) {
        if (core->exception_handler(eka2l1::arm::exception_type_access_violation_read, address)) {
            result = core->read_16bit(address, &value);
        }
    }

    if (!result) {
        LOG_ERROR(eka2l1::CPU_DYNCOM, "Failure reading 16bit value at 0x{:X}", address);
    }

    if (InBigEndianMode())
        value = eka2l1::common::byte_swap(value);

    return value;
}

std::uint32_t ARMul_State::ReadMemory32Slow(std::uint32_t address) const {
    SERVE_WATCHED_READ(std::uint32_t)
    std::uint32_t value = 0;
    bool result = core->read_32bit(address, &value);

    if (!result) {
        if (core->exception_handler(eka2l1::arm::exception_type_access_violation_read, address)) {
            result = core->read_32bit(address, &value);
        }
    }

    if (!result) {
        LOG_ERROR(eka2l1::CPU_DYNCOM, "Failure reading 32bit value at 0x{:X}", address);
    }

    if (InBigEndianMode())
        value = eka2l1::common::byte_swap(value);

    return value;
}

std::uint32_t ARMul_State::ReadCode(std::uint32_t address) const {
    // Instruction fetch can use the same direct-mapped TLB as data reads: a code
    // page that is already cached (its host pointer was resolved on a prior fetch
    // or data read) skips the page-directory walk. SMC invalidates the entry via
    // make_dirty just like data, so this stays consistent.
    eka2l1::arm::r12l1::tlb *cache = core->mem_cache();
    if (std::uint32_t *ptr = reinterpret_cast<std::uint32_t *>(cache->lookup(address))) {
        return *ptr;
    }

    std::uint32_t value = 0;
    bool result = core->read_code(address, &value);

    if (!result) {
        if (core->exception_handler(eka2l1::arm::exception_type_access_violation_read, address)) {
            result = core->read_code(address, &value);
        }
    }

    if (!result) {
        LOG_ERROR(eka2l1::CPU_DYNCOM, "Failure reading 32bit CODE value at 0x{:X}", address);
    }

    return value;
}

std::uint64_t ARMul_State::ReadMemory64Slow(std::uint32_t address) const {
    SERVE_WATCHED_READ(std::uint64_t)
    std::uint64_t value = 0;
    bool result = core->read_64bit(address, &value);

    if (!result) {
        if (core->exception_handler(eka2l1::arm::exception_type_access_violation_read, address)) {
            result = core->read_64bit(address, &value);
        }
    }

    if (!result) {
        LOG_ERROR(eka2l1::CPU_DYNCOM, "Failure reading 64bit value at 0x{:X}", address);
    }

    if (InBigEndianMode())
        value = eka2l1::common::byte_swap(value);

    return value;
}

// What a word of memory holds. When the cache does not have its page the
// memory system is asked, which puts the page into the cache; the place in
// the cache is then put back as it was. A watched run must leave the cache as
// an unwatched one does, or a later access could go another way: a store to
// a page that may only be read is refused when the cache does not have the
// page, and made when it does. (Compiled code has a page table of its own,
// so the stack of a loop that always ran compiled is often not in the cache.)
bool ARMul_State::PeekWord(const std::uint32_t address, std::uint32_t &value) const {
    eka2l1::arm::r12l1::tlb *cache = core->mem_cache();
    if (const std::uint32_t *ptr = reinterpret_cast<const std::uint32_t *>(cache->lookup(address))) {
        value = *ptr;
        return true;
    }

    eka2l1::arm::r12l1::tlb_entry &place = cache->entries[(address >> cache->page_bits) & eka2l1::arm::r12l1::TLB_ENTRY_MASK];
    const eka2l1::arm::r12l1::tlb_entry before = place;
    const bool read = core->read_32bit(address, &value);
    place = before;
    return read;
}

// The store watch (armstate.h): the words a store touches are kept as they
// are before it, once each.
void ARMul_State::NoteWatchedStore(const std::uint32_t address, const std::uint32_t size) {
    // A store that runs over the end of a page goes on in the host's next
    // bytes when the cache serves it, which need not be the guest's next
    // page: where it lands is not known here.
    const std::uint32_t page_mask = static_cast<std::uint32_t>(core->mem_cache()->page_mask);
    if ((address & page_mask) + size > page_mask + 1) {
        store_watch_lost = true;
        return;
    }

    const std::uint64_t end = static_cast<std::uint64_t>(address) + size;
    for (std::uint64_t at = address & ~3U; at < end; at += 4) {
        const std::uint32_t word = static_cast<std::uint32_t>(at);
        std::uint32_t slot = (word >> 2) & (WATCHED_WORDS - 1);
        bool known = false;
        while (store_watch_words[slot].kept) {
            if (store_watch_words[slot].address == word) {
                known = true;
                break;
            }
            slot = (slot + 1) & (WATCHED_WORDS - 1);
        }
        if (known) {
            continue;
        }

        std::uint32_t was = 0;
        // Half full is full: the search above must find a free place soon.
        if ((store_watch_count >= WATCHED_WORDS / 2) || !PeekWord(word, was)) {
            store_watch_lost = true;
            return;
        }
        store_watch_words[slot].address = word;
        store_watch_words[slot].was = was;
        store_watch_words[slot].kept = true;
        store_watch_used[store_watch_count++] = static_cast<std::uint16_t>(slot);
    }
}

bool ARMul_State::WatchedStoresChanged(std::uint32_t *first) const {
    if (store_watch_lost) {
        return true;
    }
    for (std::uint32_t i = 0; i < store_watch_count; i++) {
        const watched_word &word = store_watch_words[store_watch_used[i]];
        std::uint32_t now = 0;
        if (!PeekWord(word.address, now) || (now != word.was)) {
            if (first) {
                first[0] = word.address;
                first[1] = word.was;
                first[2] = now;
            }
            return true;
        }
    }
    return false;
}

void ARMul_State::ForgetWatchedStores() {
    for (std::uint32_t i = 0; i < store_watch_count; i++) {
        store_watch_words[store_watch_used[i]].kept = false;
    }
    store_watch_count = 0;
    store_watch_lost = false;
}

// A watched store: noted, and made as the inline accessor makes it when the
// real cache serves it (see SERVE_WATCHED_READ).
#define NOTE_WATCHED_STORE(bits)                                                                      \
    if (store_watch) {                                                                                \
        NoteWatchedStore(address, (bits) / 8);                                                        \
        if (std::uint##bits##_t *ptr = reinterpret_cast<std::uint##bits##_t *>(core->mem_cache()->lookup(address))) { \
            *ptr = data;                                                                              \
            return;                                                                                   \
        }                                                                                             \
    }

void ARMul_State::WriteMemory8Slow(std::uint32_t address, std::uint8_t data) {
    NOTE_WATCHED_STORE(8)
    bool result = core->write_8bit(address, &data);

    if (!result) {
        if (core->exception_handler(eka2l1::arm::exception_type_access_violation_write, address)) {
            result = core->write_8bit(address, &data);
        }
    }

    if (!result) {
        LOG_ERROR(eka2l1::CPU_DYNCOM, "Failure writing 8bit value at 0x{:X}", address);
    }
}

void ARMul_State::WriteMemory16Slow(std::uint32_t address, std::uint16_t data) {
    NOTE_WATCHED_STORE(16)
    bool result = core->write_16bit(address, &data);

    if (!result) {
        if (core->exception_handler(eka2l1::arm::exception_type_access_violation_write, address)) {
            result = core->write_16bit(address, &data);
        }
    }

    if (!result) {
        LOG_ERROR(eka2l1::CPU_DYNCOM, "Failure writing 16bit value at 0x{:X}", address);
    }
}

void ARMul_State::WriteMemory32Slow(std::uint32_t address, std::uint32_t data) {
    NOTE_WATCHED_STORE(32)
    bool result = core->write_32bit(address, &data);

    if (!result) {
        if (core->exception_handler(eka2l1::arm::exception_type_access_violation_write, address)) {
            result = core->write_32bit(address, &data);
        }
    }

    if (!result) {
        LOG_ERROR(eka2l1::CPU_DYNCOM, "Failure writing 32bit value at 0x{:X}", address);
    }
}

void ARMul_State::WriteMemory64Slow(std::uint32_t address, std::uint64_t data) {
    NOTE_WATCHED_STORE(64)
    bool result = core->write_64bit(address, &data);

    if (!result) {
        if (core->exception_handler(eka2l1::arm::exception_type_access_violation_write, address)) {
            result = core->write_64bit(address, &data);
        }
    }

    if (!result) {
        LOG_ERROR(eka2l1::CPU_DYNCOM, "Failure writing 64bit value at 0x{:X}", address);
    }
}

eka2l1::arm::exclusive_monitor *ARMul_State::exmonitor() {
    return core->exmonitor();
}

eka2l1::arm::core *ARMul_State::parent() {
    return reinterpret_cast<eka2l1::arm::core *>(core);
}

// Reads from the CP15 registers. Used with implementation of the MRC instruction.
// Note that since the 3DS does not have the hypervisor extensions, these registers
// are not implemented.
std::uint32_t ARMul_State::ReadCP15Register(std::uint32_t crn, std::uint32_t opcode_1, std::uint32_t crm, std::uint32_t opcode_2) const {
    // Unprivileged registers
    if (crn == 13 && opcode_1 == 0 && crm == 0) {
        if (opcode_2 == 2)
            return CP15[CP15_THREAD_UPRW];

        if (opcode_2 == 3)
            return CP15[CP15_THREAD_URO];
    }

    if (InAPrivilegedMode()) {
        if (crn == 0 && opcode_1 == 0) {
            if (crm == 0) {
                if (opcode_2 == 0)
                    return CP15[CP15_MAIN_ID];

                if (opcode_2 == 1)
                    return CP15[CP15_CACHE_TYPE];

                if (opcode_2 == 3)
                    return CP15[CP15_TLB_TYPE];

                if (opcode_2 == 5)
                    return CP15[CP15_CPU_ID];
            } else if (crm == 1) {
                if (opcode_2 == 0)
                    return CP15[CP15_PROCESSOR_FEATURE_0];

                if (opcode_2 == 1)
                    return CP15[CP15_PROCESSOR_FEATURE_1];

                if (opcode_2 == 2)
                    return CP15[CP15_DEBUG_FEATURE_0];

                if (opcode_2 == 4)
                    return CP15[CP15_MEMORY_MODEL_FEATURE_0];

                if (opcode_2 == 5)
                    return CP15[CP15_MEMORY_MODEL_FEATURE_1];

                if (opcode_2 == 6)
                    return CP15[CP15_MEMORY_MODEL_FEATURE_2];

                if (opcode_2 == 7)
                    return CP15[CP15_MEMORY_MODEL_FEATURE_3];
            } else if (crm == 2) {
                if (opcode_2 == 0)
                    return CP15[CP15_ISA_FEATURE_0];

                if (opcode_2 == 1)
                    return CP15[CP15_ISA_FEATURE_1];

                if (opcode_2 == 2)
                    return CP15[CP15_ISA_FEATURE_2];

                if (opcode_2 == 3)
                    return CP15[CP15_ISA_FEATURE_3];

                if (opcode_2 == 4)
                    return CP15[CP15_ISA_FEATURE_4];
            }
        }

        if (crn == 1 && opcode_1 == 0 && crm == 0) {
            if (opcode_2 == 0)
                return CP15[CP15_CONTROL];

            if (opcode_2 == 1)
                return CP15[CP15_AUXILIARY_CONTROL];

            if (opcode_2 == 2)
                return CP15[CP15_COPROCESSOR_ACCESS_CONTROL];
        }

        if (crn == 2 && opcode_1 == 0 && crm == 0) {
            if (opcode_2 == 0)
                return CP15[CP15_TRANSLATION_BASE_TABLE_0];

            if (opcode_2 == 1)
                return CP15[CP15_TRANSLATION_BASE_TABLE_1];

            if (opcode_2 == 2)
                return CP15[CP15_TRANSLATION_BASE_CONTROL];
        }

        if (crn == 3 && opcode_1 == 0 && crm == 0 && opcode_2 == 0)
            return CP15[CP15_DOMAIN_ACCESS_CONTROL];

        if (crn == 5 && opcode_1 == 0 && crm == 0) {
            if (opcode_2 == 0)
                return CP15[CP15_FAULT_STATUS];

            if (opcode_2 == 1)
                return CP15[CP15_INSTR_FAULT_STATUS];
        }

        if (crn == 6 && opcode_1 == 0 && crm == 0) {
            if (opcode_2 == 0)
                return CP15[CP15_FAULT_ADDRESS];

            if (opcode_2 == 1)
                return CP15[CP15_WFAR];
        }

        if (crn == 7 && opcode_1 == 0 && crm == 4 && opcode_2 == 0)
            return CP15[CP15_PHYS_ADDRESS];

        if (crn == 9 && opcode_1 == 0 && crm == 0 && opcode_2 == 0)
            return CP15[CP15_DATA_CACHE_LOCKDOWN];

        if (crn == 10 && opcode_1 == 0) {
            if (crm == 0 && opcode_2 == 0)
                return CP15[CP15_TLB_LOCKDOWN];

            if (crm == 2) {
                if (opcode_2 == 0)
                    return CP15[CP15_PRIMARY_REGION_REMAP];

                if (opcode_2 == 1)
                    return CP15[CP15_NORMAL_REGION_REMAP];
            }
        }

        if (crn == 13 && crm == 0) {
            if (opcode_2 == 0)
                return CP15[CP15_PID];

            if (opcode_2 == 1)
                return CP15[CP15_CONTEXT_ID];

            if (opcode_2 == 4)
                return CP15[CP15_THREAD_PRW];
        }

        if (crn == 15) {
            if (opcode_1 == 0 && crm == 12) {
                if (opcode_2 == 0)
                    return CP15[CP15_PERFORMANCE_MONITOR_CONTROL];

                if (opcode_2 == 1)
                    return CP15[CP15_CYCLE_COUNTER];

                if (opcode_2 == 2)
                    return CP15[CP15_COUNT_0];

                if (opcode_2 == 3)
                    return CP15[CP15_COUNT_1];
            }

            if (opcode_1 == 5 && opcode_2 == 2) {
                if (crm == 5)
                    return CP15[CP15_MAIN_TLB_LOCKDOWN_VIRT_ADDRESS];

                if (crm == 6)
                    return CP15[CP15_MAIN_TLB_LOCKDOWN_PHYS_ADDRESS];

                if (crm == 7)
                    return CP15[CP15_MAIN_TLB_LOCKDOWN_ATTRIBUTE];
            }

            if (opcode_1 == 7 && crm == 1 && opcode_2 == 0)
                return CP15[CP15_TLB_DEBUG_CONTROL];
        }
    }

    LOG_ERROR(eka2l1::CPU_DYNCOM, "MRC CRn={}, CRm={}, OP1={} OP2={} is not implemented. Returning zero.",
        crn, crm, opcode_1, opcode_2);
    return 0;
}

// Write to the CP15 registers. Used with implementation of the MCR instruction.
// Note that since the 3DS does not have the hypervisor extensions, these registers
// are not implemented.
void ARMul_State::WriteCP15Register(std::uint32_t value, std::uint32_t crn, std::uint32_t opcode_1, std::uint32_t crm, std::uint32_t opcode_2) {
    if (InAPrivilegedMode()) {
        if (crn == 1 && opcode_1 == 0 && crm == 0) {
            if (opcode_2 == 0)
                CP15[CP15_CONTROL] = value;
            else if (opcode_2 == 1)
                CP15[CP15_AUXILIARY_CONTROL] = value;
            else if (opcode_2 == 2)
                CP15[CP15_COPROCESSOR_ACCESS_CONTROL] = value;
        } else if (crn == 2 && opcode_1 == 0 && crm == 0) {
            if (opcode_2 == 0)
                CP15[CP15_TRANSLATION_BASE_TABLE_0] = value;
            else if (opcode_2 == 1)
                CP15[CP15_TRANSLATION_BASE_TABLE_1] = value;
            else if (opcode_2 == 2)
                CP15[CP15_TRANSLATION_BASE_CONTROL] = value;
        } else if (crn == 3 && opcode_1 == 0 && crm == 0 && opcode_2 == 0) {
            CP15[CP15_DOMAIN_ACCESS_CONTROL] = value;
        } else if (crn == 5 && opcode_1 == 0 && crm == 0) {
            if (opcode_2 == 0)
                CP15[CP15_FAULT_STATUS] = value;
            else if (opcode_2 == 1)
                CP15[CP15_INSTR_FAULT_STATUS] = value;
        } else if (crn == 6 && opcode_1 == 0 && crm == 0) {
            if (opcode_2 == 0)
                CP15[CP15_FAULT_ADDRESS] = value;
            else if (opcode_2 == 1)
                CP15[CP15_WFAR] = value;
        } else if (crn == 7 && opcode_1 == 0) {
            if (crm == 0 && opcode_2 == 4) {
                CP15[CP15_WAIT_FOR_INTERRUPT] = value;
            } else if (crm == 4 && opcode_2 == 0) {
                LOG_ERROR(eka2l1::CPU_DYNCOM, "Unimplemented virtual to physical address");
            } else if (crm == 5) {
                if (opcode_2 == 0)
                    CP15[CP15_INVALIDATE_INSTR_CACHE] = value;
                else if (opcode_2 == 1)
                    CP15[CP15_INVALIDATE_INSTR_CACHE_USING_MVA] = value;
                else if (opcode_2 == 2)
                    CP15[CP15_INVALIDATE_INSTR_CACHE_USING_INDEX] = value;
                else if (opcode_2 == 6)
                    CP15[CP15_FLUSH_BRANCH_TARGET_CACHE] = value;
                else if (opcode_2 == 7)
                    CP15[CP15_FLUSH_BRANCH_TARGET_CACHE_ENTRY] = value;
            } else if (crm == 6) {
                if (opcode_2 == 0)
                    CP15[CP15_INVALIDATE_DATA_CACHE] = value;
                else if (opcode_2 == 1)
                    CP15[CP15_INVALIDATE_DATA_CACHE_LINE_USING_MVA] = value;
                else if (opcode_2 == 2)
                    CP15[CP15_INVALIDATE_DATA_CACHE_LINE_USING_INDEX] = value;
            } else if (crm == 7 && opcode_2 == 0) {
                CP15[CP15_INVALIDATE_DATA_AND_INSTR_CACHE] = value;
            } else if (crm == 10) {
                if (opcode_2 == 0)
                    CP15[CP15_CLEAN_DATA_CACHE] = value;
                else if (opcode_2 == 1)
                    CP15[CP15_CLEAN_DATA_CACHE_LINE_USING_MVA] = value;
                else if (opcode_2 == 2)
                    CP15[CP15_CLEAN_DATA_CACHE_LINE_USING_INDEX] = value;
            } else if (crm == 14) {
                if (opcode_2 == 0)
                    CP15[CP15_CLEAN_AND_INVALIDATE_DATA_CACHE] = value;
                else if (opcode_2 == 1)
                    CP15[CP15_CLEAN_AND_INVALIDATE_DATA_CACHE_LINE_USING_MVA] = value;
                else if (opcode_2 == 2)
                    CP15[CP15_CLEAN_AND_INVALIDATE_DATA_CACHE_LINE_USING_INDEX] = value;
            }
        } else if (crn == 8 && opcode_1 == 0) {
            if (crm == 5) {
                if (opcode_2 == 0)
                    CP15[CP15_INVALIDATE_ITLB] = value;
                else if (opcode_2 == 1)
                    CP15[CP15_INVALIDATE_ITLB_SINGLE_ENTRY] = value;
                else if (opcode_2 == 2)
                    CP15[CP15_INVALIDATE_ITLB_ENTRY_ON_ASID_MATCH] = value;
                else if (opcode_2 == 3)
                    CP15[CP15_INVALIDATE_ITLB_ENTRY_ON_MVA] = value;
            } else if (crm == 6) {
                if (opcode_2 == 0)
                    CP15[CP15_INVALIDATE_DTLB] = value;
                else if (opcode_2 == 1)
                    CP15[CP15_INVALIDATE_DTLB_SINGLE_ENTRY] = value;
                else if (opcode_2 == 2)
                    CP15[CP15_INVALIDATE_DTLB_ENTRY_ON_ASID_MATCH] = value;
                else if (opcode_2 == 3)
                    CP15[CP15_INVALIDATE_DTLB_ENTRY_ON_MVA] = value;
            } else if (crm == 7) {
                if (opcode_2 == 0)
                    CP15[CP15_INVALIDATE_UTLB] = value;
                else if (opcode_2 == 1)
                    CP15[CP15_INVALIDATE_UTLB_SINGLE_ENTRY] = value;
                else if (opcode_2 == 2)
                    CP15[CP15_INVALIDATE_UTLB_ENTRY_ON_ASID_MATCH] = value;
                else if (opcode_2 == 3)
                    CP15[CP15_INVALIDATE_UTLB_ENTRY_ON_MVA] = value;
            }
        } else if (crn == 9 && opcode_1 == 0 && crm == 0 && opcode_2 == 0) {
            CP15[CP15_DATA_CACHE_LOCKDOWN] = value;
        } else if (crn == 10 && opcode_1 == 0) {
            if (crm == 0 && opcode_2 == 0) {
                CP15[CP15_TLB_LOCKDOWN] = value;
            } else if (crm == 2) {
                if (opcode_2 == 0)
                    CP15[CP15_PRIMARY_REGION_REMAP] = value;
                else if (opcode_2 == 1)
                    CP15[CP15_NORMAL_REGION_REMAP] = value;
            }
        } else if (crn == 13 && opcode_1 == 0 && crm == 0) {
            if (opcode_2 == 0)
                CP15[CP15_PID] = value;
            else if (opcode_2 == 1)
                CP15[CP15_CONTEXT_ID] = value;
            else if (opcode_2 == 3)
                CP15[CP15_THREAD_URO] = value;
            else if (opcode_2 == 4)
                CP15[CP15_THREAD_PRW] = value;
        } else if (crn == 15) {
            if (opcode_1 == 0 && crm == 12) {
                if (opcode_2 == 0)
                    CP15[CP15_PERFORMANCE_MONITOR_CONTROL] = value;
                else if (opcode_2 == 1)
                    CP15[CP15_CYCLE_COUNTER] = value;
                else if (opcode_2 == 2)
                    CP15[CP15_COUNT_0] = value;
                else if (opcode_2 == 3)
                    CP15[CP15_COUNT_1] = value;
            } else if (opcode_1 == 5) {
                if (crm == 4) {
                    if (opcode_2 == 2)
                        CP15[CP15_READ_MAIN_TLB_LOCKDOWN_ENTRY] = value;
                    else if (opcode_2 == 4)
                        CP15[CP15_WRITE_MAIN_TLB_LOCKDOWN_ENTRY] = value;
                } else if (crm == 5 && opcode_2 == 2) {
                    CP15[CP15_MAIN_TLB_LOCKDOWN_VIRT_ADDRESS] = value;
                } else if (crm == 6 && opcode_2 == 2) {
                    CP15[CP15_MAIN_TLB_LOCKDOWN_PHYS_ADDRESS] = value;
                } else if (crm == 7 && opcode_2 == 2) {
                    CP15[CP15_MAIN_TLB_LOCKDOWN_ATTRIBUTE] = value;
                }
            } else if (opcode_1 == 7 && crm == 1 && opcode_2 == 0) {
                CP15[CP15_TLB_DEBUG_CONTROL] = value;
            }
        }
    }

    // Unprivileged registers
    if (crn == 7 && opcode_1 == 0 && crm == 5 && opcode_2 == 4) {
        CP15[CP15_FLUSH_PREFETCH_BUFFER] = value;
    } else if (crn == 7 && opcode_1 == 0 && crm == 10) {
        if (opcode_2 == 4)
            CP15[CP15_DATA_SYNC_BARRIER] = value;
        else if (opcode_2 == 5)
            CP15[CP15_DATA_MEMORY_BARRIER] = value;
    } else if (crn == 13 && opcode_1 == 0 && crm == 0 && opcode_2 == 2) {
        CP15[CP15_THREAD_UPRW] = value;
    }
}
