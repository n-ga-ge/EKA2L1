// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <control/api.h>

namespace eka2l1::web {
    // The guest's TCP and UDP sockets run over the page
    // (services/internet/protocols/web). This is the page's side of that
    // boundary; the exports are in inet.cpp.

    /// Give the sockets their way out to the page. Call once at startup.
    void inet_setup();

    /// Answers GET /v1/inet, the guest's sockets and the names it looked up,
    /// and GET /v1/inet/trace, its last socket calls. Returns false for every
    /// other request.
    bool inet_route(const control::request &req, control::response &res);
}
