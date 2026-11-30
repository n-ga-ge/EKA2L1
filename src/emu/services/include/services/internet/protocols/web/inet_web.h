// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The guest's TCP and UDP sockets in a browser build. Upstream opens a host
// socket for each guest socket (socket.cpp, over libuv); a page has none, so
// here the page carries the traffic: a TCP connection is an open, data and an
// end, a UDP datagram is one message, and each names the host the guest asked
// for by name. What answers is the page's business (shell/inet.js): services
// it registered for a name and a port, or a refusal.
//
// The names: the resolver gives every name an address of its own in 10.0.0.0/8
// (the same name always the same address, derived from the name) and keeps the
// pair, so a connect or a datagram to that address is told to the page by the
// name. A literal IPv4 address stays itself and reaches the page as text.
//
// Threads and locks, as for Bluetooth (docs/multiplayer.md#threads-and-locks):
// the page calls the exports (web/src/inet.cpp) on its main thread, and they
// only copy into the hub's queue. A drain thread, started by the first such
// call, takes the kernel lock (never waiting for it while it could be gone),
// finds the socket and hands the event to it. The guest's own calls come on its
// thread with the kernel lock held. The hub's mutex is taken after the kernel
// lock, briefly, and no socket method runs while it is held.
#pragma once

#include <services/internet/protocols/common.h>
#include <services/internet/protocols/inet.h>
#include <services/socket/host.h>
#include <services/socket/protocol.h>
#include <services/socket/socket.h>

#include <utils/reqsts.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace eka2l1 {
    class kernel_system;
    class socket_server;
    struct protocol_description;
}

namespace eka2l1::epoc::internet::web {
    class web_inet_socket;

    /// What the emulator tells the page. The emitter is installed by the frontend.
    enum page_op : int {
        PAGE_OP_OPEN = 1, ///< A TCP socket connects to host:port. The page answers with accept(id, ok).
        PAGE_OP_DATA = 2, ///< Bytes the guest sent on a TCP connection.
        PAGE_OP_END = 3, ///< The guest will send no more on that connection (shutdown of its output).
        PAGE_OP_CLOSE = 4, ///< The socket is gone (TCP or UDP): forget it.
        PAGE_OP_DATAGRAM = 5 ///< A UDP datagram the guest sent to host:port.
    };

    using page_emitter = void (*)(int op, std::uint32_t id, const char *host, int port, const std::uint8_t *data, std::size_t size);

    /// The phone's own address on its made-up network, and the network of the names.
    static constexpr std::uint32_t PHONE_ADDRESS = 0x0A000002; ///< 10.0.0.2
    static constexpr std::uint32_t NAME_NETWORK = 0x0A000000; ///< 10.0.0.0/8; names avoid 10.0.x.x

    struct diagnostics {
        struct socket_entry {
            std::uint32_t id = 0;
            const char *proto = "";
            const char *state = "";
            std::string host;
            std::uint32_t address = 0;
            std::uint32_t port = 0;
            std::uint32_t local_port = 0;
            std::uint64_t tx_bytes = 0;
            std::uint64_t rx_bytes = 0;
            std::uint64_t tx_datagrams = 0;
            std::uint64_t rx_datagrams = 0;
            std::uint64_t queued = 0;
            int error = 0;
            bool reuse = false; ///< KSoReuseAddr: shares its port with others that set it.
        };

        struct name_entry {
            std::string name;
            std::uint32_t address = 0;
            std::uint64_t lookups = 0;
        };

        struct call {
            std::uint64_t seq = 0;
            std::uint64_t us = 0;
            const char *op = "";
            const char *proto = "";
            std::uint32_t id = 0;
            std::string where; ///< host:port, or the name looked up
            std::int64_t asked = 0;
            std::int64_t arg = 0;
            std::int64_t result = 0;
            std::uint8_t head[16];
            std::size_t head_size = 0;
        };

        bool want_calls = false;
        bool attached = false;
        bool thread = false;
        std::vector<socket_entry> sockets;
        std::vector<name_entry> names;
        std::vector<call> calls;

        struct {
            std::uint64_t lookups = 0;
            std::uint64_t opens = 0;
            std::uint64_t accepted = 0;
            std::uint64_t refused = 0;
            std::uint64_t tx_bytes = 0;
            std::uint64_t rx_bytes = 0;
            std::uint64_t tx_datagrams = 0;
            std::uint64_t rx_datagrams = 0;
            std::uint64_t dropped = 0; ///< Page events thrown away: a full queue, or no such socket.
        } totals;
    };

