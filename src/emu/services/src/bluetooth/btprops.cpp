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

#include <services/bluetooth/btprops.h>

#include <kernel/kernel.h>
#include <kernel/property.h>

#include <cstdint>

namespace eka2l1::epoc::bt {
    namespace {
        // bt_subscribe.h. The keys live in the system category; the requests
        // have a second home in a category of their own, which later programs use.
        constexpr std::uint32_t SYSTEM_CATEGORY = 0x101F75B6;
        constexpr std::uint32_t KEY_BASE = 0x10203637;
        constexpr std::uint32_t CONTROL_CATEGORY = KEY_BASE + 11;

        enum : std::uint32_t {
            key_phy_count = KEY_BASE + 1,
            key_connecting_status = KEY_BASE + 2,
            key_get_scanning_status = KEY_BASE + 3,
            key_set_scanning_status = KEY_BASE + 4,
            key_get_limited_discoverable = KEY_BASE + 5,
            key_set_limited_discoverable = KEY_BASE + 6,
            key_get_device_class = KEY_BASE + 7,
            key_set_device_class = KEY_BASE + 8,
            key_get_accept_paired_only = KEY_BASE + 16,
            key_set_accept_paired_only = KEY_BASE + 17
        };

        // THCIScanEnable: the phone answers inquiries and takes connections.
        constexpr int INQUIRY_AND_PAGE_SCAN = 3;
        // Major service class telephony, major device class phone, minor class smart phone.
        constexpr int DEVICE_CLASS_SMART_PHONE = 0x40020C;

        /// The property, defined now or before; `fresh` says which.
        property_ptr define_int(kernel_system *kern, const std::uint32_t category, const std::uint32_t key, const int value,
            bool *fresh = nullptr) {
            property_ptr prop = kern->get_prop(category, key);

            if (!prop) {
                prop = kern->create<service::property>();
                if (!prop) {
                    return nullptr;
                }

                prop->first = category;
                prop->second = key;
            }

            const bool define = !prop->is_defined();
            if (define) {
                prop->define(service::property_type::int_data, 0);
                prop->set_int(value);
            }

            if (fresh) {
                *fresh = define;
            }

            return prop;
        }

        void grant(void *userdata, service::property *request) {
            reinterpret_cast<service::property *>(userdata)->set_int(request->get_int());
        }

        void define_request(kernel_system *kern, const std::uint32_t get_key, const std::uint32_t set_key, const int value) {
            property_ptr state = define_int(kern, SYSTEM_CATEGORY, get_key, value);
            if (!state) {
                return;
            }

            for (const std::uint32_t category : { SYSTEM_CATEGORY, CONTROL_CATEGORY }) {
                bool fresh = false;
                property_ptr request = define_int(kern, category, set_key, value, &fresh);

                // A request that was there already has its callback (the server
                // is made again when the system restarts). Properties are kernel
                // objects and outlive this call, so the state's address stays
                // good for the callback.
                if (request && fresh) {
                    request->add_data_change_callback(state, grant);
                }
            }
        }
    }

    void define_stack_properties(kernel_system *kern) {
        define_int(kern, SYSTEM_CATEGORY, key_phy_count, 0);
        define_int(kern, SYSTEM_CATEGORY, key_connecting_status, 0);

        define_request(kern, key_get_scanning_status, key_set_scanning_status, INQUIRY_AND_PAGE_SCAN);
        define_request(kern, key_get_limited_discoverable, key_set_limited_discoverable, 0);
        define_request(kern, key_get_device_class, key_set_device_class, DEVICE_CLASS_SMART_PHONE);
        define_request(kern, key_get_accept_paired_only, key_set_accept_paired_only, 0);
    }
}
