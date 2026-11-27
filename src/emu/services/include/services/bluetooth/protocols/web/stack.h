// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Bluetooth between browser players. Each emulator runs one of these on top
// of the page link (link.h); they talk to each other in the frames below, and
// the page and its relay carry those frames without looking inside.
//
// One relay frame is one message, little-endian:
//
//   byte 0  magic 0xB7      byte 2  type
//   byte 1  version 1       byte 3  flags
//
//   1 ANNOUNCE  u32 epoch, u8 addr[6], u8 nameLen, name (UTF-8, at most 64 bytes)
//               flags: bit2 LISTENS (the sender's guest waits to accept a game's connection)
//   2 CONNECT   u32 conn, u16 proto (0x0100 L2CAP, 0x0003 RFCOMM), u16 port,
//               u8 dstAddr[6], u32 window (0)
//               flags: bit3 CONFIRMS (the caller will confirm an ACCEPT)
//   3 ACCEPT    u32 conn, u32 window (0)
//               flags: bit3 CONFIRMS (the callee waits for the CONFIRM)
//   4 REFUSE    u32 conn, u8 reason
//   5 DATA      u32 conn, u16 seq, payload (at most 16 KiB)
//               flags: bit0 FROM_INITIATOR, bit1 MORE (the packet continues)
//   6 CLOSE     u32 conn, u8 reason       flags: bit0 FROM_INITIATOR
//               reason 5 (LINK): the sender dropped its link to the receiver;
//               one for each connection between the two, then one with conn 0
//   7 CREDIT    reserved
//   8 CONFIRM   u32 conn
//
// A call is CONNECT, ACCEPT and CONFIRM. The callee gives a connection to its
// guest only when the CONFIRM has come, that is when the caller still held it
// at the ACCEPT: a call that the caller gave up meanwhile (its guest dropped
// the link, cancelled, closed the socket) never reaches the other guest, as
// between two phones, where a call takes a second to set up and one given up
// in that time is never heard of. The flags say that each side knows the
// step: without them a call is CONNECT and ACCEPT, as it was.
//
// ANNOUNCE says who an emulator is. It is broadcast when the link comes up and
// when a guest starts, sent to each member that joins, and answered whenever
// it is news to the receiver: the first from that member, or one with another
// epoch. An epoch is one run of a guest; a new one means that the sender knows
// nothing of earlier connections, so the receiver closes its ends of them.
//
// A connection is named by (peer, which side opened it, conn). The relay is
// ordered and reliable, so there is no windowing: a connection whose guest
// leaves more than RX_LIMIT unread is reset, and so is one whose `seq` skips.
//
// Locking. Guest calls arrive on the Symbian OS thread with the kernel lock
// held and then take lock(). The link's drain thread and the guest timer
// thread take the kernel lock first and lock() second (see `guard`), which is
// also what completing a guest request requires. Destructors may run during a
// kernel wipeout with no kernel lock at all: they take lock() only, and
// complete() refuses to touch a request then.
#pragma once

#include <services/bluetooth/protocols/common.h>
#include <services/bluetooth/protocols/web/link.h>
#include <utils/reqsts.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace eka2l1 {
    class kernel_system;
}

namespace eka2l1::epoc::bt::web {
    enum : std::uint8_t {
        FRAME_MAGIC = 0xB7,
        FRAME_VERSION = 1,
        FRAME_HEADER_SIZE = 4,

        FRAME_ANNOUNCE = 1,
        FRAME_CONNECT = 2,
        FRAME_ACCEPT = 3,
        FRAME_REFUSE = 4,
        FRAME_DATA = 5,
        FRAME_CLOSE = 6,
        FRAME_CREDIT = 7,
        FRAME_CONFIRM = 8,

        FRAME_FLAG_FROM_INITIATOR = 1 << 0,
        FRAME_FLAG_MORE = 1 << 1,
        /// On ANNOUNCE: the sender's guest has an accept pending on a port
        /// that is not service discovery's. That is a game waiting for a
        /// connection: one that hosts and has room, or for a moment one that
        /// waits to be called back by its host. It is what the player is
        /// shown when a game asks which device to connect to.
        FRAME_FLAG_LISTENS = 1 << 2,
        /// On CONNECT: the caller confirms an ACCEPT with FRAME_CONFIRM before
        /// the connection is the listener's. On ACCEPT: confirm this one.
        FRAME_FLAG_CONFIRMS = 1 << 3
    };

