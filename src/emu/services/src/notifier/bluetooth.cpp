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

#include <services/notifier/bluetooth.h>

#include <kernel/kernel.h>
#include <services/bluetooth/btman.h>
#include <services/bluetooth/protocols/btmidman_inet.h>
#include <services/bluetooth/protocols/common.h>

#include <common/log.h>
#include <uvlooper/uvlooper.h>

#include <utils/err.h>

#include <common/platform.h>

#if EKA2L1_PLATFORM(WEB)
#include <services/bluetooth/protocols/web/overall_web.h>
#endif

#include <array>
#include <cstring>

namespace eka2l1::epoc::notifier {
    namespace {
        constexpr std::size_t bt_device_response_size = 544;
        constexpr std::size_t bt_device_name_offset = 8;

        int write_selected_device(kernel_system *kern, epoc::des8 *response,
            epoc::notify_info &complete_info, const epoc::bt::device_address &selected_address,
            std::u16string_view peer_name = u"EKA2L1 peer") {
            std::array<std::uint8_t, bt_device_response_size> result{};
            std::memcpy(result.data(), &selected_address, sizeof(selected_address));

            // What fits the smaller of the two name buffers and this answer.
            peer_name = peer_name.substr(0, 248);
            const std::uint32_t name_info = (static_cast<std::uint32_t>(epoc::buf) << 28)
                | static_cast<std::uint32_t>(peer_name.size());
            // EPOC6 keeps a 256-character name; later ROMs use 248 characters.
            const std::uint32_t name_capacity = kern->get_epoc_version() == epocver::epoc6 ? 256 : 248;
            const std::size_t bt_device_class_offset = bt_device_name_offset + 8 + name_capacity * sizeof(char16_t);
            std::memcpy(result.data() + bt_device_name_offset, &name_info, sizeof(name_info));
            std::memcpy(result.data() + bt_device_name_offset + sizeof(name_info), &name_capacity, sizeof(name_capacity));
            std::memcpy(result.data() + bt_device_name_offset + sizeof(name_info) + sizeof(name_capacity),
                peer_name.data(), peer_name.size() * sizeof(char16_t));

            const std::uint32_t phone_device_class = 0x0200;
            const std::int32_t valid = 1;
            const std::size_t validity_offset = bt_device_class_offset + (kern->is_eka1() ? 4 : 12);
            std::memcpy(result.data() + bt_device_class_offset, &phone_device_class, sizeof(phone_device_class));
            std::memcpy(result.data() + validity_offset, &valid, sizeof(valid));
            std::memcpy(result.data() + validity_offset + sizeof(valid), &valid, sizeof(valid));
            std::memcpy(result.data() + validity_offset + sizeof(valid) * 2, &valid, sizeof(valid));

            kernel::process *requester = complete_info.requester->owning_process();
            return response->assign(requester, result.data(), result.size()) == 0
                ? epoc::error_none : epoc::error_overflow;
        }

#if EKA2L1_PLATFORM(WEB)
        int write_room_member(kernel_system *kern, epoc::des8 *response, epoc::notify_info &complete_info,
            const epoc::bt::web::peer_info &member) {
            // The device's name as its own game set it, which is what a search
            // by this guest would have shown.
            const std::u16string name = epoc::bt::web::name_from_utf8(member.name);
            return write_selected_device(kern, response, complete_info, member.address, name);
        }
#endif
    }

    bluetooth_device_selection_plugin::~bluetooth_device_selection_plugin() {
        cancel();
    }

