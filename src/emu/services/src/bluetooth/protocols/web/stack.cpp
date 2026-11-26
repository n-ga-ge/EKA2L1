// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <services/bluetooth/protocols/web/stack.h>

#include <common/cvt.h>
#include <common/log.h>
#include <common/random.h>
#include <kernel/kernel.h>
#include <kernel/timing.h>
#include <utils/err.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace eka2l1::epoc::bt::web {
    namespace {
        constexpr const char *TIMER_EVENT_NAME = "BluetoothWebLinkTimer";
        constexpr std::size_t ADDRESS_SIZE = 6;

        void put16(std::vector<std::uint8_t> &out, const std::uint16_t value) {
            out.push_back(static_cast<std::uint8_t>(value));
            out.push_back(static_cast<std::uint8_t>(value >> 8));
        }

        void put32(std::vector<std::uint8_t> &out, const std::uint32_t value) {
            put16(out, static_cast<std::uint16_t>(value));
            put16(out, static_cast<std::uint16_t>(value >> 16));
        }

        std::uint16_t get16(const std::uint8_t *data) {
            return static_cast<std::uint16_t>(data[0] | (data[1] << 8));
        }

        std::uint32_t get32(const std::uint8_t *data) {
            return static_cast<std::uint32_t>(get16(data)) | (static_cast<std::uint32_t>(get16(data + 2)) << 16);
        }

        std::vector<std::uint8_t> new_frame(const std::uint8_t type, const std::uint8_t flags, const std::size_t reserve) {
            std::vector<std::uint8_t> frame;
            frame.reserve(FRAME_HEADER_SIZE + reserve);
            frame.push_back(FRAME_MAGIC);
            frame.push_back(FRAME_VERSION);
            frame.push_back(type);
            frame.push_back(flags);

            return frame;
        }

    }

    std::string address_to_string(const device_address &addr) {
        char text[24];
        std::snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", addr.addr_[0], addr.addr_[1], addr.addr_[2],
            addr.addr_[3], addr.addr_[4], addr.addr_[5]);

        return text;
    }

    const char *protocol_name(const std::uint16_t protocol) {
        switch (protocol) {
        case L2CAP_PROTOCOL_ID:
            return "l2cap";

        case RFCOMM_PROTOCOL_ID:
            return "rfcomm";

        case SDP_PROTOCOL_ID:
            return "sdp";

        case BTLINK_MANAGER_PROTOCOL_ID:
            return "link";

        default:
            return "";
        }
    }

    std::size_t channel::readable() const {
        if (rx.empty()) {
            return 0;
        }

        return packets ? (rx.front().size() - rx_offset) : rx_queued;
    }

    stack::guard::guard(stack &stk)
        : kern_(stk.kern_) {
        if (kern_) {
            kern_->lock();
        }

        lock_ = std::unique_lock<std::mutex>(stk.mutex_);
    }

    stack::guard::~guard() {
        lock_.unlock();

        if (kern_) {
            kern_->unlock();
        }
    }

    stack::stack(const device_address &address)
        : address_(address)
        , epoch_(random_range(1, 0x7FFFFFFF))
        , born_(std::chrono::steady_clock::now()) {
    }

    stack::~stack() {
        shutdown();
    }

    void stack::attach(kernel_system *kern) {
        // Set before the link can call in: the handlers read it without the lock.
        kern_ = kern;

        const std::lock_guard<std::mutex> guard(mutex_);
        if (attached_ || dead_) {
            return;
        }

        attached_ = true;
        link_ = link::get().attach(this);
        peers_.clear();

        // The room may be older than this guest: a restart leaves the link up.
        remember_given_name(room_name());

        if (link_.up) {
            for (const int id : link_.peers) {
                add_peer(id);
            }

            send_announce(0);
        }
    }

    void stack::shutdown() {
        // Not under the lock: a handler in flight may be waiting for it.
        link::get().detach(this);

        const std::lock_guard<std::mutex> guard(mutex_);
        if (dead_) {
            return;
        }

        // Pending guest requests are left alone. The sockets that hold them are
        // destroyed with the guest, and complete() refuses from here on. Timers
        // still scheduled find no handler, or one that does not know their id.
        dead_ = true;
        attached_ = false;
        timers_.clear();
        waiting_calls_.clear();

        for (auto &chan : channels_) {
            if (chan->state != channel::STATE_CLOSED) {
                chan->state = channel::STATE_CLOSED;
                chan->error = epoc::error_disconnected;
            }
            chan->timer = 0;
        }
    }

    bool stack::can_complete(const epoc::notify_info &info) const {
        return !info.empty() && !dead_ && kern_ && !kern_->wipeout_in_progress() && kern_->is_thread_alive(info.requester);
    }

    void stack::complete(epoc::notify_info &info, const int code) {
        if (can_complete(info)) {
            info.complete(code);
        }

        info = epoc::notify_info();
    }

    void stack::note(const char *op, const std::uint16_t protocol, const std::uint32_t port, const int peer, const int result) {
        diagnostics::event evt;
        evt.ms = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - born_).count());
        evt.op = op;
        evt.protocol = protocol_name(protocol);
        evt.port = port;
        evt.peer = peer;
        evt.result = result;

        events_.push_back(std::move(evt));
        while (events_.size() > MAX_EVENTS) {
            events_.pop_front();
        }

        // In the trace too, between the reads and writes it happened among.
        trace(op, protocol, port, 0, peer, result);
    }

    void stack::trace(const char *op, const std::uint16_t protocol, const std::uint32_t port, const std::uint32_t asked,
        const std::int64_t arg, const std::int64_t result, const std::uint8_t *data, const std::size_t size) {
        diagnostics::call entry;
        entry.seq = ++calls_total_;
        entry.us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - born_).count());

        if (kern_ && !dead_) {
            if (ntimer *timing = kern_->get_ntimer()) {
                entry.guest_us = timing->microseconds();
            }
        }

        entry.op = op;
        entry.protocol = protocol;
        entry.port = port;
        entry.asked = asked;
        entry.arg = arg;
        entry.result = result;

        if (data && size) {
            entry.head_size = static_cast<std::uint8_t>(std::min(size, TRACE_HEAD));
            std::memcpy(entry.head.data(), data, entry.head_size);
        }

        if (calls_.size() < MAX_TRACE) {
            calls_.push_back(entry);
        } else {
            calls_[calls_next_] = entry;
        }

        calls_next_ = (calls_next_ + 1) % MAX_TRACE;
    }

    void stack::remember_given_name(const std::u16string &name) {
        if (name.empty() || (std::find(given_names_.begin(), given_names_.end(), name) != given_names_.end())) {
            return;
        }

        // A player does not change names often; this only keeps the list finite.
        static constexpr std::size_t MAX_GIVEN_NAMES = 16;
        if (given_names_.size() >= MAX_GIVEN_NAMES) {
            given_names_.erase(given_names_.begin() + 1);
        }

        given_names_.push_back(name);
    }

    void stack::set_device_name(const std::u16string &name) {
        device_name_ = name;
        remember_given_name(name);

        if (link_up()) {
            send_announce(0);
        }
    }

    bool stack::set_name(const std::u16string &name) {
        if (guest_named_ && (guest_name_ == name)) {
            return false;
        }

        guest_named_ = true;
        guest_name_ = name;

        if (link_up()) {
            send_announce(0);
        }

        return true;
    }

    std::u16string stack::room_name() const {
        return (link_.up && !link_.name.empty()) ? name_from_utf8(link_.name) : std::u16string();
    }

    std::u16string stack::local_name() const {
        if (guest_named_) {
            return guest_name_;
        }

        const std::u16string room = room_name();
        return room.empty() ? device_name_ : room;
    }

    std::string stack::announced_name() const {
        std::u16string name = local_name();
        const std::u16string room = room_name();

        if (guest_named_ && !room.empty()) {
            // The longest given name the guest's ends with is the part that
            // names the player. Only an end is looked for: what games add is
            // in front, and a short name would match the start of anything.
            const std::u16string *given = nullptr;

            for (const std::u16string &candidate : given_names_) {
                if ((candidate.size() <= name.size()) && (!given || (candidate.size() > given->size()))
                    && (name.compare(name.size() - candidate.size(), candidate.size(), candidate) == 0)) {
                    given = &candidate;
                }
            }

            if (given) {
                name.replace(name.size() - given->size(), given->size(), room);
            }
        }

        const std::string wire = name_to_utf8(name);
        return clean_name(wire.data(), wire.size(), link::MAX_NAME_SIZE, true);
    }

    peer_info *stack::find_peer(const int id) {
        for (auto &peer : peers_) {
            if (peer.id == id) {
                return &peer;
            }
        }

        return nullptr;
    }

    peer_info &stack::add_peer(const int id) {
        if (peer_info *existing = find_peer(id)) {
            return *existing;
        }

        peer_info peer;
        peer.id = id;
        peers_.push_back(peer);

        // Lowest id first: the device selection takes the first announced one.
        std::sort(peers_.begin(), peers_.end(), [](const peer_info &lhs, const peer_info &rhs) { return lhs.id < rhs.id; });

        return *find_peer(id);
    }

    std::vector<peer_info> stack::announced_peers() const {
        std::vector<peer_info> result;
        if (!link_up()) {
            return result;
        }

        for (const auto &peer : peers_) {
            if (peer.announced) {
                result.push_back(peer);
            }
        }

        return result;
    }

    const peer_info *stack::peer_by_address(const device_address &addr) const {
        if (!link_up()) {
            return nullptr;
        }

        for (const auto &peer : peers_) {
            if (peer.announced && (std::memcmp(peer.address.addr_, addr.addr_, ADDRESS_SIZE) == 0)) {
                return &peer;
            }
        }

        return nullptr;
    }

    std::shared_ptr<channel> stack::find_channel(const int peer, const bool initiator, const std::uint32_t id) {
        for (auto &chan : channels_) {
            if ((chan->peer == peer) && (chan->initiator == initiator) && (chan->id == id)) {
                return chan;
            }
        }

        return nullptr;
    }

    void stack::forget(const channel &chan) {
        channels_.erase(std::remove_if(channels_.begin(), channels_.end(),
                            [&chan](const std::shared_ptr<channel> &candidate) { return candidate.get() == &chan; }),
            channels_.end());
    }

    bool stack::emit(const int dst, const std::vector<std::uint8_t> &frame) {
        if (!link_up()) {
            return false;
        }

        return link::get().send(dst, frame.data(), frame.size());
    }

    bool stack::listening() const {
        // An accept that is pending, not a listener alone: a game that has
        // all its players often keeps its listening sockets, and a joiner
        // that was called back keeps the ones it was called on. Service
        // discovery's port is the phone's own (the guest's SDP server), there
        // whether or not a game waits for anybody.
        return std::any_of(listeners_.begin(), listeners_.end(), [](const std::shared_ptr<listener> &lis) {
            return lis->accepting && !((lis->protocol == L2CAP_PROTOCOL_ID) && (lis->port == 1));
        });
    }

    void stack::listening_changed() {
        const bool now = listening();
        if (now != listening_last_) {
            listening_last_ = now;
            listening_since_ = std::chrono::steady_clock::now();
        }

        // A game that accepts in a loop has no accept pending for a moment
        // each time a connection comes. Only what lasts is news.
        if (listening_timer_ || !link_up() || !kern_ || kern_->wipeout_in_progress() || (now == announced_listening_)) {
            return;
        }

        listening_timer_ = start_timer(LISTENING_NEWS_US, [this]() { listening_news(); });
    }

    void stack::listening_news() {
        listening_timer_ = 0;

        if (!link_up() || (listening() != listening_last_) || (listening_last_ == announced_listening_)) {
            return;
        }

        // It changed again while the timer ran: not news before that has lasted too.
        const std::int64_t lasted = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - listening_since_).count();

        if (lasted < LISTENING_NEWS_US) {
            listening_timer_ = start_timer(LISTENING_NEWS_US - lasted, [this]() { listening_news(); });
            return;
        }

        send_announce(0);
    }

    void stack::send_announce(const int dst) {
        const std::string name = announced_name();

        // What it says of listening is the latest, to one member as to all;
        // only what all were told counts as announced.
        const bool listens = listening();
        if (dst == 0) {
            announced_listening_ = listens;
        }

        std::vector<std::uint8_t> frame = new_frame(FRAME_ANNOUNCE, listens ? FRAME_FLAG_LISTENS : 0, 12 + name.size());
        put32(frame, epoch_);
        frame.insert(frame.end(), address_.addr_, address_.addr_ + ADDRESS_SIZE);
        frame.push_back(static_cast<std::uint8_t>(name.size()));
        frame.insert(frame.end(), name.begin(), name.end());

        emit(dst, frame);
    }

    void stack::send_control(const int dst, const std::uint8_t type, const std::uint8_t flags, const std::uint32_t conn,
        const std::uint8_t *body, const std::size_t body_size) {
        std::vector<std::uint8_t> frame = new_frame(type, flags, 4 + body_size);
        put32(frame, conn);
        if (body_size) {
            frame.insert(frame.end(), body, body + body_size);
        }

        emit(dst, frame);
    }

    void stack::send_close(const channel &chan, const close_reason reason) {
        const std::uint8_t body = reason;
        send_control(chan.peer, FRAME_CLOSE, chan.initiator ? FRAME_FLAG_FROM_INITIATOR : 0, chan.id, &body, 1);
    }

    void stack::drop(const std::shared_ptr<channel> &chan, const int error, const bool keep_data, const bool stays_queued) {
        if (!chan || (chan->state == channel::STATE_CLOSED)) {
            return;
        }

        const bool was_connecting = (chan->state == channel::STATE_CONNECTING);

        stop_timer(chan->timer);
        chan->state = channel::STATE_CLOSED;
        chan->error = error;
        chan->partial.clear();

        if (!keep_data) {
            chan->rx.clear();
            chan->rx_offset = 0;
            chan->rx_queued = 0;
        }

        if (was_connecting) {
            forget(*chan);

            if (chan->initiator && !chan->called) {
                settle_link_timer(chan->peer);
            }

            if (chan->owner) {
                chan->owner->channel_failed(*chan, error);
            }

            return;
        }

        note("close", chan->protocol, chan->port, chan->peer, error);

        if (chan->owner) {
            chan->owner->channel_changed(*chan);
            return;
        }

        // Nobody accepted it yet. A connection that the other side closed
        // properly stays in its listener's queue all the same: the guest
        // accepts it, learns who called, reads what was sent and then the end.
        // Rayman 3 joins a game this way, by connecting and hanging up at once,
        // and Snakes by connecting and dropping the link. A connection that
        // broke just goes.
        if ((error == epoc::error_eof) || stays_queued) {
            return;
        }

        unqueue(chan);
        forget(*chan);
    }

    void stack::unqueue(const std::shared_ptr<channel> &chan) {
        for (auto &lis : listeners_) {
            lis->queue.erase(std::remove(lis->queue.begin(), lis->queue.end(), chan), lis->queue.end());
        }
    }

    void stack::drop_peer(const int id) {
        end_waiting_calls(id);

        const std::vector<std::shared_ptr<channel>> all = channels_;
        for (const auto &chan : all) {
            if (chan->peer == id) {
                drop(chan, epoc::error_disconnected, true);
            }
        }

        set_linked(id, false);
    }

    void stack::drop_everything() {
        end_waiting_calls(0);

        const std::vector<std::shared_ptr<channel>> all = channels_;
        for (const auto &chan : all) {
            drop(chan, epoc::error_disconnected, true);
        }

        for (peer_info &peer : peers_) {
            stop_timer(peer.link_timer);
        }

        peers_.clear();
    }

    void stack::set_linked(const int peer, const bool linked) {
        peer_info *found = find_peer(peer);
        if (!found) {
            return;
        }

        found->linked = linked;

        if (linked) {
            // The link is there, however it came: nothing waits for it any more.
            stop_timer(found->link_timer);
            place_waiting_calls(peer);
        }
    }

    void stack::settle_link_timer(const int peer) {
        peer_info *found = find_peer(peer);
        if (!found || !found->link_timer) {
            return;
        }

        const bool waited_for = std::any_of(channels_.begin(), channels_.end(), [peer](const std::shared_ptr<channel> &chan) {
            return (chan->peer == peer) && chan->initiator && !chan->called && (chan->state == channel::STATE_CONNECTING);
        });

        if (!waited_for) {
            stop_timer(found->link_timer);
        }
    }

    void stack::place_waiting_calls(const int peer) {
        const std::vector<std::shared_ptr<channel>> all = channels_;
        for (const auto &chan : all) {
            if ((chan->peer == peer) && chan->initiator && !chan->called && (chan->state == channel::STATE_CONNECTING)
                && !place_call(chan)) {
                drop(chan, epoc::error_could_not_connect, false);
            }
        }
    }

    int stack::disconnect_link(const device_address &addr) {
        const peer_info *peer = peer_by_address(addr);
        const int id = peer ? peer->id : 0;

        // A call of ours that has left and is not answered yet: between two
        // phones the link is up by then, the answer being what is awaited.
        const auto calls = [&](const bool called) {
            return peer && std::any_of(channels_.begin(), channels_.end(), [&](const std::shared_ptr<channel> &chan) {
                return (chan->peer == id) && chan->initiator && (chan->state == channel::STATE_CONNECTING)
                    && (chan->called == called);
            });
        };

        if (!peer || (!peer->linked && !calls(true))) {
            // No link. One that a call of ours is bringing up is not there to
            // be dropped yet: the phone's stack says so and leaves the call be.
            const int answer = calls(false) ? epoc::error_could_not_disconnect : epoc::error_not_found;

            note("acl-disconnect", BTLINK_MANAGER_PROTOCOL_ID, 0, id, answer);
            return answer;
        }

        // One CLOSE for each connection the peer knows of, which is what ends
        // it on the other side, then word that the link itself went.
        for (const auto &chan : channels_) {
            if ((chan->peer == id) && (chan->state != channel::STATE_CLOSED) && (!chan->initiator || chan->called)) {
                send_close(*chan, CLOSE_LINK);
            }
        }

        const std::uint8_t why = CLOSE_LINK;
        send_control(id, FRAME_CLOSE, 0, 0, &why, 1);

        drop_peer(id);

        if (peer_info *dropped = find_peer(id)) {
            dropped->link_dropped = true;
        }

        note("acl-disconnect", BTLINK_MANAGER_PROTOCOL_ID, 0, id, epoc::error_none);

        return epoc::error_none;
    }

    std::shared_ptr<listener> stack::listen(const std::uint16_t protocol, const std::uint16_t port,
        const std::uint32_t backlog, listener_owner *owner, int &error) {
        for (const auto &existing : listeners_) {
            if ((existing->protocol == protocol) && (existing->port == port)) {
                error = epoc::error_in_use;
                note("listen", protocol, port, 0, error);

                return nullptr;
            }
        }

        auto lis = std::make_shared<listener>();
        lis->protocol = protocol;
        lis->port = port;
        lis->backlog = backlog;
        lis->owner = owner;

        listeners_.push_back(lis);

        error = epoc::error_none;
        note("listen", protocol, port, 0, error);
        listening_changed();

        // Calls that came before this listener (handle_connect) go to it, a
        // moment from now: whoever listens holds the listener by then.
        const bool awaited = std::any_of(waiting_calls_.begin(), waiting_calls_.end(), [&](const waiting_call &call) {
            return !call.setting_up && (call.protocol == protocol) && (call.port == port);
        });

        if (awaited) {
            start_timer(0, [this, protocol, port]() { admit_waiting_calls(protocol, port); });
        }

        return lis;
    }

    void stack::unlisten(const std::shared_ptr<listener> &lis) {
        if (!lis) {
            return;
        }

        lis->owner = nullptr;

        for (auto &chan : lis->queue) {
            if (chan->state == channel::STATE_OPEN) {
                send_close(*chan, CLOSE_RESET);
            }

            chan->state = channel::STATE_CLOSED;
            chan->error = epoc::error_disconnected;
            forget(*chan);
        }

        lis->queue.clear();
        listeners_.erase(std::remove(listeners_.begin(), listeners_.end(), lis), listeners_.end());

        // Calls answered and not confirmed yet were for this listener too.
        const std::vector<std::shared_ptr<channel>> all = channels_;
        for (const auto &chan : all) {
            if (!chan->initiator && (chan->state == channel::STATE_CONNECTING) && (chan->protocol == lis->protocol)
                && (chan->port == lis->port)) {
                send_close(*chan, CLOSE_RESET);
                drop(chan, epoc::error_disconnected, false);
            }
        }

        note("unlisten", lis->protocol, lis->port, 0, epoc::error_none);
        listening_changed();
    }

    std::shared_ptr<channel> stack::connect(const device_address &addr, const std::uint16_t protocol,
        const std::uint16_t port, channel_owner *owner, int &error) {
        totals_.connects_out++;

        const peer_info *peer = peer_by_address(addr);
        if (!peer) {
            // The link is down, or nobody in the room has that address.
            error = epoc::error_could_not_connect;
            return nullptr;
        }

        auto chan = std::make_shared<channel>();
        chan->peer = peer->id;
        chan->initiator = true;
        chan->id = ++conn_counter_;
        chan->protocol = protocol;
        chan->port = port;
        chan->packets = (protocol == L2CAP_PROTOCOL_ID);
        chan->state = channel::STATE_CONNECTING;
        chan->remote = addr;
        chan->owner = owner;

        if (!link_up()) {
            error = epoc::error_could_not_connect;
            return nullptr;
        }

        channels_.push_back(chan);

        // Without a link the call leaves when the link is there (see the
        // header): LINK_PAGE_US from the first call that wanted it, one
        // timer for the peer. A call that has left and is not answered yet is
        // as good as a link for this, its answer being milliseconds away.
        const int id = chan->peer;
        const bool on_its_way = std::any_of(channels_.begin(), channels_.end(), [id](const std::shared_ptr<channel> &other) {
            return (other->peer == id) && other->called && (other->state == channel::STATE_CONNECTING);
        });

        bool waits = false;

        if (!peer->linked && !on_its_way) {
            peer_info *callee = find_peer(id);

            if (!callee->link_timer) {
                callee->link_timer = start_timer(LINK_PAGE_US, [this, id]() {
                    if (peer_info *due = find_peer(id)) {
                        due->link_timer = 0;
                    }

                    place_waiting_calls(id);
                });
            }

            waits = (callee->link_timer != 0);
        }

        // With a link, or with no timer to be had (no guest clock), the call
        // leaves now. The caller is not holding the channel yet, so a failure
        // is its to report.
        if (!waits && !place_call(chan)) {
            forget(*chan);

            error = epoc::error_could_not_connect;
            return nullptr;
        }

        error = epoc::error_none;
        return chan;
    }

    bool stack::place_call(const std::shared_ptr<channel> &chan) {
        std::vector<std::uint8_t> body;
        put16(body, chan->protocol);
        put16(body, chan->port);
        body.insert(body.end(), chan->remote.addr_, chan->remote.addr_ + ADDRESS_SIZE);
        put32(body, 0);

        std::vector<std::uint8_t> frame = new_frame(FRAME_CONNECT, FRAME_FLAG_CONFIRMS, 4 + body.size());
        put32(frame, chan->id);
        frame.insert(frame.end(), body.begin(), body.end());

        if (!emit(chan->peer, frame)) {
            return false;
        }

        chan->called = true;

        const std::weak_ptr<channel> weak = chan;
        chan->timer = start_timer(CONNECT_TIMEOUT_US, [this, weak]() {
            const std::shared_ptr<channel> waiting = weak.lock();
            if (waiting && (waiting->state == channel::STATE_CONNECTING)) {
                waiting->timer = 0;
                send_close(*waiting, CLOSE_RESET);
                drop(waiting, epoc::error_timed_out, false);
            }
        });

        return true;
    }

    int stack::send(channel &chan, const std::uint8_t *data, const std::size_t size) {
        if (chan.state == channel::STATE_CONNECTING) {
            return epoc::error_not_ready;
        }

        if (chan.state != channel::STATE_OPEN) {
            return epoc::error_disconnected;
        }

        if (chan.detaching) {
            // The other side has dropped the link and holds this connection
            // no more: what a phone still takes in these moments goes nowhere.
            return epoc::error_none;
        }

        std::size_t done = 0;
        while (done < size) {
            const std::size_t piece = std::min(size - done, MAX_DATA_PAYLOAD);
            const bool more = chan.packets && (done + piece < size);

            std::vector<std::uint8_t> frame = new_frame(FRAME_DATA,
                static_cast<std::uint8_t>((chan.initiator ? FRAME_FLAG_FROM_INITIATOR : 0) | (more ? FRAME_FLAG_MORE : 0)),
                6 + piece);
            put32(frame, chan.id);
            put16(frame, chan.tx_seq);
            frame.insert(frame.end(), data + done, data + done + piece);

            if (!emit(chan.peer, frame)) {
                return epoc::error_disconnected;
            }

            chan.tx_seq++;
            chan.tx_bytes += piece;
            done += piece;
        }

        return epoc::error_none;
    }

    std::size_t stack::read(channel &chan, std::uint8_t *dest, const std::size_t size, std::size_t *remainder) {
        std::size_t done = 0;

        if (remainder) {
            *remainder = 0;
        }

        while ((done < size) && !chan.rx.empty()) {
            std::vector<std::uint8_t> &front = chan.rx.front();
            const std::size_t available = front.size() - chan.rx_offset;
            const std::size_t piece = std::min(size - done, available);

            std::memcpy(dest + done, front.data() + chan.rx_offset, piece);
            done += piece;
            chan.rx_queued -= piece;

            if (piece == available) {
                chan.rx.pop_front();
                chan.rx_offset = 0;
            } else {
                chan.rx_offset += piece;
            }

            if (chan.packets) {
                // One read never crosses into the next packet. What did not fit
                // stays at the head of the queue for the next read.
                if (remainder) {
                    *remainder = available - piece;
                }
                break;
            }
        }

        return done;
    }

    void stack::skip_packet(channel &chan) {
        if (!chan.packets || (chan.rx_offset == 0) || chan.rx.empty()) {
            return;
        }

        chan.rx_queued -= chan.rx.front().size() - chan.rx_offset;
        chan.rx.pop_front();
        chan.rx_offset = 0;
    }

    void stack::release(const std::shared_ptr<channel> &chan, const close_reason reason) {
        if (!chan) {
            return;
        }

        chan->owner = nullptr;
        stop_timer(chan->timer);

        if (chan->state != channel::STATE_CLOSED) {
            // A call of ours that has not left yet is nothing the peer knows of.
            if (!chan->initiator || chan->called) {
                send_close(*chan, (chan->state == channel::STATE_CONNECTING) ? CLOSE_RESET : reason);
            }

            if (chan->state == channel::STATE_OPEN) {
                note("close", chan->protocol, chan->port, chan->peer, epoc::error_none);
            }

            chan->state = channel::STATE_CLOSED;
            chan->error = epoc::error_disconnected;
        }

        forget(*chan);

        if (chan->initiator && !chan->called) {
            settle_link_timer(chan->peer);
        }
    }

    std::uint64_t stack::start_timer(const std::int64_t microseconds, std::function<void()> fire) {
        if (!kern_ || dead_) {
            return 0;
        }

        ntimer *timing = kern_->get_ntimer();
        if (!timing) {
            return 0;
        }

        if (timer_event_ < 0) {
            timer_event_ = timing->get_register_event(TIMER_EVENT_NAME);
        }

        if (timer_event_ < 0) {
            // The event outlives this stack, so it finds the current one by itself.
            timer_event_ = timing->register_event(TIMER_EVENT_NAME, [](std::uint64_t userdata, int) {
                link::get().with_handler([userdata](link_handler &handler) { handler.on_timer(userdata); });
            });
        }

        const std::uint64_t id = link::get().new_timer_id();
        timers_.push_back({ id, std::move(fire) });
        timing->schedule_event(microseconds, timer_event_, id);

        return id;
    }

    void stack::stop_timer(std::uint64_t &id) {
        if (!id) {
            return;
        }

        const std::uint64_t stopped = id;
        id = 0;

        const auto found = std::find_if(timers_.begin(), timers_.end(), [stopped](const timer &t) { return t.id == stopped; });
        if (found == timers_.end()) {
            return;
        }

        timers_.erase(found);

        if (kern_ && !dead_ && !kern_->wipeout_in_progress() && (timer_event_ >= 0)) {
            kern_->get_ntimer()->unschedule_event(timer_event_, stopped);
        }
    }

    void stack::on_timer(const std::uint64_t id) {
        const guard locked(*this);
        if (dead_) {
            return;
        }

        const auto found = std::find_if(timers_.begin(), timers_.end(), [id](const timer &t) { return t.id == id; });
        if (found == timers_.end()) {
            return;
        }

        std::function<void()> fire = std::move(found->fire);
        timers_.erase(found);

        fire();
    }

    void stack::on_overflow() {
        const guard locked(*this);
        if (dead_ || !link_.up) {
            return;
        }

        // Some frame did not reach us, and it need not have been data: a
        // CLOSE, an ACCEPT, an ANNOUNCE. Rather than guess, start over towards
        // everybody, the way a restarted guest does: our connections close,
        // and the new epoch makes the others close theirs and say who they are.
        LOG_WARN(SERVICE_BLUETOOTH, "The Bluetooth link fell too far behind and lost frames; resetting every connection");

        end_waiting_calls(0);

        const std::vector<std::shared_ptr<channel>> all = channels_;
        for (const auto &chan : all) {
            drop(chan, epoc::error_disconnected, false);
        }

        for (auto &peer : peers_) {
            peer.announced = false;
            peer.linked = false;
            peer.listens = false;
            peer.link_dropped = false;
        }

        epoch_ = (epoch_ % 0x7FFFFFFE) + 1;
        note("overflow", 0, 0, 0, epoc::error_disconnected);
        send_announce(0);
    }

    void stack::on_link(const link_state &state, const bool restarted) {
        const guard locked(*this);
        if (dead_) {
            return;
        }

        if (restarted) {
            // Another room, or none: whatever was connected is not any more.
            link_.up = false;
            drop_everything();
        }

        link_ = state;
        if (restarted) {
            link_.peers.clear();
            note(state.up ? "link-up" : "link-down", 0, 0, state.self, epoc::error_none);

            // Whatever we had with the others went with the old link, and so
            // did what we knew of them. A new epoch says so: members that knew
            // us close their ends and answer, which is how we learn them again.
            // (A guest that restarted in between has a new epoch anyway.)
            if (state.up) {
                epoch_ = (epoch_ % 0x7FFFFFFE) + 1;
            }
        }

        remember_given_name(room_name());

        if (link_.up) {
            send_announce(0);
        }
    }

    void stack::on_peer(const int id, const bool present) {
        const guard locked(*this);
        if (dead_ || !link_.up) {
            return;
        }

        auto listed = std::find(link_.peers.begin(), link_.peers.end(), id);

        if (present) {
            if (listed == link_.peers.end()) {
                link_.peers.push_back(id);
            }

            add_peer(id);
            send_announce(id);

            note("peer-join", 0, 0, id, epoc::error_none);
        } else {
            if (listed != link_.peers.end()) {
                link_.peers.erase(listed);
            }

            drop_peer(id);

            if (peer_info *gone = find_peer(id)) {
                stop_timer(gone->link_timer);
            }

            peers_.erase(std::remove_if(peers_.begin(), peers_.end(), [id](const peer_info &peer) { return peer.id == id; }),
                peers_.end());

            note("peer-leave", 0, 0, id, epoc::error_none);
        }
    }

    void stack::on_frame(const int src, const std::uint8_t *data, const std::size_t size) {
        const guard locked(*this);
        if (dead_ || !link_.up) {
            return;
        }

        if ((size < FRAME_HEADER_SIZE) || (data[0] != FRAME_MAGIC) || (data[1] != FRAME_VERSION)) {
            totals_.bad_frames++;
            return;
        }

        const std::uint8_t type = data[2];
        const std::uint8_t flags = data[3];
        const std::uint8_t *body = data + FRAME_HEADER_SIZE;
        const std::size_t body_size = size - FRAME_HEADER_SIZE;

        if (!find_peer(src) && (type != FRAME_ANNOUNCE)) {
            // From someone the page says is not in the room (any more).
            return;
        }

        switch (type) {
        case FRAME_ANNOUNCE:
            handle_announce(src, flags, body, body_size);
            break;

        case FRAME_CONNECT:
            handle_connect(src, flags, body, body_size);
            break;

        case FRAME_ACCEPT:
            handle_accept(src, flags, body, body_size);
            break;

        case FRAME_CONFIRM:
            handle_confirm(src, body, body_size);
            break;

        case FRAME_REFUSE:
            handle_refuse(src, body, body_size);
            break;

        case FRAME_DATA:
            handle_data(src, flags, body, body_size);
            break;

        case FRAME_CLOSE:
            handle_close(src, flags, body, body_size);
            break;

        case FRAME_CREDIT:
            break;

        default:
            totals_.bad_frames++;
            break;
        }
    }

    void stack::handle_announce(const int src, const std::uint8_t flags, const std::uint8_t *body, const std::size_t size) {
        if ((size < 11) || (body[10] > link::MAX_NAME_SIZE) || (size < 11u + body[10])) {
            totals_.bad_frames++;
            return;
        }

        const std::uint32_t epoch = get32(body);

        if (std::find(link_.peers.begin(), link_.peers.end(), src) == link_.peers.end()) {
            link_.peers.push_back(src);
        }

        peer_info &peer = add_peer(src);

        // A new epoch is a guest that started over: it knows none of our
        // connections, nor our address.
        const bool started_over = peer.announced && (peer.epoch != epoch);
        if (started_over) {
            drop_peer(src);
            peer.link_dropped = false;
        }

        const bool first = !peer.announced;

        peer.announced = true;
        peer.listens = (flags & FRAME_FLAG_LISTENS) != 0;
        peer.epoch = epoch;
        std::memcpy(peer.address.addr_, body + 4, ADDRESS_SIZE);
        peer.address.padding_ = 0;
        // As the other guest named its device: see clean_name() for why its
        // control characters stay.
        peer.name = clean_name(reinterpret_cast<const char *>(body + 11), body[10], link::MAX_NAME_SIZE, true);

        // News to us means that we may be news to the sender: its guest may
        // have started after ours announced, with nobody there to hear it. The
        // answer is not news to the sender a second time, so this ends.
        if (first || started_over) {
            note("peer-announce", 0, 0, src, epoc::error_none);
            send_announce(src);
        }
    }

    void stack::refuse_call(const int src, const std::uint32_t conn, const std::uint16_t protocol, const std::uint16_t port,
        const std::uint8_t reason) {
        send_control(src, FRAME_REFUSE, 0, conn, &reason, 1);

        totals_.refused++;
        note("incoming", protocol, port, src, epoc::error_could_not_connect);
    }

    std::shared_ptr<listener> stack::find_listener(const std::uint16_t protocol, const std::uint16_t port) {
        for (const auto &candidate : listeners_) {
            if ((candidate->protocol == protocol) && (candidate->port == port)) {
                return candidate;
            }
        }

        return nullptr;
    }

    void stack::admit_call(const std::shared_ptr<listener> &lis, const int src, const std::uint32_t conn, const bool confirms) {
        const peer_info *peer = find_peer(src);
        if (!peer || !peer->announced) {
            return;
        }

        // The calls answered and not confirmed yet have their place already.
        const std::size_t answered = std::count_if(channels_.begin(), channels_.end(), [&](const std::shared_ptr<channel> &chan) {
            return !chan->initiator && (chan->state == channel::STATE_CONNECTING) && (chan->protocol == lis->protocol)
                && (chan->port == lis->port);
        });

        const std::uint32_t room = std::min<std::uint32_t>(std::max<std::uint32_t>(lis->backlog, 1), MAX_QUEUED_CONNECTIONS);
        if (lis->queue.size() + answered >= room) {
            refuse_call(src, conn, lis->protocol, lis->port, REFUSE_BUSY);
            return;
        }

        auto chan = std::make_shared<channel>();
        chan->peer = src;
        chan->initiator = false;
        chan->id = conn;
        chan->protocol = lis->protocol;
        chan->port = lis->port;
        chan->packets = (lis->protocol == L2CAP_PROTOCOL_ID);
        chan->state = channel::STATE_CONNECTING;
        chan->remote = peer->address;

        channels_.push_back(chan);

        std::vector<std::uint8_t> window;
        put32(window, 0);
        send_control(src, FRAME_ACCEPT, confirms ? FRAME_FLAG_CONFIRMS : 0, conn, window.data(), window.size());

        // The guest hears of the call when the caller has confirmed it
        // (handle_confirm); a caller that does not know the step has it now.
        if (!confirms) {
            seat_call(lis, chan);
            return;
        }

        // A caller that neither confirms nor closes must not keep the place.
        const std::weak_ptr<channel> weak = chan;
        chan->timer = start_timer(CONFIRM_TIMEOUT_US, [this, weak]() {
            const std::shared_ptr<channel> answered = weak.lock();
            if (answered && (answered->state == channel::STATE_CONNECTING)) {
                answered->timer = 0;
                send_close(*answered, CLOSE_RESET);
                drop(answered, epoc::error_timed_out, false);
            }
        });
    }

    void stack::seat_call(const std::shared_ptr<listener> &lis, const std::shared_ptr<channel> &chan) {
        stop_timer(chan->timer);
        chan->state = channel::STATE_OPEN;
        lis->queue.push_back(chan);
        set_linked(chan->peer, true);

        totals_.connects_in++;
        note("incoming", lis->protocol, lis->port, chan->peer, epoc::error_none);

        if (lis->owner) {
            lis->owner->listener_ready(*lis);
        }
    }

    void stack::admit_waiting_calls(const std::uint16_t protocol, const std::uint16_t port) {
        std::shared_ptr<listener> lis;
        for (const auto &candidate : listeners_) {
            if ((candidate->protocol == protocol) && (candidate->port == port)) {
                lis = candidate;
                break;
            }
        }

        if (!lis) {
            // It went again already: the calls wait on, or are refused in time.
            return;
        }

        // In the order they came.
        std::vector<waiting_call> admitted;
        for (auto it = waiting_calls_.begin(); it != waiting_calls_.end();) {
            if (!it->setting_up && (it->protocol == protocol) && (it->port == port)) {
                admitted.push_back(*it);
                it = waiting_calls_.erase(it);
            } else {
                ++it;
            }
        }

        for (waiting_call &call : admitted) {
            stop_timer(call.timer);
            admit_call(lis, call.peer, call.conn, call.confirms);
        }
    }

    bool stack::end_waiting_call(const int peer, const std::uint32_t conn) {
        const auto found = std::find_if(waiting_calls_.begin(), waiting_calls_.end(), [&](const waiting_call &call) {
            return (call.peer == peer) && (call.conn == conn);
        });

        if (found == waiting_calls_.end()) {
            return false;
        }

        stop_timer(found->timer);
        waiting_calls_.erase(found);

        return true;
    }

    // The calls of a peer that is gone, or with zero all of them, end without an answer.
    void stack::end_waiting_calls(const int peer) {
        for (auto it = waiting_calls_.begin(); it != waiting_calls_.end();) {
            if (!peer || (it->peer == peer)) {
                stop_timer(it->timer);
                it = waiting_calls_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void stack::handle_connect(const int src, const std::uint8_t flags, const std::uint8_t *body, const std::size_t size) {
        if (size < 18) {
            totals_.bad_frames++;
            return;
        }

        const std::uint32_t conn = get32(body);
        const std::uint16_t protocol = get16(body + 4);
        const std::uint16_t port = get16(body + 6);
        const bool confirms = (flags & FRAME_FLAG_CONFIRMS) != 0;

        const peer_info *peer = find_peer(src);
        if (!peer || !peer->announced || (std::memcmp(body + 8, address_.addr_, ADDRESS_SIZE) != 0)) {
            refuse_call(src, conn, protocol, port, REFUSE_WRONG_ADDRESS);
            return;
        }

        if (const std::shared_ptr<channel> stale = find_channel(src, false, conn)) {
            // The number was used before: by a guest that has since started
            // over, whose connection a socket here still holds closed, or by a
            // sender that lost count. Either way the old one is over, and must
            // not be found under this name again.
            drop(stale, epoc::error_disconnected, false);
            unqueue(stale);
            forget(*stale);
        }

        end_waiting_call(src, conn);

        // Between two phones a call takes time to arrive: the radio link is
        // made first (the other phone is paged, a second or more), then the
        // L2CAP channel and the RFCOMM session, and only then does the other
        // phone's program hear of it. A caller that gives up in that time was
        // never there. Here a call arrives as fast as the page link carries
        // it, which is fine until one of the two drops the link: then each
        // side takes down what it has with the other, and a call made in that
        // moment is taken down with the rest a few milliseconds after it
        // arrived. Xanadu Next trades cards that way. The joiner knocks, hangs
        // up, drops the link and listens; the host hears the knock, calls
        // back, and only then drops the link itself, which ends its own call,
        // and calls again. The joiner accepted the first call here, lost it at
        // once, and never looked at the second. So after a dropped link a call
        // takes the time of a new link before anything here hears of it, and
        // the caller's CLOSE in that time ends it unseen (handle_close).
        //
        //
        // That is for a caller that does not confirm its calls, a build from
        // before FRAME_FLAG_CONFIRMS. One that does needs no holding and loses
        // no time here: no listener hears of its call before it has said that
        // it still holds it (admit_call), and its own side has taken the time
        // of a new link already (connect).
        //
        // Peers that never dropped a link are not held: their calls arrive as
        // they always did. A stopped emulator does not hold either, its timers
        // stand still.
        const ntimer *timing = kern_ ? kern_->get_ntimer() : nullptr;

        if (!confirms && peer->link_dropped && !peer->linked && timing && !timing->is_paused()
            && (waiting_calls_.size() < MAX_WAITING_CALLS)) {
            waiting_call call{ src, conn, protocol, port, 0, true, confirms };

            call.timer = start_timer(LINK_SETUP_US, [this, src, conn, protocol, port, confirms]() {
                const auto found = std::find_if(waiting_calls_.begin(), waiting_calls_.end(), [&](const waiting_call &waiting) {
                    return (waiting.peer == src) && (waiting.conn == conn);
                });

                if (found != waiting_calls_.end()) {
                    waiting_calls_.erase(found);
                    call_arrived(src, conn, protocol, port, confirms);
                }
            });

            if (call.timer) {
                waiting_calls_.push_back(call);
                note("link-setup", protocol, port, src, epoc::error_none);

                return;
            }
        }

        call_arrived(src, conn, protocol, port, confirms);
    }

    void stack::call_arrived(const int src, const std::uint32_t conn, const std::uint16_t protocol, const std::uint16_t port,
        const bool confirms) {
        if (const std::shared_ptr<listener> lis = find_listener(protocol, port)) {
            admit_call(lis, src, conn, confirms);
            return;
        }

        // Nobody listens on that port. Between two phones the answer to a call
        // takes a second or more to come, whatever it is: the radio link, the
        // L2CAP channel and the RFCOMM session are set up first, and only then
        // does the other phone look for a listener. Games count on it. Worms
        // World Party's host hangs up on the joiner and calls it back at once,
        // and the joiner starts to listen when it sees the hang-up: here the
        // call can arrive a few milliseconds before the listener. So the call
        // waits that long for one before it is refused.
        //
        // A stopped emulator refuses at once, as it always did: its guest
        // will not listen in time, and its timers stand still.
        waiting_call call{ src, conn, protocol, port, 0, false, confirms };
        const ntimer *timing = kern_ ? kern_->get_ntimer() : nullptr;

        if (timing && !timing->is_paused() && (waiting_calls_.size() < MAX_WAITING_CALLS)) {
            call.timer = start_timer(LISTEN_GRACE_US, [this, src, conn, protocol, port]() {
                const auto found = std::find_if(waiting_calls_.begin(), waiting_calls_.end(), [&](const waiting_call &waiting) {
                    return (waiting.peer == src) && (waiting.conn == conn);
                });

                if (found != waiting_calls_.end()) {
                    waiting_calls_.erase(found);
                    refuse_call(src, conn, protocol, port, REFUSE_NO_LISTENER);
                }
            });
        }

        if (!call.timer) {
            refuse_call(src, conn, protocol, port, REFUSE_NO_LISTENER);
            return;
        }

        waiting_calls_.push_back(call);
        note("call-waits", protocol, port, src, epoc::error_none);
    }

    void stack::handle_accept(const int src, const std::uint8_t flags, const std::uint8_t *body, const std::size_t size) {
        if (size < 8) {
            totals_.bad_frames++;
            return;
        }

        const std::uint32_t conn = get32(body);
        const std::shared_ptr<channel> chan = find_channel(src, true, conn);

        if (!chan) {
            // We gave up on it (timeout, cancel). Tell the other side so that it
            // does not keep a connection nobody holds.
            const std::uint8_t why = CLOSE_UNKNOWN;
            send_control(src, FRAME_CLOSE, FRAME_FLAG_FROM_INITIATOR, conn, &why, 1);
            return;
        }

        if (chan->state != channel::STATE_CONNECTING) {
            return;
        }

        stop_timer(chan->timer);
        chan->state = channel::STATE_OPEN;
        set_linked(src, true);

        // We still hold the call: now the other guest may have it.
        if (flags & FRAME_FLAG_CONFIRMS) {
            send_control(src, FRAME_CONFIRM, 0, conn, nullptr, 0);
        }

        if (chan->owner) {
            chan->owner->channel_opened(*chan);
        }
    }

    void stack::handle_confirm(const int src, const std::uint8_t *body, const std::size_t size) {
        if (size < 4) {
            totals_.bad_frames++;
            return;
        }

        const std::uint32_t conn = get32(body);
        const std::shared_ptr<channel> chan = find_channel(src, false, conn);

        if (!chan) {
            // Not ours any more: the listener went, or the peer was dropped.
            const std::uint8_t why = CLOSE_UNKNOWN;
            send_control(src, FRAME_CLOSE, 0, conn, &why, 1);
            return;
        }

        if (chan->state != channel::STATE_CONNECTING) {
            return;
        }

        const std::shared_ptr<listener> lis = find_listener(chan->protocol, chan->port);
        if (!lis) {
            send_close(*chan, CLOSE_RESET);
            drop(chan, epoc::error_disconnected, false);
            return;
        }

        seat_call(lis, chan);
    }

    void stack::handle_refuse(const int src, const std::uint8_t *body, const std::size_t size) {
        if (size < 5) {
            totals_.bad_frames++;
            return;
        }

        const std::shared_ptr<channel> chan = find_channel(src, true, get32(body));
        if (!chan || (chan->state != channel::STATE_CONNECTING)) {
            return;
        }

        totals_.refused++;
        drop(chan, epoc::error_could_not_connect, false);
    }

    void stack::handle_data(const int src, const std::uint8_t flags, const std::uint8_t *body, const std::size_t size) {
        if (size < 6) {
            totals_.bad_frames++;
            return;
        }

        const std::uint32_t conn = get32(body);
        const std::uint16_t seq = get16(body + 4);
        const std::uint8_t *payload = body + 6;
        const std::size_t payload_size = size - 6;

        // The sender's flag says which side it is; ours is the other one.
        const bool we_initiated = !(flags & FRAME_FLAG_FROM_INITIATOR);
        const std::shared_ptr<channel> chan = find_channel(src, we_initiated, conn);

        if (!chan) {
            const std::uint8_t why = CLOSE_UNKNOWN;
            send_control(src, FRAME_CLOSE, we_initiated ? FRAME_FLAG_FROM_INITIATOR : 0, conn, &why, 1);
            return;
        }

        if (!chan->initiator && (chan->state == channel::STATE_CONNECTING)) {
            // Data on a call that its caller has not confirmed: not a caller
            // that keeps to the order of things.
            send_close(*chan, CLOSE_RESET);
            drop(chan, epoc::error_disconnected, false);
            return;
        }

        if (chan->state != channel::STATE_OPEN) {
            // Closed on our side already; the peer will hear of it.
            return;
        }

        if (payload_size > MAX_DATA_PAYLOAD) {
            totals_.bad_frames++;
            send_close(*chan, CLOSE_SEQUENCE);
            drop(chan, epoc::error_disconnected, false);
            return;
        }

        if (seq != chan->rx_seq) {
            // A frame went missing. Better a clean reset than a stream with a hole.
            totals_.seq_errors++;
            send_close(*chan, CLOSE_SEQUENCE);
            drop(chan, epoc::error_disconnected, false);
            return;
        }

        chan->rx_seq++;
        chan->rx_bytes += payload_size;

        if (chan->packets) {
            chan->partial.insert(chan->partial.end(), payload, payload + payload_size);

            if (!(flags & FRAME_FLAG_MORE)) {
                if (!chan->partial.empty()) {
                    chan->rx_queued += chan->partial.size();
                    chan->rx.push_back(std::move(chan->partial));
                }
                chan->partial.clear();
            }
        } else if (payload_size) {
            chan->rx_queued += payload_size;
            chan->rx.emplace_back(payload, payload + payload_size);
        }

        if (chan->rx_queued + chan->partial.size() > chan->rx_limit) {
            LOG_WARN(SERVICE_BLUETOOTH, "Bluetooth connection {} from peer {} is not being read; resetting it", conn, src);
            send_close(*chan, CLOSE_OVERFLOW);
            drop(chan, epoc::error_disconnected, false);
            return;
        }

        if (chan->owner) {
            chan->owner->channel_changed(*chan);
        }
    }

    void stack::handle_close(const int src, const std::uint8_t flags, const std::uint8_t *body, const std::size_t size) {
        if (size < 5) {
            totals_.bad_frames++;
            return;
        }

        const std::uint8_t reason = body[4];
        const std::uint32_t conn = get32(body);
        const bool we_initiated = !(flags & FRAME_FLAG_FROM_INITIATOR);

        if (reason != CLOSE_LINK) {
            apply_close(src, we_initiated, conn, reason);
            return;
        }

        // The other guest dropped its link to this device. Its side is closed
        // already; on this side the link is there for LINK_DETACH_US more, as
        // between two phones, and so are its connections. Programs count on
        // that: the library most games use has a joiner knock, send its name
        // and ask for the link to be dropped, and goes on to listen for the
        // host's call back only when that request succeeded. The host,
        // having read the name, drops the link too. On a phone its drop can
        // never be known to the joiner before the joiner has asked; here it
        // got there in milliseconds, the joiner was told that there was no
        // link (ONE: under load, one try in three), and nobody listened.
        peer_info *peer = find_peer(src);
        if (!peer) {
            return;
        }

        if (conn) {
            // One of the link's connections: it ends with the link, in the
            // order the frames came. A call that waits here for a listener
            // is ended at once: nobody has heard of it.
            if (!we_initiated && end_waiting_call(src, conn)) {
                return;
            }

            if (const std::shared_ptr<channel> chan = find_channel(src, we_initiated, conn)) {
                chan->detaching = true;

                if (peer->detaching.size() < MAX_DETACHING_CONNECTIONS) {
                    peer->detaching.emplace_back(we_initiated, conn);
                }
            }

            return;
        }

        // The link itself, the last frame of the drop: one timer for all of it.
        peer->link_dropped = true;

        std::vector<std::pair<bool, std::uint32_t>> connections;
        connections.swap(peer->detaching);

        if (connections.empty() && !peer->linked) {
            // Nothing here to end.
            return;
        }

        const std::uint64_t timer = start_timer(LINK_DETACH_US, [this, src, connections]() {
            apply_link_drop(src, connections);
        });

        if (!timer) {
            apply_link_drop(src, connections);
        }
    }

    void stack::apply_link_drop(const int src, const std::vector<std::pair<bool, std::uint32_t>> &connections) {
        if (!find_peer(src)) {
            return;
        }

        for (const auto &[we_initiated, conn] : connections) {
            apply_close(src, we_initiated, conn, CLOSE_LINK);
        }

        // A connection made since belongs to a new link, which stays. A call
        // that is only on its way says so itself when it is answered.
        const bool connected = std::any_of(channels_.begin(), channels_.end(), [src](const std::shared_ptr<channel> &chan) {
            return (chan->peer == src) && (chan->state == channel::STATE_OPEN);
        });

        if (!connected) {
            set_linked(src, false);
        }

        note("acl-down", BTLINK_MANAGER_PROTOCOL_ID, 0, src, epoc::error_disconnected);
    }

    void stack::apply_close(const int src, const bool we_initiated, const std::uint32_t conn, const std::uint8_t reason) {
        const std::shared_ptr<channel> chan = find_channel(src, we_initiated, conn);
        if (!chan) {
            // The caller gave up on a call that still waits for a listener.
            if (!we_initiated) {
                end_waiting_call(src, conn);
            }

            return;
        }

        if (chan->state == channel::STATE_CONNECTING) {
            drop(chan, epoc::error_could_not_connect, false);
        } else {
            // A dropped link ends a connection like a reset, except that one
            // the guest has not accepted yet stays to be accepted: who drops a
            // link has usually said what it came to say.
            drop(chan, (reason == CLOSE_NORMAL) ? epoc::error_eof : epoc::error_disconnected,
                (reason == CLOSE_NORMAL) || (reason == CLOSE_RESET) || (reason == CLOSE_LINK), reason == CLOSE_LINK);
        }
    }

    void stack::diagnose(diagnostics &out) {
        const std::lock_guard<std::mutex> guard(mutex_);

        out.attached = attached_ && !dead_;
        out.address = address_to_string(address_);
        out.name = announced_name();
        out.totals = totals_;

        for (const auto &peer : peers_) {
            out.peers.push_back({ peer.id, peer.announced, peer.announced ? address_to_string(peer.address) : std::string(),
                peer.name, peer.linked, peer.listens });
        }

        for (const auto &lis : listeners_) {
            out.listeners.push_back({ protocol_name(lis->protocol), lis->port, static_cast<std::uint32_t>(lis->queue.size()),
                lis->accepting });
        }

        for (const auto &chan : channels_) {
            const char *state = "closed";
            if (chan->state == channel::STATE_CONNECTING) {
                state = "connecting";
            } else if (chan->state == channel::STATE_OPEN) {
                state = chan->owner ? "open" : "queued";
            }

            out.connections.push_back({ chan->peer, chan->id, chan->initiator, protocol_name(chan->protocol), chan->port,
                state, chan->tx_bytes, chan->rx_bytes, chan->rx_queued });
        }

        out.events.assign(events_.begin(), events_.end());

        if (out.want_calls) {
            // Oldest first.
            const std::size_t start = (calls_.size() < MAX_TRACE) ? 0 : calls_next_;
            for (std::size_t i = 0; i < calls_.size(); i++) {
                out.calls.push_back(calls_[(start + i) % calls_.size()]);
            }
        }
    }
}