    enum refuse_reason : std::uint8_t {
        REFUSE_NO_LISTENER = 1,
        REFUSE_WRONG_ADDRESS = 2,
        REFUSE_BUSY = 3
    };

    enum close_reason : std::uint8_t {
        CLOSE_NORMAL = 0, ///< The other side shut the socket down or closed it.
        CLOSE_RESET = 1, ///< Given up: a cancelled or timed-out connect, a listener that went away.
        CLOSE_OVERFLOW = 2,
        CLOSE_SEQUENCE = 3,
        CLOSE_UNKNOWN = 4, ///< Answer to a frame for a connection the receiver does not have.
        /// The sender dropped its whole link to the receiver (a guest's ACL
        /// disconnect). One for each connection the sender had with it, then
        /// one with connection number 0, which no connection has: the link
        /// itself. A build that does not know the reason takes the first kind
        /// for a broken connection and finds nothing for the second.
        CLOSE_LINK = 5
    };

    static constexpr std::size_t MAX_DATA_PAYLOAD = 16 * 1024;
    static constexpr std::size_t RX_LIMIT = 512 * 1024;
    static constexpr std::uint32_t MAX_QUEUED_CONNECTIONS = 8;
    static constexpr std::int64_t CONNECT_TIMEOUT_US = 20 * 1000 * 1000;
    /// How long a call for a port without a listener waits for one before it
    /// is refused (stack::handle_connect).
    static constexpr std::int64_t LISTEN_GRACE_US = 1500 * 1000;
    /// How long a call takes to leave when it has to bring up a link that is
    /// not there: see connect(). The caller's part of a link's setup.
    static constexpr std::int64_t LINK_PAGE_US = 500 * 1000;
    /// How long a call that its caller will not confirm takes to arrive when
    /// the two have to make a link again after one of them dropped it
    /// (stack::handle_connect): what LINK_PAGE_US and the confirmation are
    /// between two builds that have them.
    static constexpr std::int64_t LINK_SETUP_US = 300 * 1000;
    /// How long a link that the other side dropped is still there on this
    /// side: see handle_close(). Between two phones the one that drops a link
    /// sends LMP_detach and both keep the link for some poll intervals more,
    /// 75 to 150 ms with the usual interval, before they report it gone.
    static constexpr std::int64_t LINK_DETACH_US = 150 * 1000;
    /// How long a call that was answered may stay without its caller's CONFIRM.
    static constexpr std::int64_t CONFIRM_TIMEOUT_US = 5 * 1000 * 1000;
    static constexpr std::size_t MAX_WAITING_CALLS = 8;
    static constexpr std::size_t MAX_DETACHING_CONNECTIONS = 64;
    /// How long a change in whether the guest waits for a connection must last
    /// before the others are told (stack::listening_changed).
    static constexpr std::int64_t LISTENING_NEWS_US = 300 * 1000;
    static constexpr std::size_t MAX_EVENTS = 32;
    static constexpr std::size_t MAX_TRACE = 4096;
    static constexpr std::size_t TRACE_HEAD = 40;

    struct channel;
    struct listener;

    /// Whoever uses a channel: a guest socket, or the SDP client. Called with the locks held.
    class channel_owner {
    public:
        virtual ~channel_owner() = default;

        virtual void channel_opened(channel &chan) = 0;
        /// A connect did not get through. The channel is already gone from the stack.
        virtual void channel_failed(channel &chan, const int error) = 0;
        /// Data arrived, or the channel closed.
        virtual void channel_changed(channel &chan) = 0;
    };

    class listener_owner {
    public:
        virtual ~listener_owner() = default;

        /// A connection waits in the listener's queue. Called with the locks held.
        virtual void listener_ready(listener &lis) = 0;
    };

    struct channel {
        enum state_type {
            STATE_CONNECTING,
            STATE_OPEN,
            STATE_CLOSED
        };

        int peer = 0;
        bool initiator = false;
        std::uint32_t id = 0;

