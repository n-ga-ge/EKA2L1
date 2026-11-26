// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <services/bluetooth/protocols/web/midman_web.h>

#include <config/config.h>

#include <mutex>

namespace eka2l1::epoc::bt {
    // A default configuration has discovery off. The real one is not passed
    // on: its discovery mode can be changed through the control API, and any
    // other mode would have the base open sockets a browser does not have.
    midman_web::midman_web()
        : midman_inet(config::state())
        , stack_(std::make_shared<web::stack>(local_device_address())) {
    }

    midman_web::~midman_web() {
        stack_->shutdown();
    }

    int midman_web::disconnect_acl(const device_address &addr, const std::uint8_t) {
        // Called by a guest socket, on the Symbian OS thread with the kernel
        // lock held, like the calls of an endpoint. The reason is the guest's
        // word to the other phone's controller, which no game is told.
        const std::lock_guard<std::mutex> guard(stack_->lock());
        return stack_->disconnect_link(addr);
    }
}
