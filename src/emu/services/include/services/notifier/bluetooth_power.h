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

#include <services/notifier/plugin.h>

namespace eka2l1::epoc::notifier {
    /**
     * @brief The phone's "Bluetooth is switched off. Switch on?" question
     *        (KPowerModeSettingNotifierUid).
     *
     * A program starts it before it uses Bluetooth and reads a TBool back: true
     * when Bluetooth is on afterwards, false when the user said no. On a phone
     * the notifier answers true at once when Bluetooth is on already, and after
     * a yes it switches Bluetooth on first. Here there is no dialog and no radio
     * to leave off, so the answer is always true.
     *
     * Without this plugin the request completed with no answer written, and the
     * caller's own false stood: "the user declined".
     *
     * The answer does not touch the phone's PowerMode setting, which lives in the
     * guest's shared data server. A program that asks here and then reads that
     * setting sees what the frontend or the program itself left there.
     */
    class bluetooth_power_plugin : public plugin_base {
    public:
        explicit bluetooth_power_plugin(kernel_system *kern)
            : plugin_base(kern) {
        }

        epoc::uid unique_id() const override {
            return 0x100059E2;
        }

        void handle(epoc::desc8 *request, epoc::des8 *response, epoc::notify_info &complete_info) override;
        void cancel() override;
    };
}
