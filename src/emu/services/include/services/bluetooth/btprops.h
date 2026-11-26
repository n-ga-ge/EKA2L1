/*
 * Copyright (c) 2026 EKA2L1 Team
 *
 * This file is part of EKA2L1 project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#pragma once

namespace eka2l1 {
    class kernel_system;
}

namespace eka2l1::epoc::bt {
    /**
     * @brief Define the publish-and-subscribe keys of the phone's Bluetooth stack (EKA2).
     *
     * From Symbian OS 9 the stack publishes what the radio does (scanning,
     * limited discoverable, class of device, ...) as properties, and takes
     * requests the same way: a program sets a "set" key and the stack answers
     * by changing the "get" key. The stack defines them when it starts; here
     * no such program runs, so a game's request met a key that did not exist
     * and failed with KErrNotFound (ONE for N-Gage 2.0 makes the phone limited
     * discoverable before it hosts, and gave up hosting without a word).
     *
     * There is no radio to configure: a request is granted at once by copying
     * it to the key that reports the state.
     *
     * Defined: scanning, limited discoverable, class of device and paired-only
     * mode (state and request), and the two counters below. Not provided: the
     * count of physical links and the connecting status stay 0 whatever the
     * sockets do, and the keys of the local address, the device name and the
     * registry are not defined at all (a read fails with KErrNotFound, as
     * every key here did before). No game was seen to use those.
     */
    void define_stack_properties(kernel_system *kern);
}