    void bluetooth_device_selection_plugin::handle(epoc::desc8 *, epoc::des8 *response,
        epoc::notify_info &complete_info) {
        if (!response) {
            complete_info.complete(epoc::error_argument);
            return;
        }

        btman_server *btman = kern_->get_by_name<btman_server>(
            get_btman_server_name_by_epocver(kern_->get_epoc_version()));
        if (!btman || !btman->get_midman() || btman->get_midman()->type() != epoc::bt::MIDMAN_INET_BT) {
            complete_info.complete(epoc::error_not_supported);
            return;
        }

#if EKA2L1_PLATFORM(WEB)
        // The players are the members of the page's room; none of what follows
        // applies. With one other member that is the device. With more the
        // player chooses on the page, and the request waits for that as it
        // waits for the phone's own list of devices.
        {
            const std::shared_ptr<request_state> state = request_state_;

            {
                const std::lock_guard<std::mutex> guard(state->lock);
                if (state->response) {
                    complete_info.complete(epoc::error_in_use);
                    return;
                }
            }

            // The answer comes on another thread, which needs the kernel lock
            // that this one holds: not before the request is kept below.
            const std::uint64_t generation = state->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
            epoc::bt::web::peer_info room_member;

            switch (epoc::bt::web::choose_peer(btman->get_midman(), room_member,
                [state, generation](const epoc::bt::web::peer_info *chosen) { finish_choice(state, generation, chosen); },
                [state, generation]() { return choice_wanted(state, generation); })) {
            case epoc::bt::web::CHOOSE_DONE:
                complete_info.complete(write_room_member(kern_, response, complete_info, room_member));
                break;

            case epoc::bt::web::CHOOSE_ASKED: {
                const std::lock_guard<std::mutex> guard(state->lock);
                state->response = response;
                state->complete_info = complete_info;
                break;
            }

            case epoc::bt::web::CHOOSE_BUSY:
                complete_info.complete(epoc::error_in_use);
                break;

            default:
                complete_info.complete(epoc::error_not_found);
                break;
            }
        }

        return;
#endif

        auto *midman = static_cast<epoc::bt::midman_inet *>(btman->get_midman());

        // Netplay off: no discovery runs, so answer like a search that found nobody.
        if (midman->get_discovery_mode() == epoc::bt::DISCOVERY_MODE_OFF) {
            complete_info.complete(epoc::error_not_found);
            return;
        }

        epoc::bt::device_address selected_address{};
        if (!midman->uses_mdns_discovery() && midman->get_first_friend_device_address(selected_address)) {
            complete_info.complete(write_selected_device(kern_, response, complete_info, selected_address));
            return;
        }

        const std::shared_ptr<request_state> state = request_state_;
        std::lock_guard<std::mutex> guard(state->lock);
        if (state->response) {
            complete_info.complete(epoc::error_in_use);
            return;
        }

        state->midman = midman;
        state->response = response;
        state->complete_info = complete_info;
        state->generation.fetch_add(1, std::memory_order_acq_rel);
        midman->begin_hearing_stranger_call(this);
    }

#if EKA2L1_PLATFORM(WEB)
    bool bluetooth_device_selection_plugin::choice_wanted(const std::shared_ptr<request_state> &state,
        const std::uint64_t generation) {
        // The caller holds the kernel lock.
        const std::lock_guard<std::mutex> guard(state->lock);
        if ((generation != state->generation.load(std::memory_order_acquire)) || !state->response) {
            return false;
        }

        if (!state->kern->wipeout_in_progress() && state->kern->is_thread_alive(state->complete_info.requester)) {
            return true;
        }

        // Whoever asked has ended, and nobody is left to cancel or to answer.
        state->response = nullptr;
        state->complete_info = epoc::notify_info();
        state->generation.fetch_add(1, std::memory_order_acq_rel);

        return false;
    }

    void bluetooth_device_selection_plugin::finish_choice(const std::shared_ptr<request_state> &state,
        const std::uint64_t generation, const epoc::bt::web::peer_info *chosen) {
        // The caller holds the kernel lock.
        const std::lock_guard<std::mutex> guard(state->lock);
        if ((generation != state->generation.load(std::memory_order_acquire)) || !state->response) {
            return;
        }

        epoc::des8 *response = state->response;
        epoc::notify_info complete_info = state->complete_info;

        state->response = nullptr;
        state->complete_info = epoc::notify_info();
        state->generation.fetch_add(1, std::memory_order_acq_rel);

        if (state->kern->wipeout_in_progress() || !state->kern->is_thread_alive(complete_info.requester)) {
            return;
        }

        // Cancel in the phone's list of devices completes the request with KErrCancel.
        complete_info.complete(chosen ? write_room_member(state->kern, response, complete_info, *chosen) : epoc::error_cancel);
    }
#endif

