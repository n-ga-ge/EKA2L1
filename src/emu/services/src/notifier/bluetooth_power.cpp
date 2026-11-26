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

#include <services/notifier/bluetooth_power.h>

#include <kernel/kernel.h>
#include <utils/err.h>

#include <cstdint>

namespace eka2l1::epoc::notifier {
    void bluetooth_power_plugin::handle(epoc::desc8 *, epoc::des8 *response, epoc::notify_info &complete_info) {
        // A caller that only starts the notifier gives no place for the answer.
        if (response) {
            kernel::process *requester = complete_info.requester->owning_process();

            // TPckgBuf<TBool>: Bluetooth is on.
            const std::int32_t on = 1;

            if (!response->is_valid_descriptor() || !response->get_pointer(requester)
                || (response->get_max_length(requester) < sizeof(on))) {
                complete_info.complete(epoc::error_bad_descriptor);
                return;
            }

            response->assign(requester, reinterpret_cast<const std::uint8_t *>(&on), sizeof(on));
        }

        complete_info.complete(epoc::error_none);
    }

    void bluetooth_power_plugin::cancel() {
        // Answered inside handle(): nothing is ever outstanding.
    }
}
