// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <services/bluetooth/protocols/web/midman_web.h>
#include <services/bluetooth/protocols/web/overall_web.h>
#include <services/bluetooth/protocols/web/socket_web.h>
#include <services/centralrepo/repo.h>
#include <services/socket/server.h>

#include <common/log.h>
#include <system/epoc.h>
#include <utils/err.h>
#include <vfs/vfs.h>

#include <atomic>
#include <mutex>

namespace eka2l1::epoc::bt::web {
    void switch_bluetooth_on(io_system *io) {
        static const char16_t *const FOLDER = u"C:\\System\\SharedData\\";
        static const char16_t *const SETTINGS = u"C:\\System\\SharedData\\10005952.ini";
        static const std::u16string KEY = u"PowerMode=";

        if (!io || !io->get_drive_entry(drive_c)) {
            return;
        }

        std::u16string text;

        if (io->exist(SETTINGS)) {
            // The file is rewritten whole below, so it has to be read whole
            // first: the Bluetooth engine keeps its other settings in it.
            std::unique_ptr<file> existing = io->open_file(SETTINGS, READ_MODE | BIN_MODE);
            if (!existing) {
                return;
            }

            const std::uint64_t size = existing->size();
            if (size > 64 * 1024) {
                existing->close();
                return;
            }

            text.resize(static_cast<std::size_t>(size / 2));
            const std::size_t got = existing->read_file(text.data(), 2, static_cast<std::uint32_t>(text.size()));
            existing->close();

            if (got != text.size() * 2) {
                return;
            }
        }

        // The key at the start of a line (the first may follow a byte order mark).
        std::size_t at = text.find(KEY);
        while ((at != std::u16string::npos) && (at > 0) && (text[at - 1] != u'\n') && (text[at - 1] != u'\xFEFF')) {
            at = text.find(KEY, at + 1);
        }

        if (at == std::u16string::npos) {
            if (!text.empty() && (text.back() != u'\n')) {
                text += u"\r\n";
            }

            text += KEY + u"1\r\n";
        } else {
            std::size_t end = text.find_first_of(u"\r\n", at);
            if (end == std::u16string::npos) {
                end = text.size();
            }

            if (text.compare(at + KEY.size(), end - at - KEY.size(), u"1") == 0) {
                return;
            }

            text.replace(at + KEY.size(), end - at - KEY.size(), u"1");
        }

        io->create_directories(FOLDER);

        std::unique_ptr<file> settings = io->open_file(SETTINGS, WRITE_MODE | BIN_MODE);
        if (!settings) {
            LOG_WARN(SERVICE_BLUETOOTH, "Can't write the Bluetooth settings; games may find Bluetooth switched off");
            return;
        }

        settings->write_file(text.data(), 2, static_cast<std::uint32_t>(text.size()));
        settings->close();
    }

    void switch_bluetooth_on(central_repo &repo) {
        // KCRUidBluetoothPowerState, KBtPowerState; EBTPowerOn.
        static constexpr std::uint32_t POWER_STATE_REPO = 0x10204DA9;
        static constexpr std::uint32_t POWER_STATE_KEY = 1;
        static constexpr std::uint64_t POWER_ON = 1;

        if (repo.uid != POWER_STATE_REPO) {
            return;
        }

        central_repo_entry *power = repo.find_entry(POWER_STATE_KEY);
        if (!power || (power->data.etype != central_repo_entry_type::integer)) {
            LOG_WARN(SERVICE_BLUETOOTH, "The phone has no Bluetooth power setting; games may find Bluetooth switched off");
            return;
        }

        power->data.intd = POWER_ON;
    }

    std::unique_ptr<midman> make_midman() {
        return std::make_unique<midman_web>();
    }

    void add_protocols(socket_server *sock, midman *mm, const bool oldarch) {
        midman_web *mid = static_cast<midman_web *>(mm);
        const std::shared_ptr<stack> stk = mid->get_stack();

        {
            const std::lock_guard<std::mutex> guard(stk->lock());
            stk->set_device_name(mm->device_name());
        }

        std::unique_ptr<epoc::socket::protocol> btlink_pr = std::make_unique<btlink_web_protocol>(mid, oldarch);
        std::unique_ptr<epoc::socket::protocol> l2cap_pr = std::make_unique<l2cap_web_protocol>(mid, oldarch);
        std::unique_ptr<epoc::socket::protocol> rfcomm_pr = std::make_unique<rfcomm_web_protocol>(mid, oldarch);
        std::unique_ptr<epoc::socket::protocol> sdp_pr = std::make_unique<sdp_web_protocol>(mid, oldarch);

        if (!sock->add_protocol(btlink_pr)) {
            LOG_ERROR(SERVICE_BLUETOOTH, "Failed to add BTLink protocol");
        }

        if (!sock->add_protocol(l2cap_pr)) {
            LOG_ERROR(SERVICE_BLUETOOTH, "Failed to add L2CAP protocol");
        }

        if (!sock->add_protocol(rfcomm_pr)) {
            LOG_ERROR(SERVICE_BLUETOOTH, "Failed to add RFCOMM protocol");
        }

        if (!sock->add_protocol(sdp_pr)) {
            LOG_ERROR(SERVICE_BLUETOOTH, "Failed to add SDP protocol");
        }

        stk->attach(sock->get_kernel_object_owner());
    }

    namespace {
        // The request that waits for the player. It belongs to the process and
        // not to a stack: the page answers by number, whatever guest runs by
        // then. The mutex is taken last, after the kernel's and the stack's,
        // and nothing is locked or called while it is held.
        struct choice_state {
            std::mutex mutex;
            std::uint32_t counter = 0;
            std::uint32_t request = 0;
            choice_answer answer;
            choice_wanted wanted;
            std::atomic<void (*)()> notify{ nullptr };
            std::atomic<bool> page_asks{ false };
        };

