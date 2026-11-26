// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <control/api.h>

namespace eka2l1::web {
    // Multiplayer: the guest's Bluetooth runs over frames that the page
    // carries between players (services/bluetooth/protocols/web). This is the
    // page's side of that boundary; the exports are in net.cpp.

    /// Give the Bluetooth link its way out to the page. Call once at startup.
    /// `notify` is how the page is told of an event (main.cpp's notify_page):
    /// "net-choice" says that a game's request to choose a device began to
    /// wait for the player, or stopped waiting.
    void net_setup(void (*notify)(const char *event));

    /// Answers GET /v1/net, the state of the link and of the guest's Bluetooth
    /// stack, GET /v1/net/trace, the guest's last socket calls, and GET,
    /// PATCH and POST /v1/net/choice, the device a game asks the player to choose. Returns
    /// false for every other request.
    bool net_route(const control::request &req, control::response &res);
}