    /**
     * @brief The emulator's end of the page's internet: names, sockets, the queue from the page.
     *
     * One for the life of the process. Guests come and go (attach, detach).
     */
    class hub {
    public:
        static constexpr std::size_t MAX_DATA_SIZE = 65536; ///< One call from the page.
        static constexpr std::size_t MAX_QUEUED_BYTES = 8 * 1024 * 1024;
        static constexpr std::size_t MAX_CALLS = 512; ///< Lines kept for /v1/inet/trace.
        static constexpr std::size_t MAX_HOST_SIZE = 253;

    private:
        enum event_type {
            EVENT_ACCEPT,
            EVENT_DATA,
            EVENT_END,
            EVENT_DATAGRAM
        };

        struct event {
            event_type type;
            std::uint32_t id = 0;
            bool ok = false;
            std::string host;
            std::uint32_t port = 0;
            std::vector<std::uint8_t> data;
        };

        struct entry {
            web_inet_socket *sock = nullptr;
            diagnostics::socket_entry info;
        };

        // The page's queue. Held for a copy and a push.
        std::mutex queue_mutex_;
        std::condition_variable queue_signal_;
        std::deque<event> queue_;
        std::size_t queued_bytes_ = 0;
        bool thread_started_ = false;

        // Everything else. Taken after the kernel lock, if that is taken at all.
        std::mutex mutex_;
        std::condition_variable idle_;
        kernel_system *kern_ = nullptr;
        int attached_ = 0;
        int in_flight_ = 0;
        std::uint32_t next_id_ = 1;
        std::map<std::uint32_t, entry> sockets_;
        std::map<std::string, std::uint32_t> by_name_;
        std::map<std::uint32_t, std::string> by_address_;
        std::map<std::uint32_t, std::uint64_t> lookups_;
        std::deque<diagnostics::call> calls_;
        std::uint64_t calls_total_ = 0;
        decltype(diagnostics::totals) totals_;
        std::chrono::steady_clock::time_point born_ = std::chrono::steady_clock::now();

        std::atomic<page_emitter> emitter_{ nullptr };

        void push(event &&evt);
        void drain();
        void handle(event &evt);
        void trace_locked(const char *op, const char *proto, std::uint32_t id, const std::string &where, std::int64_t asked,
            std::int64_t arg, std::int64_t result, const std::uint8_t *data, std::size_t size);

    public:
        static hub &get();

        void set_emitter(page_emitter fn) {
            emitter_ = fn;
        }

        // From the page's main thread: copy, queue, return.
        void post_accept(std::uint32_t id, bool ok);
        void post_data(std::uint32_t id, const void *data, int size);
        void post_end(std::uint32_t id);
        void post_datagram(std::uint32_t id, const char *host, int port, const void *data, int size);

        /// A guest's socket server came up with this kernel, or went.
        void attach(kernel_system *kern);
        void detach(kernel_system *kern);

        // With the kernel lock held (the guest's thread, or the drain thread).
        std::uint32_t add_socket(web_inet_socket *sock, const char *proto);
        void remove_socket(std::uint32_t id);
        void update(std::uint32_t id, const char *state, const std::string &host, std::uint32_t address, std::uint32_t port,
            std::uint32_t local_port, std::uint64_t queued, int error, bool reuse);
        void count(std::uint32_t id, std::uint64_t tx_bytes, std::uint64_t rx_bytes, std::uint64_t tx_datagrams,
            std::uint64_t rx_datagrams);
        void count_open(bool accepted, bool refused);

        /// Is this local port taken by another socket of the protocol? `reuse` sockets share.
        bool port_taken(const char *proto, std::uint32_t port, std::uint32_t except_id, bool reuse);
        std::uint32_t free_port(const char *proto);

        /// The address of a name (made up the first time), or of a literal IPv4 address.
        std::uint32_t resolve(const std::string &name);
        /// The name an address stands for: the one it was made up for, or the address as text.
        std::string name_of(std::uint32_t address);
        std::optional<std::string> known_name(std::uint32_t address);

        void trace(const char *op, const char *proto, std::uint32_t id, const std::string &where, std::int64_t asked,
            std::int64_t arg, std::int64_t result, const std::uint8_t *data = nullptr, std::size_t size = 0);

