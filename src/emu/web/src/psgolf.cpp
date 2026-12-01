// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Pro Series Golf (N-Gage 2.0): its heap fix, as a hook of the enhancement
// engine on Open C's free() (libc.dll export 98 in the 5320's ROM).
//
// Each time a golfer comes up the game prints ctime()'s text and then free()s
// it. Open C's ctime() returns one buffer per thread, made on the heap once
// and reused, so the second golfer frees it a second time (panic USER 44).
// free() is handed a null pointer when it is called from that place in the
// game (code linked at 0x69088, after the call). The other builds do this
// with a breakpoint in free() (scripting/src/builtin_patches.cpp), which
// writes into libc's code; the game's copy protection checks code, and its
// rights check still refused the course files now and then, so the web build
// leaves libc as it is.
//
// The copy protection itself: in some starts (one in three on a fast
// laptop, more on a slow one or under load) its rights check refuses the
// game's protected files, and does so for the rest of that start: the game
// then crashes reading a file it got empty (ui.bnd, a course). The check's
// result is in r0 at code offset 0x2B404 of psgolf.exe, -1000007 when it
// refused. A hook there (it writes nothing into the code) tells the page,
// which starts the game again (event `app-refused`, shell/app.js).

#include <web/psgolf.h>

#include <cpu/arm_interface.h>
#include <enhance/enhance.h>
#include <kernel/codeseg.h>
#include <kernel/process.h>

namespace eka2l1::web {
    namespace {
        constexpr std::uint32_t PSGOLF_UID = 0x2000AFBA;
        constexpr address FREE_CTIME_RETURN = 0x69088; // linked address after the call to free()
        constexpr std::uint32_t LIBC_FREE = 98;
        constexpr std::uint32_t RIGHTS_CHECKED = 0x2B404;
        constexpr std::int32_t REFUSED = -1000007;

        void (*notify_page)(const char *event) = nullptr;
        std::uint64_t told = 0; // the start (its process) the page was told of
    }

    void psgolf_setup(void (*notify)(const char *event)) {
        notify_page = notify;
    }

    void install_psgolf_fix(system *sys) {
        enhance::add_native_export_hook(sys, "libc.dll", LIBC_FREE, [](kernel::process *pr, arm::core *cpu) {
            if (!pr || pr->get_uid() != PSGOLF_UID) {
                return;
            }
            codeseg_ptr seg = pr->get_codeseg();
            if (!seg) {
                return;
            }
            const address back = seg->get_code_run_addr(pr) + (FREE_CTIME_RETURN - seg->get_code_base());
            if ((cpu->get_reg(14) & ~1u) == back) {
                cpu->set_reg(0, 0);
            }
        });

        enhance::add_native_hook(sys, "psgolf.exe", 0, RIGHTS_CHECKED, [](kernel::process *pr, arm::core *cpu) {
            if (!pr || pr->get_uid() != PSGOLF_UID || static_cast<std::int32_t>(cpu->get_reg(0)) != REFUSED || told == pr->unique_id()) {
                return;
            }
            told = pr->unique_id();
            if (notify_page) {
                notify_page("app-refused");
            }
        });
    }
}
