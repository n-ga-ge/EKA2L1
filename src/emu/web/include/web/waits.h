// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <control/api.h>

namespace eka2l1::web {
    // The frame waits: where the thread that runs the guest waits inside a
    // frame without computing (common/webdiag/waits.h), and the switches
    // that put each cure for such a wait back to what it replaced. A test
    // instrument: nothing in the page sets a switch.
    //
    //   GET /v1/web/waits     the switches and the counters
    //   PATCH /v1/web/waits   { "wake": bool, "late": bool, "readback": bool,
    //                         "spin": bool }, any of them. What the cures
    //                         replaced is wake, late and spin false, readback
    //                         true. Answers as GET does
    //
    // See waits.cpp for the answer's fields.

    /// Answers the two requests above. Returns false for every other request.
    bool waits_route(const control::request &req, control::response &res);
}