        /// Hands one message to the page. False when no page listens.
        bool emit(page_op op, std::uint32_t id, const std::string &host, std::uint32_t port, const std::uint8_t *data,
            std::size_t size);

        void diagnose(diagnostics &out);
    };

    /// Normalises a name as the page matches it: trimmed, lower case.
    std::string clean_host(const std::string &name);
    /// An address as dotted text, from the host-order number TInetAddr keeps.
    std::string dotted(std::uint32_t address);
    /// A literal IPv4 address, or nothing.
    std::optional<std::uint32_t> parse_dotted(const std::string &text);

    class web_inet_protocol;

    class web_inet_resolver : public epoc::socket::host_resolver {
    private:
        web_inet_protocol *papa_;
        std::uint32_t family_;

    public:
        explicit web_inet_resolver(web_inet_protocol *papa, std::uint32_t family);

        std::u16string host_name() const override;
        bool host_name(const std::u16string &name) override;

        void get_by_address(epoc::socket::saddress &addr, epoc::socket::name_entry *result, epoc::notify_info &complete_info) override;
        void get_by_name(epoc::socket::name_entry *supply_and_result, epoc::notify_info &complete_info) override;
        void next(epoc::socket::name_entry *result, epoc::notify_info &complete_info) override;
    };

    class web_inet_protocol : public epoc::socket::protocol {
    private:
        kernel_system *kern_;
        std::uint32_t protocol_id_;

    public:
        explicit web_inet_protocol(kernel_system *kern, bool oldarch, std::uint32_t protocol_id);
        ~web_inet_protocol() override;

        std::u16string name() const override {
            return protocol_id_ == INET_TCP_PROTOCOL_ID ? u"tcp" : u"udp";
        }

        std::vector<std::uint32_t> family_ids() const override {
            return { INET_ADDRESS_FAMILY, INET6_ADDRESS_FAMILY };
        }

        std::vector<std::uint32_t> supported_ids() const override {
            return { protocol_id_ };
        }

        std::uint32_t sock_type() const override {
            return protocol_id_ == INET_TCP_PROTOCOL_ID ? epoc::socket::socket_type_stream : epoc::socket::socket_type_datagram;
        }

        std::int32_t message_size() const override {
            return protocol_id_ == INET_TCP_PROTOCOL_ID ? epoc::socket::SOCKET_MESSAGE_SIZE_IS_STREAM : 65507;
        }

        epoc::version ver() const override {
            epoc::version v;
            v.major = 0;
            v.minor = 0;
            v.build = 1;
            return v;
        }

        epoc::socket::byte_order get_byte_order() const override {
            return epoc::socket::byte_order_little_endian;
        }

        std::unique_ptr<epoc::socket::socket> make_socket(std::uint32_t family_id, std::uint32_t protocol_id,
            epoc::socket::socket_type sock_type) override;

        std::unique_ptr<epoc::socket::net_database> make_net_database(std::uint32_t, std::uint32_t) override {
            return nullptr;
        }

        std::unique_ptr<epoc::socket::host_resolver> make_host_resolver(std::uint32_t family_id, std::uint32_t) override {
            return std::make_unique<web_inet_resolver>(this, family_id);
        }

        kernel_system *kernel() const {
            return kern_;
        }

        std::uint32_t protocol_id() const {
            return protocol_id_;
        }
    };

    /**
     * @brief A guest TCP or UDP socket whose far end is the page.
     *
     * Every method runs with the kernel lock held: the guest's calls on its own
     * thread, the page's events (on_*) on the hub's drain thread.
     */
    class web_inet_socket : public epoc::socket::socket {
    private:
        enum tcp_state {
            TCP_IDLE,
            TCP_CONNECTING,
            TCP_OPEN,
            TCP_REFUSED,
            TCP_CLOSED
        };

        struct datagram {
            std::uint32_t address;
            std::uint32_t port;
            std::vector<std::uint8_t> data;
        };

        struct receive_request {
            epoc::notify_info info;
            std::uint8_t *data = nullptr;
            std::uint32_t size = 0;
            std::uint32_t *received = nullptr;
            epoc::socket::saddress *addr = nullptr;
            bool one_or_more = false;
            epoc::socket::receive_done_callback done;
        };

        web_inet_protocol *papa_;
        kernel_system *kern_;
        bool tcp_;
        std::uint32_t family_;
        std::uint32_t id_ = 0;

