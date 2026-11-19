// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <control/api.h>

namespace eka2l1::web {
    // The slowdown switch: a test instrument that makes the emulator behave
    // as on a processor several times slower (common/webdiag/slow.h has what
    // it does and to which threads). Off unless a test switches it on.
    //
    //   GET /v1/web/slow     the switch and what it has added so far
    //   PATCH /v1/web/slow   { "factor": 4 }, optionally with
    //                        "threads": { "emulation": true, "graphics": true,
    //                        "audio": true } to stretch only some of them;
    //                        answers as GET does
    //
    // See slow.cpp for the answer's fields.

    /// Answers the two requests above. Returns false for every other request.
    bool slow_route(const control::request &req, control::response &res);
}