        std::uint16_t protocol = 0;
        std::uint16_t port = 0;
        bool packets = false; ///< L2CAP keeps packet boundaries; RFCOMM is a byte stream.

        state_type state = STATE_CONNECTING;
        int error = 0; ///< Why it closed: what a read past the queued data returns.
        device_address remote{};
        channel_owner *owner = nullptr;

        // Received and not yet read: whole packets, or chunks of the stream.
        std::deque<std::vector<std::uint8_t>> rx;
        std::size_t rx_offset = 0; ///< Bytes of rx.front() already read.
        std::size_t rx_queued = 0;
        std::size_t rx_limit = RX_LIMIT;
        std::vector<std::uint8_t> partial; ///< A packet whose last frame has not arrived.

        std::uint16_t tx_seq = 0;
        std::uint16_t rx_seq = 0;
        std::uint64_t tx_bytes = 0;
        std::uint64_t rx_bytes = 0;
        std::uint64_t timer = 0;
        bool called = false; ///< Ours, and its CONNECT has left: the peer may know it.
        bool detaching = false; ///< The peer dropped the link; it ends here when the link does (LINK_DETACH_US).

        /// Bytes that one read can return now: the next packet, or all of the stream.
        std::size_t readable() const;
    };

    struct listener {
        std::uint16_t protocol = 0;
        std::uint16_t port = 0;
        std::uint32_t backlog = 1;
        bool accepting = false; ///< The guest has an accept pending. For the diagnostics.
        listener_owner *owner = nullptr;

        std::deque<std::shared_ptr<channel>> queue;
    };

    struct peer_info {
        int id = 0;
        bool announced = false; ///< We have its address and name.
        bool linked = false; ///< A connection was made with it, and no side dropped the link since.
        bool listens = false; ///< Its guest waits to accept a game's connection (FRAME_FLAG_LISTENS).
        bool link_dropped = false; ///< One of the two dropped the link at some time in this run of its guest.
        std::uint64_t link_timer = 0; ///< Runs while a call of ours is bringing the link up.
        /// The connections of a link drop by the peer whose last frame has not come: which side opened each, and its number.
        std::vector<std::pair<bool, std::uint32_t>> detaching;
        std::uint32_t epoch = 0;
        device_address address{};
        std::string name;
    };

    struct diagnostics {
        struct peer {
            int id;
            bool announced;
            std::string address;
            std::string name;
            bool linked; ///< A connection was made with it and the link was not dropped since.
            bool listens; ///< Its guest waits to accept a game's connection.
        };

        struct listener_entry {
            std::string protocol;
            std::uint32_t port;
            std::uint32_t queued;
            bool accepting;
        };

        struct connection {
            int peer;
            std::uint32_t id;
            bool initiator;
            std::string protocol;
            std::uint32_t port;
            std::string state;
            std::uint64_t tx_bytes;
            std::uint64_t rx_bytes;
            std::uint64_t rx_queued;
        };

        struct event {
            std::uint64_t ms;
            std::string op;
            std::string protocol;
            std::uint32_t port;
            int peer;
            int result;
        };

        /// One socket call of the guest, its completion, or an event (GET /v1/net/trace).
        /// The counters say that bytes crossed; this says when the guest asked
        /// for them and when it got them, which is what a game that runs in
        /// step with the other player's depends on.
        struct call {
            std::uint64_t seq = 0; ///< Counts every call since the stack was made: what a reader continues from.
            std::uint64_t us = 0; ///< Host time since the stack was made.
            std::uint64_t guest_us = 0; ///< The guest's clock at that moment.
            const char *op = "";
            std::uint16_t protocol = 0;
            std::uint32_t port = 0;
            std::uint32_t asked = 0; ///< Bytes asked for, or the option or command.
            std::int64_t arg = 0; ///< Flags, the level, or a read's completion code.
            std::int64_t result = 0; ///< Bytes moved, the value, or the error.
            std::uint8_t head_size = 0;
            std::array<std::uint8_t, TRACE_HEAD> head{}; ///< The first bytes that were sent or read.
        };

