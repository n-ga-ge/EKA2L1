// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace eka2l1 {
    class system;
}

namespace eka2l1::web {
    // Reset Generation: keep the start (its Game and first snapshot) of every
    // battle the game plays alone in C:\private\2000AFC4\online\captures.bin,
    // for the page to start online battles from (resgen.cpp).
    void install_resgen_capture(system *sys);
}