        tcp_state state_ = TCP_IDLE;
        bool non_blocking_ = false;
        bool reuse_addr_ = false;
        bool peer_ended_ = false; ///< The page ended its side: what is queued is all there will be.
        bool we_ended_ = false; ///< The guest shut down its output.
        bool input_stopped_ = false;
        int last_error_ = 0;

        std::uint32_t local_port_ = 0;
        bool bound_ = false;
        bool has_remote_ = false;
        std::uint32_t remote_address_ = 0;
        std::uint32_t remote_port_ = 0;
        std::string remote_host_;

        std::deque<std::uint8_t> stream_;
        std::deque<datagram> datagrams_;
        std::size_t datagram_bytes_ = 0;

        std::uint64_t tx_bytes_ = 0;
        std::uint64_t rx_bytes_ = 0;
        std::uint64_t tx_datagrams_ = 0;
        std::uint64_t rx_datagrams_ = 0;

        epoc::notify_info connect_info_;
        receive_request receive_;
        epoc::notify_info select_info_;
        std::uint8_t *select_buffer_ = nullptr;
        std::uint32_t select_events_ = 0;

        bool interfaces_started_ = false;
        bool interface_given_ = false;

        const char *proto() const {
            return tcp_ ? "tcp" : "udp";
        }

        const char *state_name() const;
        bool can_complete(const epoc::notify_info &info) const;
        void complete(epoc::notify_info &info, int code);
        void publish();
        std::uint32_t poll_status() const;
        std::uint32_t bytes_available() const;
        void check_select();
        bool try_receive();
        void finish_receive(int code, std::int64_t length);
        std::string where() const;
        int ensure_bound();
        void fill_address(epoc::socket::saddress &addr, std::uint32_t address, std::uint32_t port, std::uint32_t *length = nullptr) const;
        bool target_of(const epoc::socket::saddress &addr, std::uint32_t &address, std::uint32_t &port, std::string &host) const;

    public:
        explicit web_inet_socket(web_inet_protocol *papa, std::uint32_t family, bool tcp);
        ~web_inet_socket() override;

        std::uint32_t id() const {
            return id_;
        }

        // The page, on the drain thread.
        void on_accept(bool ok);
        void on_data(const std::uint8_t *data, std::size_t size);
        void on_end();
        void on_datagram(const std::string &host, std::uint32_t port, const std::uint8_t *data, std::size_t size);

        // The guest.
        bool info(protocol_description &description) const override;
        std::size_t get_option(std::uint32_t option_id, std::uint32_t option_family, std::uint8_t *buffer,
            std::size_t avail_size) override;
        bool set_option(std::uint32_t option_id, std::uint32_t option_family, std::uint8_t *buffer,
            std::size_t avail_size) override;
        void ioctl(std::uint32_t command, epoc::notify_info &complete_info, std::uint8_t *buffer, std::size_t available_size,
            std::size_t max_buffer_size, std::uint32_t level) override;
        void cancel_ioctl() override;
        void bind(const epoc::socket::saddress &addr, epoc::notify_info &info) override;
        void bind_callback(const epoc::socket::saddress &addr, std::function<void(int)> callback) override;
        void connect(const epoc::socket::saddress &addr, epoc::notify_info &info) override;
        std::int32_t local_name(epoc::socket::saddress &result, std::uint32_t &result_len) override;
        std::int32_t remote_name(epoc::socket::saddress &result, std::uint32_t &result_len) override;
        void send(const std::uint8_t *data, std::uint32_t data_size, std::uint32_t *sent_size, const epoc::socket::saddress *addr,
            std::uint32_t flags, epoc::notify_info &complete_info) override;
        void receive(std::uint8_t *data, std::uint32_t data_size, std::uint32_t *recv_size, epoc::socket::saddress *addr,
            std::uint32_t flags, epoc::notify_info &complete_info, epoc::socket::receive_done_callback done_callback) override;
        std::int32_t listen(std::uint32_t backlog) override;
        void accept(std::unique_ptr<epoc::socket::socket> *pending_sock, epoc::notify_info &complete_info) override;
        void shutdown(epoc::notify_info &complete_info, int reason) override;
        void cancel_receive() override;
        void cancel_send() override;
        void cancel_connect() override;
        void cancel_accept() override;
    };

    /// In place of add_internet_stack_protocols' libuv protocols.
    void add_protocols(socket_server *sock, bool oldarch);
}