    void bluetooth_device_selection_plugin::cancel() {
        const std::shared_ptr<request_state> state = request_state_;

#if EKA2L1_PLATFORM(WEB)
        {
            // The guest's own cancel, or the end of the guest. The page's list
            // goes away, and a request that waited is cancelled as on a phone.
            epoc::notify_info waiting;
            bool waited = false;

            {
                const std::lock_guard<std::mutex> guard(state->lock);
                state->generation.fetch_add(1, std::memory_order_acq_rel);
                waited = (state->response != nullptr);
                waiting = state->complete_info;
                state->response = nullptr;
                state->complete_info = epoc::notify_info();
            }

            epoc::bt::web::withdraw_choice();

            if (waited && !state->kern->wipeout_in_progress() && state->kern->is_thread_alive(waiting.requester)) {
                waiting.complete(epoc::error_cancel);
            }

            return;
        }
#endif

        epoc::bt::midman_inet *midman = nullptr;
        epoc::notify_info complete_info;
        {
            std::lock_guard<std::mutex> guard(state->lock);
            state->generation.fetch_add(1, std::memory_order_acq_rel);
            midman = state->midman;
            complete_info = state->complete_info;
            state->midman = nullptr;
            state->response = nullptr;
            state->complete_info = epoc::notify_info();
        }

        if (midman) {
            midman->unregister_stranger_call_observer(this);
            complete_info.complete(epoc::error_cancel);
        }
    }

    void bluetooth_device_selection_plugin::on_stranger_call(epoc::socket::saddress &, std::uint32_t) {
        // The peer list is read from the midman once the search ends, so an
        // individual sighting needs no bookkeeping here.
    }

    void bluetooth_device_selection_plugin::on_no_more_strangers() {
        const std::shared_ptr<request_state> state = request_state_;
        const std::uint64_t generation = state->generation.load(std::memory_order_acquire);
        libuv::default_looper->one_shot([state, generation]() {
            if (generation != state->generation.load(std::memory_order_acquire)) {
                return;
            }

            epoc::bt::midman_inet *midman = nullptr;
            {
                std::lock_guard<std::mutex> guard(state->lock);
                midman = state->midman;
            }

            // Hearing no stranger does not mean there is no peer: direct IP takes
            // its peers from the config list and never announces them through the
            // observer, so a silent search there just means the friend's virtual
            // address is not resolved yet. Let the refresh below decide.
            if (!midman) {
                finish_request(state, generation);
                return;
            }

            epoc::bt::device_address selected_address{};
            if (midman->get_first_friend_device_address(selected_address)) {
                finish_request(state, generation);
                return;
            }

            midman->refresh_friend_infos_async([state, generation]() {
                finish_request(state, generation);
            });
        });
    }

    void bluetooth_device_selection_plugin::finish_request(const std::shared_ptr<request_state> &state,
        const std::uint64_t generation) {
        if (generation != state->generation.load(std::memory_order_acquire)) {
            return;
        }

        state->kern->lock();
        std::lock_guard<std::mutex> guard(state->lock);
        if ((generation != state->generation.load(std::memory_order_acquire)) || !state->response) {
            state->kern->unlock();
            return;
        }

        epoc::bt::device_address selected_address{};
        const bool found = state->midman && state->midman->get_first_friend_device_address(selected_address);
        const int result = found
            ? write_selected_device(state->kern, state->response, state->complete_info, selected_address)
            : epoc::error_not_found;

        state->midman = nullptr;
        state->response = nullptr;
        epoc::notify_info complete_info = state->complete_info;
        state->complete_info = epoc::notify_info();
        state->generation.fetch_add(1, std::memory_order_acq_rel);
        complete_info.complete(result);
        state->kern->unlock();
    }
}