        struct counters {
            std::uint64_t frames_in = 0;
            std::uint64_t frames_out = 0;
            std::uint64_t bad_frames = 0;
            std::uint64_t seq_errors = 0;
            std::uint64_t connects_in = 0;
            std::uint64_t connects_out = 0;
            std::uint64_t refused = 0;
            std::uint64_t inquiries = 0;
            std::uint64_t selections = 0;
            std::uint64_t sdp_queries = 0;
        };

        std::uint64_t frames_dropped = 0; ///< Frames the link threw away for want of room.

        bool attached = false; ///< A guest is running and has a Bluetooth stack.
        bool thread = false; ///< The link's drain thread exists.
        link_state link;
        std::string address;
        std::string name; ///< The device's Bluetooth name, as the others are told it.

        std::vector<peer> peers;
        std::vector<listener_entry> listeners;
        std::vector<connection> connections;
        std::vector<event> events;
        counters totals;

        bool want_calls = false; ///< Ask diagnose() for `calls` too.
        std::vector<call> calls;
    };

    std::string address_to_string(const device_address &addr);
    const char *protocol_name(const std::uint16_t protocol);

    class stack : public link_handler {
    private:
        struct timer {
            std::uint64_t id;
            std::function<void()> fire;
        };

        std::mutex mutex_;
        kernel_system *kern_ = nullptr;
        bool attached_ = false;
        bool dead_ = false;

        device_address address_{};
        std::u16string device_name_; ///< The name the device has by itself.
        std::u16string guest_name_; ///< The name the guest gave it, when `guest_named_`.
        bool guest_named_ = false;
        std::vector<std::u16string> given_names_; ///< Every name the guest may have read: the device's, and the player's in each room.
        std::uint32_t epoch_ = 0;
        std::uint32_t conn_counter_ = 0;

        link_state link_;
        std::vector<peer_info> peers_;
        std::vector<std::shared_ptr<channel>> channels_;
        std::vector<std::shared_ptr<listener>> listeners_;
        std::vector<timer> timers_;
        int timer_event_ = -1;

        /// A call that has not reached a listener: the link for it is still
        /// being made (`setting_up`), or nobody listens on its port yet.
        struct waiting_call {
            int peer;
            std::uint32_t conn;
            std::uint16_t protocol;
            std::uint16_t port;
            std::uint64_t timer;
            bool setting_up = false;
            bool confirms = false; ///< The caller will confirm an ACCEPT.
        };

        std::vector<waiting_call> waiting_calls_;
        bool announced_listening_ = false; ///< What the last ANNOUNCE to everybody said of listening().
        bool listening_last_ = false; ///< listening() as last seen, and since when.
        std::chrono::steady_clock::time_point listening_since_{};
        std::uint64_t listening_timer_ = 0; ///< Runs while a change of listening() waits to be announced.

        std::deque<diagnostics::event> events_;
        std::vector<diagnostics::call> calls_; ///< A ring of MAX_TRACE entries.
        std::size_t calls_next_ = 0;
        std::uint64_t calls_total_ = 0;
        diagnostics::counters totals_;
        std::chrono::steady_clock::time_point born_;

        peer_info *find_peer(const int id);
        peer_info &add_peer(const int id);
        std::shared_ptr<channel> find_channel(const int peer, const bool initiator, const std::uint32_t id);
        void forget(const channel &chan);
        void unqueue(const std::shared_ptr<channel> &chan);

        std::u16string room_name() const;
        std::string announced_name() const;
        void remember_given_name(const std::u16string &name);
        void send_announce(const int dst);
        bool listening() const;
        void listening_news();
        void send_control(const int dst, const std::uint8_t type, const std::uint8_t flags, const std::uint32_t conn,
            const std::uint8_t *body, const std::size_t body_size);
        void send_close(const channel &chan, const close_reason reason);
        bool emit(const int dst, const std::vector<std::uint8_t> &frame);

        /// Close a channel from our side of things and tell whoever holds it.
        /// `stays_queued`: one that the guest has not accepted yet waits for
        /// its accept all the same, as one that the other side closed does.
        void drop(const std::shared_ptr<channel> &chan, const int error, const bool keep_data, const bool stays_queued = false);
        void drop_peer(const int id);
        void drop_everything();

