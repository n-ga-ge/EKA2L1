// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace eka2l1 {
    class system;
}

namespace eka2l1::web {
    // Pro Series Golf: its double free of ctime()'s buffer, kept from happening
    // without writing into libc's code (psgolf.cpp).
    void install_psgolf_fix(system *sys);

    // How the page is told that the game's copy protection refused its files
    // in this start (event "app-refused"; main.cpp's notify_page).
    void psgolf_setup(void (*notify)(const char *event));
}
