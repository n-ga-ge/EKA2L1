// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Where the guest was when it faulted or ended a thread, for the web build:
// no debugger can be attached to a page, so the log is all there is to go by.
//
//   log_guest_stack   the words above a stack pointer, sixteen to a line (the
//                     page's console and the tests cut long lines); the
//                     callers' return addresses are among them
//   trace_exit_call   "Kill of thread X with reason R by thread Y at pc ...
//                     lr ...", with the stack words, at trace level: shown
//                     with ?log=*:warn%20Kernel:trace
//
// docs/emulator-port.md in the arcade repository, "Smaller things", says how
// a game's quit was traced with them.

#pragma once

#include <common/log.h>
#include <common/platform.h>
#include <cpu/arm_interface.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/thread.h>

#include <string>

#if EKA2L1_PLATFORM(WEB)
namespace eka2l1::kernel {
    inline void log_guest_stack(kernel::process *pr, const address sp, const std::uint32_t count, const bool as_error) {
        if (!pr || !log::filterings || !log::filterings->is_passed(KERNEL, as_error ? spdlog::level::err : spdlog::level::trace)) {
            return;
        }

        std::string words;
        address at = sp & ~3u;
        address line_start = at;

        const auto emit = [&]() {
            if (as_error) {
                LOG_ERROR(KERNEL, "  stack 0x{:X}:{}", line_start, words);
            } else {
                LOG_TRACE(KERNEL, "  stack 0x{:X}:{}", line_start, words);
            }
            words.clear();
        };

        for (std::uint32_t i = 0; i < count; i++, at += 4) {
            const std::uint32_t *word = reinterpret_cast<const std::uint32_t *>(pr->get_ptr_on_addr_space(at));
            if (!word) {
                break;
            }
            words += fmt::format(" {:08X}", *word);
            if ((i % 16) == 15) {
                emit();
                line_start = at + 4;
            }
        }

        if (!words.empty()) {
            emit();
        }
    }

    inline void trace_exit_call(kernel_system *kern, const char *what, const std::string &target, const std::int32_t reason) {
        if (!log::filterings || !log::filterings->is_passed(KERNEL, spdlog::level::trace)) {
            return;
        }

        arm::core *core = kern->get_cpu();
        kernel::thread *by = kern->crr_thread();
        LOG_TRACE(KERNEL, "{} {} with reason {} by thread {} at pc 0x{:X} lr 0x{:X} sp 0x{:X}", what, target, reason,
            by ? by->name() : "?", core->get_pc(), core->get_lr(), core->get_sp());
        log_guest_stack(kern->crr_process(), core->get_sp(), 64, false);
    }
}
#endif