        void set_linked(const int peer, const bool linked);
        /// The calls of ours to a peer that wait for the link leave, in the order they were made.
        void place_waiting_calls(const int peer);
        void refuse_call(const int src, const std::uint32_t conn, const std::uint16_t protocol, const std::uint16_t port,
            const std::uint8_t reason);
        void admit_call(const std::shared_ptr<listener> &lis, const int src, const std::uint32_t conn, const bool confirms);
        /// A call is in: it goes to its listener's queue, for the guest to accept.
        void seat_call(const std::shared_ptr<listener> &lis, const std::shared_ptr<channel> &chan);
        std::shared_ptr<listener> find_listener(const std::uint16_t protocol, const std::uint16_t port);
        /// Send the CONNECT of a call of ours and start waiting for its answer.
        /// False when it could not be sent.
        bool place_call(const std::shared_ptr<channel> &chan);
        void call_arrived(const int src, const std::uint32_t conn, const std::uint16_t protocol, const std::uint16_t port,
            const bool confirms);
        void admit_waiting_calls(const std::uint16_t protocol, const std::uint16_t port);
        void end_waiting_calls(const int peer);
        bool end_waiting_call(const int peer, const std::uint32_t conn);

        void handle_announce(const int src, const std::uint8_t flags, const std::uint8_t *body, const std::size_t size);
        void handle_connect(const int src, const std::uint8_t flags, const std::uint8_t *body, const std::size_t size);
        void handle_accept(const int src, const std::uint8_t flags, const std::uint8_t *body, const std::size_t size);
        void handle_confirm(const int src, const std::uint8_t *body, const std::size_t size);
        void handle_refuse(const int src, const std::uint8_t *body, const std::size_t size);
        void handle_data(const int src, const std::uint8_t flags, const std::uint8_t *body, const std::size_t size);
        void handle_close(const int src, const std::uint8_t flags, const std::uint8_t *body, const std::size_t size);
        /// What a CLOSE does to the connection it names.
        void apply_close(const int src, const bool we_initiated, const std::uint32_t conn, const std::uint8_t reason);
        /// The end of a link that the peer dropped: these connections, then the link.
        void apply_link_drop(const int src, const std::vector<std::pair<bool, std::uint32_t>> &connections);
        /// Stop the peer's link timer when no call of ours waits for the link any more.
        void settle_link_timer(const int peer);

    public:
        /// The kernel lock, then the stack's. For every thread but the guest's own.
        struct guard {
            kernel_system *kern_;
            std::unique_lock<std::mutex> lock_;

            explicit guard(stack &stk);
            ~guard();
        };

        explicit stack(const device_address &address);
        ~stack() override;

        /// Start taking traffic. `kern` is the kernel whose lock guards guest requests.
        void attach(kernel_system *kern);

        /// Stop for good: nothing is delivered or completed after this returns. The
        /// object itself stays valid for the sockets that still point at it.
        void shutdown();

        std::mutex &lock() {
            return mutex_;
        }

        // Everything from here to diagnose() is called with lock() held.

        /// Complete a guest request, unless the guest is being torn down or the
        /// requesting thread is gone. Always leaves `info` empty.
        void complete(epoc::notify_info &info, const int code);
        bool can_complete(const epoc::notify_info &info) const;

        void note(const char *op, const std::uint16_t protocol, const std::uint32_t port, const int peer, const int result);

        /// Record a socket call for GET /v1/net/trace. `op` is a literal; `data` is
        /// what was sent or read, of which the first TRACE_HEAD bytes are kept.
        void trace(const char *op, const std::uint16_t protocol, const std::uint32_t port, const std::uint32_t asked,
            const std::int64_t arg, const std::int64_t result, const std::uint8_t *data = nullptr, const std::size_t size = 0);

        diagnostics::counters &totals() {
            return totals_;
        }

        const device_address &address() const {
            return address_;
        }

        bool link_up() const {
            return link_.up && !dead_;
        }

        /// False once shutdown() ran, which is when the midman went away.
        bool alive() const {
            return !dead_;
        }