        choice_state &choosing() {
            static choice_state state;
            return state;
        }

        void tell_page() {
            if (void (*notify)() = choosing().notify.load()) {
                notify();
            }
        }
    }

    void set_choice_notifier(void (*notify)()) {
        choosing().notify = notify;
    }

    void set_page_asks(const bool asks) {
        choosing().page_asks = asks;
    }

    bool page_asks() {
        return choosing().page_asks;
    }

    choose_result choose_peer(midman *mm, peer_info &selected, choice_answer answer, choice_wanted wanted) {
        const std::shared_ptr<stack> stk = static_cast<midman_web *>(mm)->get_stack();
        const std::lock_guard<std::mutex> guard(stk->lock());

        stk->totals().selections++;

        // Sorted by id.
        const std::vector<peer_info> peers = stk->announced_peers();
        if (peers.empty()) {
            stk->note("select", BTLINK_MANAGER_PROTOCOL_ID, 0, 0, epoc::error_not_found);
            return CHOOSE_NOBODY;
        }

        choice_state &state = choosing();

        // A page that has not said that it asks its player gets what every
        // page got before there was a chooser: the lowest id.
        if ((peers.size() == 1) || !state.page_asks.load() || !state.notify.load()) {
            selected = peers.front();
            stk->note("select", BTLINK_MANAGER_PROTOCOL_ID, 0, selected.id, epoc::error_none);

            return CHOOSE_DONE;
        }

        {
            const std::lock_guard<std::mutex> waiting(state.mutex);
            if (state.request) {
                return CHOOSE_BUSY;
            }

            // Zero means that nothing waits.
            if (++state.counter == 0) {
                state.counter = 1;
            }

            state.request = state.counter;
            state.answer = std::move(answer);
            state.wanted = std::move(wanted);
        }

        stk->note("select-asks", BTLINK_MANAGER_PROTOCOL_ID, 0, 0, epoc::error_none);
        tell_page();

        return CHOOSE_ASKED;
    }

    void withdraw_choice() {
        choice_state &state = choosing();
        choice_answer dropped;
        choice_wanted unwanted;

        {
            const std::lock_guard<std::mutex> waiting(state.mutex);
            if (!state.request) {
                return;
            }

            state.request = 0;
            dropped = std::move(state.answer);
            unwanted = std::move(state.wanted);
            state.answer = nullptr;
            state.wanted = nullptr;
        }

        tell_page();
    }

    choice pending_choice() {
        choice out;

        // Only a stack ever attaches to the link. Without one no guest runs.
        bool taken_back = false;

        link::get().with_handler([&out, &taken_back](link_handler &handler) {
            stack &stk = static_cast<stack &>(handler);
            const stack::guard locked(stk);

            choice_state &state = choosing();
            choice_wanted wanted;

            {
                const std::lock_guard<std::mutex> waiting(state.mutex);
                out.request = state.request;
                wanted = state.wanted;
            }

            if (!out.request) {
                return;
            }

            // A game that ended with its question open cancels nothing. Its
            // request is the only one that can wait, since the guest's thread
            // is kept out by the kernel lock.
            if (wanted && !wanted()) {
                choice_answer dropped;
                choice_wanted unwanted;

                {
                    const std::lock_guard<std::mutex> waiting(state.mutex);
                    state.request = 0;
                    dropped = std::move(state.answer);
                    unwanted = std::move(state.wanted);
                    state.answer = nullptr;
                    state.wanted = nullptr;
                }

                stk.note("select", BTLINK_MANAGER_PROTOCOL_ID, 0, 0, epoc::error_died);
                out.request = 0;
                taken_back = true;
                return;
            }

            for (const peer_info &peer : stk.announced_peers()) {
                out.devices.push_back({ peer.id, address_to_string(peer.address), peer.name, peer.listens });
            }
        });

        if (taken_back) {
            tell_page();
        }

        return out;
    }

    answer_result answer_choice(const std::uint32_t request, const int peer_id) {
        answer_result result = ANSWER_STALE;

        link::get().with_handler([&](link_handler &handler) {
            stack &stk = static_cast<stack &>(handler);
            const stack::guard locked(stk);

            if (!stk.alive()) {
                return;
            }

            peer_info chosen;
            bool there = false;

            for (const peer_info &peer : stk.announced_peers()) {
                if (peer_id && (peer.id == peer_id)) {
                    chosen = peer;
                    there = true;
                }
            }

            choice_state &state = choosing();
            choice_answer answer;

            {
                const std::lock_guard<std::mutex> waiting(state.mutex);
                if (!request || (state.request != request)) {
                    return;
                }

                if (peer_id && !there) {
                    // It left while the player looked at the list.
                    result = ANSWER_NO_PEER;
                    return;
                }

                state.request = 0;
                answer = std::move(state.answer);
                state.answer = nullptr;
                state.wanted = nullptr;
            }

            stk.note("select", BTLINK_MANAGER_PROTOCOL_ID, 0, peer_id, peer_id ? epoc::error_none : epoc::error_cancel);

            if (answer) {
                answer(peer_id ? &chosen : nullptr);
            }

            result = ANSWER_DONE;
        });

        if (result == ANSWER_DONE) {
            tell_page();
        }

        return result;
    }

    void diagnose(diagnostics &out) {
        link &lnk = link::get();

        // Only a stack ever attaches to the link.
        lnk.with_handler([&out](link_handler &handler) { static_cast<stack &>(handler).diagnose(out); });

        out.link = lnk.state();
        out.thread = lnk.thread_started();
        out.totals.frames_in = lnk.frames_in();
        out.totals.frames_out = lnk.frames_out();
        out.frames_dropped = lnk.frames_dropped();
    }
}