        /// The device's Bluetooth name. A phone has one: the guest reads it,
        /// the guest may change it, and a search by another phone shows it.
        ///
        /// Until the guest sets a name, it is the name the player has in the
        /// room, or the device's own outside one. A name the guest sets stays,
        /// whatever happens to the link after, because games put things in it
        /// that the other side looks for: Call of Duty hosts under its UID
        /// followed by the name it read, Ashen does the same once when it
        /// starts, and both join only a device named so.
        ///
        /// What the others are told is that name with one change: where it
        /// ends with a name the guest was given (the device's, or the
        /// player's in a room), that end is the player's name in the room
        /// now. A game that read "EKA2L1" before its player entered a room as
        /// Ann and hosts as "101fd3f5EKA2L1" is announced as "101fd3f5Ann",
        /// so the other player's list says Ann. The guest itself reads back
        /// exactly what it set.
        void set_device_name(const std::u16string &name);
        bool set_name(const std::u16string &name); ///< By the guest. Returns whether it changed.
        std::u16string local_name() const;

        std::vector<peer_info> announced_peers() const;
        const peer_info *peer_by_address(const device_address &addr) const;

        std::shared_ptr<listener> listen(const std::uint16_t protocol, const std::uint16_t port,
            const std::uint32_t backlog, listener_owner *owner, int &error);
        void unlisten(const std::shared_ptr<listener> &lis);

        /// Call a listener of the device at `addr`. With a link to it the call
        /// leaves at once. Without one the link has to come up first, which
        /// between two phones takes a second or more (the other phone is paged)
        /// and here LINK_PAGE_US: the call leaves after that, and calls made
        /// meanwhile leave with it, or sooner when the link comes up by a call
        /// of the other side. Programs count on that time: ONE's host
        /// calls a challenger back and asks for the link to be dropped in the
        /// same breath, which a phone refuses while the link is coming up.
        std::shared_ptr<channel> connect(const device_address &addr, const std::uint16_t protocol,
            const std::uint16_t port, channel_owner *owner, int &error);

        /// Send as one packet (L2CAP) or as part of the stream. Returns an error code.
        int send(channel &chan, const std::uint8_t *data, const std::size_t size);

        /// Take up to `size` bytes off the channel. For a packet channel, at most the
        /// rest of the current packet; `remainder` is what is then left of it.
        std::size_t read(channel &chan, std::uint8_t *dest, const std::size_t size, std::size_t *remainder = nullptr);

        /// Throw away what is left of the packet a read has started on.
        void skip_packet(channel &chan);

        /// The holder is finished with the channel. Tells the peer if it was open.
        void release(const std::shared_ptr<channel> &chan, const close_reason reason);

        /// A listener appeared or went, or an accept on one began or ended:
        /// the others are told whether this guest waits for a connection
        /// (FRAME_FLAG_LISTENS), a moment later and only when that changed.
        void listening_changed();

        /// The guest's KLMDisconnectACL: drop the link with the device at
        /// `addr`, as a phone drops the radio link under every L2CAP and RFCOMM
        /// connection to it. A link is there from the first connection made
        /// with a peer, in either direction, until one of the two drops it or
        /// the peer goes; a phone also drops one that was idle for a while,
        /// which is not done here. Every connection with the peer ends with
        /// KErrDisconnected on both sides: pending reads complete with it,
        /// later reads and writes get it, and so does a call of ours on that
        /// link that was not answered yet. Listeners stay, here and there.
        ///
        /// As the phone's stack answers: KErrNotFound when there is no link
        /// with such a device, and KErrCouldNotDisconnect when a call of ours
        /// is only bringing the link up, which then goes on undisturbed. A
        /// call that has left and is not answered yet counts as a link: the
        /// phone has one by then.
        int disconnect_link(const device_address &addr);

        std::uint64_t start_timer(const std::int64_t microseconds, std::function<void()> fire);
        void stop_timer(std::uint64_t &id);

        /// Takes lock() itself.
        void diagnose(diagnostics &out);

        void on_link(const link_state &state, const bool restarted) override;
        void on_peer(const int id, const bool present) override;
        void on_frame(const int src, const std::uint8_t *data, const std::size_t size) override;
        void on_timer(const std::uint64_t id) override;
        void on_overflow() override;
    };
}
