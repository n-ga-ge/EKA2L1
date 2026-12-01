// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The guest's TCP and UDP sockets and its host resolver, with the page as the
// far end. See inet_web.h.

#include <services/internet/protocols/web/inet_web.h>
#include <services/socket/server.h>

#include <common/log.h>
#include <kernel/kernel.h>
#include <utils/des.h>
#include <utils/err.h>

#include <algorithm>
#include <cstring>

namespace eka2l1::epoc::internet::web {
    namespace {
        // RSocket::TShutdown
        enum {
            SHUTDOWN_NORMAL = 0,
            SHUTDOWN_STOP_INPUT = 1,
            SHUTDOWN_STOP_OUTPUT = 2,
            SHUTDOWN_IMMEDIATE = 3
        };

        // KSOSendBuf, KSORecvBuf in KSOLSocket
        constexpr std::uint32_t SOCKET_OPTION_ID_SEND_BUF = 2;
        constexpr std::uint32_t SOCKET_OPTION_ID_RECV_BUF = 3;
        constexpr std::uint32_t BUFFER_SIZE = 65536;

        // What the guest may have queued before it reads, beyond which the page
        // is told the connection is gone: a guest that stopped reading.
        constexpr std::size_t MAX_STREAM_QUEUE = 4 * 1024 * 1024;
        constexpr std::size_t MAX_DATAGRAM_QUEUE = 1024 * 1024;
        constexpr std::size_t MAX_DATAGRAMS = 512;

        void put_value(std::uint8_t *buffer, const std::uint32_t value) {
            std::memcpy(buffer, &value, sizeof(value));
        }
    }

    // ---------------------------------------------------------------- protocol

    web_inet_protocol::web_inet_protocol(kernel_system *kern, const bool oldarch, const std::uint32_t protocol_id)
        : epoc::socket::protocol(oldarch)
        , kern_(kern)
        , protocol_id_(protocol_id) {
        hub::get().attach(kern_);
    }

    web_inet_protocol::~web_inet_protocol() {
        hub::get().detach(kern_);
    }

    std::unique_ptr<epoc::socket::socket> web_inet_protocol::make_socket(const std::uint32_t family_id,
        const std::uint32_t protocol_id, const epoc::socket::socket_type sock_type) {
        const bool tcp = (protocol_id == INET_TCP_PROTOCOL_ID);
        if ((tcp && (sock_type != epoc::socket::socket_type_stream))
            || (!tcp && ((protocol_id != INET_UDP_PROTOCOL_ID) || (sock_type != epoc::socket::socket_type_datagram)))) {
            LOG_ERROR(SERVICE_INTERNET, "A socket of type {} with protocol {} is not supported", static_cast<int>(sock_type), protocol_id);
            return nullptr;
        }

        return std::make_unique<web_inet_socket>(this, family_id, tcp);
    }

    void add_protocols(socket_server *sock, const bool oldarch) {
        for (const auto id : { INET_TCP_PROTOCOL_ID, INET_UDP_PROTOCOL_ID }) {
            std::unique_ptr<epoc::socket::protocol> pr = std::make_unique<web_inet_protocol>(
                sock->get_kernel_object_owner(), oldarch, id);

            if (!sock->add_protocol(pr)) {
                LOG_ERROR(SERVICE_INTERNET, "Failed to add the page's internet protocol");
            }
        }
    }

    // ---------------------------------------------------------------- resolver

    web_inet_resolver::web_inet_resolver(web_inet_protocol *papa, const std::uint32_t family)
        : papa_(papa)
        , family_(family) {
    }

    std::u16string web_inet_resolver::host_name() const {
        return u"localhost";
    }

    bool web_inet_resolver::host_name(const std::u16string &name) {
        return true;
    }

    static void fill_inet_address(epoc::socket::saddress &addr, const std::uint32_t address, const std::uint32_t port,
        std::uint32_t *length, const bool for_descriptor) {
        std::memset(addr.user_data_, 0, sizeof(addr.user_data_));
        addr.family_ = INET_ADDRESS_FAMILY;
        addr.port_ = port;
        *static_cast<sinet_address &>(addr).addr_long() = address;

        if (length) {
            if (for_descriptor) {
                epoc::set_descriptor_length_variable(*length, sinet_address::DATA_SIZE);
            } else {
                *length = sinet_address::DATA_SIZE;
            }
        }
    }

    void web_inet_resolver::get_by_name(epoc::socket::name_entry *supply_and_result, epoc::notify_info &complete_info) {
        hub &h = hub::get();
        const std::string asked = common::ucs2_to_utf8(supply_and_result->name_.to_std_string(nullptr));
        const std::string name = clean_host(asked);

        if (name.empty()) {
            h.trace("resolve", "", 0, asked, 0, 0, epoc::error_not_found);
            complete_info.complete(epoc::error_not_found);
            return;
        }

        const std::uint32_t address = h.resolve(name);
        fill_inet_address(supply_and_result->addr_, address, 0, &supply_and_result->length_, true);
        supply_and_result->flags_ = 0;

        h.trace("resolve", "", 0, name, 0, 0, address);
        LOG_INFO(SERVICE_INTERNET, "{} is {} for the page", name, dotted(address));
        complete_info.complete(epoc::error_none);
    }

    void web_inet_resolver::get_by_address(epoc::socket::saddress &addr, epoc::socket::name_entry *result,
        epoc::notify_info &complete_info) {
        hub &h = hub::get();
        const std::uint32_t address = *static_cast<sinet_address &>(addr).addr_long();
        const auto name = (addr.family_ == INET_ADDRESS_FAMILY) ? h.known_name(address) : std::nullopt;

        h.trace("resolve-address", "", 0, dotted(address), 0, 0, name ? 0 : epoc::error_not_found);
        if (!name) {
            complete_info.complete(epoc::error_not_found);
            return;
        }

        result->name_.assign(nullptr, common::utf8_to_ucs2(*name));
        fill_inet_address(result->addr_, address, 0, &result->length_, true);
        result->flags_ = 0;
        complete_info.complete(epoc::error_none);
    }

    void web_inet_resolver::next(epoc::socket::name_entry *result, epoc::notify_info &complete_info) {
        // Every name has the one address.
        complete_info.complete(epoc::error_eof);
    }

    // ---------------------------------------------------------------- socket

    web_inet_socket::web_inet_socket(web_inet_protocol *papa, const std::uint32_t family, const bool tcp)
        : papa_(papa)
        , kern_(papa->kernel())
        , tcp_(tcp)
        , family_(family) {
        id_ = hub::get().add_socket(this, proto());
        hub::get().trace("open", proto(), id_, std::string(), family, 0, 0);
        publish();
    }

    web_inet_socket::~web_inet_socket() {
        hub &h = hub::get();

        // The guest closed it: what still waits gets nothing, and the page lets go.
        const bool told = tcp_ ? ((state_ == TCP_CONNECTING) || (state_ == TCP_OPEN)) : bound_;
        if (told) {
            h.emit(PAGE_OP_CLOSE, id_, remote_host_, remote_port_, nullptr, 0);
        }

        h.trace("close", proto(), id_, where(), 0, 0, told ? 1 : 0);
        h.remove_socket(id_);
    }

    const char *web_inet_socket::state_name() const {
        if (!tcp_) {
            return bound_ ? "bound" : "open";
        }

        switch (state_) {
        case TCP_IDLE:
            return "idle";
        case TCP_CONNECTING:
            return "connecting";
        case TCP_OPEN:
            return peer_ended_ ? (we_ended_ ? "ended" : "peer-ended") : (we_ended_ ? "half-closed" : "open");
        case TCP_REFUSED:
            return "refused";
        case TCP_CLOSED:
            return "closed";
        }

        return "";
    }

    std::string web_inet_socket::where() const {
        if (!has_remote_) {
            return local_port_ ? (":" + std::to_string(local_port_)) : std::string();
        }

        return remote_host_ + ":" + std::to_string(remote_port_);
    }

    bool web_inet_socket::can_complete(const epoc::notify_info &info) const {
        return !info.empty() && kern_ && !kern_->wipeout_in_progress() && kern_->is_thread_alive(info.requester);
    }

    void web_inet_socket::complete(epoc::notify_info &info, const int code) {
        if (can_complete(info)) {
            info.complete(code);
        }

        info = epoc::notify_info();
    }

    void web_inet_socket::publish() {
        const std::uint64_t queued = tcp_ ? stream_.size() : datagram_bytes_;
        hub::get().update(id_, state_name(), remote_host_, remote_address_, remote_port_, local_port_, queued, last_error_,
            reuse_addr_);
    }

    std::uint32_t web_inet_socket::bytes_available() const {
        if (tcp_) {
            return static_cast<std::uint32_t>(stream_.size());
        }

        return datagrams_.empty() ? 0 : static_cast<std::uint32_t>(datagrams_.front().data.size());
    }

    std::uint32_t web_inet_socket::poll_status() const {
        std::uint32_t status = 0;

        if (tcp_) {
            if (!stream_.empty() || peer_ended_ || (state_ == TCP_REFUSED) || (state_ == TCP_CLOSED)) {
                status |= 1;
            }

            if ((state_ == TCP_OPEN) && !we_ended_) {
                status |= 2;
            }
        } else {
            if (!datagrams_.empty()) {
                status |= 1;
            }

            status |= 2;
        }

        if (last_error_) {
            status |= 4;
        }

        return status;
    }

    void web_inet_socket::check_select() {
        if (select_info_.empty()) {
            return;
        }

        const std::uint32_t ready = poll_status() & select_events_;
        if (!ready) {
            return;
        }

        if (select_buffer_ && can_complete(select_info_)) {
            put_value(select_buffer_, ready);
        }

        hub::get().trace("select-done", proto(), id_, where(), select_events_, 0, ready);
        select_buffer_ = nullptr;
        complete(select_info_, epoc::error_none);
    }

    void web_inet_socket::fill_address(epoc::socket::saddress &addr, const std::uint32_t address, const std::uint32_t port,
        std::uint32_t *length) const {
        fill_inet_address(addr, address, port, length, false);
    }

    bool web_inet_socket::target_of(const epoc::socket::saddress &addr, std::uint32_t &address, std::uint32_t &port,
        std::string &host) const {
        if (addr.port_ > 65535) {
            return false;
        }

        if (addr.family_ == INET_ADDRESS_FAMILY) {
            address = *reinterpret_cast<const std::uint32_t *>(addr.user_data_);
        } else if (addr.family_ == INET6_ADDRESS_FAMILY) {
            // Only an IPv4 address in its IPv6 form (::ffff:a.b.c.d) can mean anything here.
            static const std::uint8_t MAPPED[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };
            if (std::memcmp(addr.user_data_, MAPPED, sizeof(MAPPED)) != 0) {
                return false;
            }

            address = (static_cast<std::uint32_t>(addr.user_data_[12]) << 24) | (static_cast<std::uint32_t>(addr.user_data_[13]) << 16)
                | (static_cast<std::uint32_t>(addr.user_data_[14]) << 8) | addr.user_data_[15];
        } else {
            return false;
        }

        port = addr.port_;
        host = hub::get().name_of(address);
        return true;
    }

    int web_inet_socket::ensure_bound() {
        if (bound_) {
            return epoc::error_none;
        }

        const std::uint32_t port = hub::get().free_port(proto());
        if (!port) {
            return epoc::error_in_use;
        }

        local_port_ = port;
        bound_ = true;
        publish();
        return epoc::error_none;
    }

    // ---------------------------------------------------------------- the page

    void web_inet_socket::on_accept(const bool ok) {
        hub &h = hub::get();
        h.trace("page-accept", proto(), id_, where(), 0, 0, ok ? 1 : 0);

        if (!tcp_ || (state_ != TCP_CONNECTING)) {
            return;
        }

        h.count_open(ok, !ok);

        if (ok) {
            state_ = TCP_OPEN;
            last_error_ = 0;
            complete(connect_info_, epoc::error_none);
        } else {
            // KErrCouldNotConnect, as a phone reports a port nobody listens on.
            state_ = TCP_REFUSED;
            last_error_ = epoc::error_could_not_connect;
            LOG_INFO(SERVICE_INTERNET, "The page refused a connection to {}", where());
            complete(connect_info_, epoc::error_could_not_connect);
        }

        publish();
        try_receive();
        check_select();
    }

    void web_inet_socket::on_data(const std::uint8_t *data, const std::size_t size) {
        hub &h = hub::get();
        h.trace("page-data", proto(), id_, where(), static_cast<std::int64_t>(size), 0, static_cast<std::int64_t>(stream_.size()),
            data, size);

        if (!tcp_ || (state_ != TCP_OPEN) || peer_ended_) {
            return;
        }

        if (input_stopped_) {
            return;
        }

        if (stream_.size() + size > MAX_STREAM_QUEUE) {
            LOG_ERROR(SERVICE_INTERNET, "The guest does not read {}: the connection is dropped", where());
            state_ = TCP_CLOSED;
            last_error_ = epoc::error_disconnected;
            h.emit(PAGE_OP_CLOSE, id_, remote_host_, remote_port_, nullptr, 0);
            publish();
            try_receive();
            check_select();
            return;
        }

        stream_.insert(stream_.end(), data, data + size);
        h.count(id_, 0, size, 0, 0);
        try_receive();
        check_select();
        publish();
    }

    void web_inet_socket::on_end() {
        hub::get().trace("page-end", proto(), id_, where(), 0, 0, static_cast<std::int64_t>(stream_.size()));

        if (!tcp_ || (state_ != TCP_OPEN)) {
            return;
        }

        peer_ended_ = true;
        try_receive();
        check_select();
        publish();
    }

    void web_inet_socket::on_datagram(const std::string &host, const std::uint32_t port, const std::uint8_t *data,
        const std::size_t size) {
        hub &h = hub::get();
        h.trace("page-datagram", proto(), id_, host + ":" + std::to_string(port), static_cast<std::int64_t>(size), 0,
            static_cast<std::int64_t>(datagrams_.size()), data, size);

        if (tcp_ || input_stopped_) {
            return;
        }

        if ((datagrams_.size() >= MAX_DATAGRAMS) || (datagram_bytes_ + size > MAX_DATAGRAM_QUEUE)) {
            // As a phone's stack does when nobody reads: the newest is lost.
            return;
        }

        datagram dg;
        dg.address = h.resolve(host);
        dg.port = port;
        dg.data.assign(data, data + size);
        datagram_bytes_ += size;
        datagrams_.push_back(std::move(dg));
        h.count(id_, 0, size, 0, 1);

        try_receive();
        check_select();
        publish();
    }

    // ---------------------------------------------------------------- the guest

    bool web_inet_socket::info(protocol_description &description) const {
        description = {};
        description.name_.assign(nullptr, papa_->name());
        description.addr_fam_ = family_;
        description.sock_type_ = papa_->sock_type();
        description.protocol_ = papa_->protocol_id();
        description.ver_ = papa_->ver();
        description.bord_ = papa_->get_byte_order();
        description.message_size_ = papa_->message_size();
        return true;
    }

    std::size_t web_inet_socket::get_option(const std::uint32_t option_id, const std::uint32_t option_family,
        std::uint8_t *buffer, const std::size_t avail_size) {
        std::int64_t value = -1;

        if (option_family == epoc::socket::SOCKET_OPTION_FAMILY_BASE) {
            switch (option_id) {
            case epoc::socket::SOCKET_OPTION_ID_NON_BLOCKING_IO:
                value = non_blocking_;
                break;
            case epoc::socket::SOCKET_OPTION_ID_BLOCKING_IO:
                value = !non_blocking_;
                break;
            case epoc::socket::SOCKET_OPTION_ID_SELECT_POLL:
                value = poll_status();
                break;
            case epoc::socket::SOCKET_OPTION_ID_READ_BYTES_PENDING:
                value = bytes_available();
                break;
            case epoc::socket::SOCKET_OPTION_ID_SELECT_LAST_ERROR:
                value = last_error_;
                break;
            case SOCKET_OPTION_ID_SEND_BUF:
            case SOCKET_OPTION_ID_RECV_BUF:
                value = BUFFER_SIZE;
                break;
            default:
                break;
            }
        } else if ((option_family == INET_IP_SOCK_OPT_LEVEL) && (option_id == INET_REUSE_ADDR)) {
            value = reuse_addr_;
        } else if ((option_family == INET_INTERFACE_CONTROL_OPT_FAMILY) && (option_id == INET_NEXT_INTERFACE_OPT)) {
            // One interface: the phone's connection, up, at 10.0.0.2.
            if (!interfaces_started_ || interface_given_) {
                hub::get().trace("getopt", proto(), id_, where(), option_id, option_family, epoc::error_eof);
                return MAKE_SOCKET_GETOPT_ERROR(epoc::error_eof);
            }

            if (!buffer || (avail_size != sizeof(inet_interface_info))) {
                return MAKE_SOCKET_GETOPT_ERROR(epoc::error_argument);
            }

            inet_interface_info info{};
            info.name_.assign(nullptr, u"web0");
            info.status_ = inet_interface_status_up;
            info.mtu_ = 1500;
            info.speed_metric_ = 1000;
            fill_inet_address(info.addr_, PHONE_ADDRESS, 0, &info.addr_len_, true);
            info.addr_max_len_ = sinet_address::DATA_SIZE;
            fill_inet_address(info.netmask_addr_, 0xFF000000, 0, &info.netmask_addr_len_, true);
            info.netmask_addr_max_len_ = sinet_address::DATA_SIZE;
            fill_inet_address(info.broadcast_addr_, 0x0AFFFFFF, 0, &info.broadcast_addr_len_, true);
            info.broadcast_addr_max_len_ = sinet_address::DATA_SIZE;
            fill_inet_address(info.default_gateway_, 0x0A000001, 0, &info.default_gateway_len_, true);
            info.default_gateway_max_len_ = sinet_address::DATA_SIZE;
            std::memcpy(buffer, &info, sizeof(info));

            interface_given_ = true;
            hub::get().trace("getopt", proto(), id_, where(), option_id, option_family, sizeof(info));
            return sizeof(info);
        }

        hub::get().trace("getopt", proto(), id_, where(), option_id, option_family, value);

        if (value == -1) {
            return MAKE_SOCKET_GETOPT_ERROR(epoc::error_not_supported);
        }

        if (!buffer || (avail_size < sizeof(std::uint32_t))) {
            return MAKE_SOCKET_GETOPT_ERROR(epoc::error_argument);
        }

        put_value(buffer, static_cast<std::uint32_t>(value));
        return sizeof(std::uint32_t);
    }

    bool web_inet_socket::set_option(const std::uint32_t option_id, const std::uint32_t option_family,
        std::uint8_t *buffer, const std::size_t avail_size) {
        std::uint32_t value = 0;
        if (buffer && (avail_size >= sizeof(value))) {
            std::memcpy(&value, buffer, sizeof(value));
        }

        hub::get().trace("setopt", proto(), id_, where(), option_id, option_family, value);

        if (option_family == epoc::socket::SOCKET_OPTION_FAMILY_BASE) {
            switch (option_id) {
            case epoc::socket::SOCKET_OPTION_ID_NON_BLOCKING_IO:
                non_blocking_ = true;
                return true;
            case epoc::socket::SOCKET_OPTION_ID_BLOCKING_IO:
                non_blocking_ = false;
                return true;
            default:
                // Buffer sizes, debugging: nothing here depends on them.
                return true;
            }
        }

        if (option_family == INET_INTERFACE_CONTROL_OPT_FAMILY) {
            if (option_id == INET_ENUM_INTERFACES_OPT) {
                interfaces_started_ = true;
                interface_given_ = false;
                return true;
            }

            return false;
        }

        if (option_family == INET_IP_SOCK_OPT_LEVEL) {
            if (option_id == INET_REUSE_ADDR) {
                reuse_addr_ = (value != 0);
                publish();
            }

            // Time to live, type of service, multicast: the page has no network to apply them to.
            return true;
        }

        if (option_family == INET_TCP_SOCK_OPT_LEVEL) {
            // No delay, keep-alive, urgent data: as above.
            return tcp_;
        }

        // UDP options (KSolInetUdp) and the rest.
        return true;
    }

    void web_inet_socket::ioctl(const std::uint32_t command, epoc::notify_info &complete_info, std::uint8_t *buffer,
        const std::size_t available_size, const std::size_t max_buffer_size, const std::uint32_t level) {
        hub &h = hub::get();

        if ((level != epoc::socket::SOCKET_IOCTL_LEVEL_BASE) || (command != epoc::socket::SOCKET_IOCTL_LEVEL_BASE_COMMAND_SELECT)) {
            h.trace("ioctl", proto(), id_, where(), command, level, epoc::error_not_supported);
            complete_info.complete(epoc::error_not_supported);
            return;
        }

        if (!buffer || (available_size < sizeof(std::uint32_t)) || (max_buffer_size < sizeof(std::uint32_t))) {
            complete_info.complete(epoc::error_argument);
            return;
        }

        if (!select_info_.empty()) {
            complete_info.complete(epoc::error_in_use);
            return;
        }

        std::memcpy(&select_events_, buffer, sizeof(select_events_));
        select_events_ &= 7;
        select_buffer_ = buffer;
        select_info_ = complete_info;

        h.trace("select", proto(), id_, where(), select_events_, 0, poll_status());
        check_select();
    }

    void web_inet_socket::cancel_ioctl() {
        if (select_info_.empty()) {
            return;
        }

        hub::get().trace("select-cancel", proto(), id_, where(), select_events_, 0, 0);
        select_buffer_ = nullptr;
        complete(select_info_, epoc::error_cancel);
    }

    void web_inet_socket::bind(const epoc::socket::saddress &addr, epoc::notify_info &info) {
        bind_callback(addr, [&info](const int result) { info.complete(result); });
    }

    void web_inet_socket::bind_callback(const epoc::socket::saddress &addr, std::function<void(int)> callback) {
        hub &h = hub::get();
        int result = epoc::error_none;

        if (addr.port_ > 65535) {
            result = epoc::error_too_big;
        } else if (tcp_ && (state_ != TCP_IDLE)) {
            result = epoc::error_in_use;
        } else if (addr.port_ == 0) {
            bound_ = false;
            local_port_ = 0;
            result = ensure_bound();
        } else if (h.port_taken(proto(), addr.port_, id_, reuse_addr_)) {
            // KErrInUse, as a phone answers for a port another socket holds.
            result = epoc::error_in_use;
        } else {
            local_port_ = addr.port_;
            bound_ = true;
        }

        h.trace("bind", proto(), id_, where(), addr.port_, reuse_addr_, result);
        publish();
        callback(result);
    }

    void web_inet_socket::connect(const epoc::socket::saddress &addr, epoc::notify_info &info) {
        hub &h = hub::get();

        if (tcp_ && non_blocking_) {
            // A non-blocking connect is asked again until it says how it went.
            if (state_ == TCP_OPEN) {
                h.trace("connect", proto(), id_, where(), 0, 1, epoc::error_already_exists);
                info.complete(epoc::error_already_exists);
                return;
            }

            if (state_ == TCP_REFUSED) {
                const int error = std::exchange(last_error_, 0);
                state_ = TCP_IDLE;
                has_remote_ = false;
                h.trace("connect", proto(), id_, where(), 0, 1, error);
                publish();
                info.complete(error);
                return;
            }

            if (state_ == TCP_CONNECTING) {
                h.trace("connect", proto(), id_, where(), 0, 1, epoc::socket::SOCKET_ERROR_WOULD_BLOCK);
                info.complete(epoc::socket::SOCKET_ERROR_WOULD_BLOCK);
                return;
            }
        }

        std::uint32_t address = 0;
        std::uint32_t port = 0;
        std::string host;

        if (!target_of(addr, address, port, host)) {
            h.trace("connect", proto(), id_, std::string(), addr.family_, addr.port_, epoc::error_argument);
            info.complete(epoc::error_argument);
            return;
        }

        if (!tcp_) {
            // A UDP socket only remembers where its datagrams go and come from.
            const int bound = ensure_bound();
            if (bound == epoc::error_none) {
                has_remote_ = true;
                remote_address_ = address;
                remote_port_ = port;
                remote_host_ = host;
            }

            h.trace("connect", proto(), id_, where(), address, port, bound);
            publish();
            info.complete(bound);
            return;
        }

        if ((state_ != TCP_IDLE) && (state_ != TCP_REFUSED)) {
            h.trace("connect", proto(), id_, where(), address, port, epoc::error_in_use);
            info.complete(epoc::error_in_use);
            return;
        }

        const int bound = ensure_bound();
        if (bound != epoc::error_none) {
            info.complete(bound);
            return;
        }

        has_remote_ = true;
        remote_address_ = address;
        remote_port_ = port;
        remote_host_ = host;
        state_ = TCP_CONNECTING;
        last_error_ = 0;
        peer_ended_ = false;
        we_ended_ = false;
        stream_.clear();

        h.count_open(false, false);
        h.trace("connect", proto(), id_, where(), address, non_blocking_, 0);
        LOG_INFO(SERVICE_INTERNET, "The guest connects to {} ({})", where(), dotted(address));

        if (non_blocking_) {
            info.complete(epoc::socket::SOCKET_ERROR_WOULD_BLOCK);
        } else {
            connect_info_ = info;
        }

        publish();

        if (!h.emit(PAGE_OP_OPEN, id_, remote_host_, remote_port_, nullptr, 0)) {
            // No page to ask (a build run without one): nobody answers.
            on_accept(false);
        }
    }

    std::int32_t web_inet_socket::local_name(epoc::socket::saddress &result, std::uint32_t &result_len) {
        fill_address(result, has_remote_ ? PHONE_ADDRESS : 0, local_port_, &result_len);
        return epoc::error_none;
    }

    std::int32_t web_inet_socket::remote_name(epoc::socket::saddress &result, std::uint32_t &result_len) {
        if (!has_remote_ || (tcp_ && (state_ != TCP_OPEN))) {
            return epoc::error_not_ready;
        }

        fill_address(result, remote_address_, remote_port_, &result_len);
        return epoc::error_none;
    }

    void web_inet_socket::send(const std::uint8_t *data, const std::uint32_t data_size, std::uint32_t *sent_size,
        const epoc::socket::saddress *addr, const std::uint32_t flags, epoc::notify_info &complete_info) {
        hub &h = hub::get();

        if (sent_size) {
            *sent_size = 0;
        }

        if (tcp_) {
            int error = epoc::error_none;
            if (state_ == TCP_CONNECTING) {
                error = non_blocking_ ? epoc::socket::SOCKET_ERROR_WOULD_BLOCK : epoc::error_not_ready;
            } else if (state_ == TCP_REFUSED) {
                error = last_error_ ? last_error_ : epoc::error_could_not_connect;
            } else if ((state_ == TCP_CLOSED) || we_ended_) {
                error = epoc::error_disconnected;
            } else if (state_ != TCP_OPEN) {
                error = epoc::error_not_ready;
            }

            h.trace("send", proto(), id_, where(), data_size, flags, error ? error : static_cast<std::int64_t>(data_size), data,
                data_size);

            if (error) {
                complete_info.complete(error);
                return;
            }

            h.emit(PAGE_OP_DATA, id_, remote_host_, remote_port_, data, data_size);
            h.count(id_, data_size, 0, 0, 0);
            tx_bytes_ += data_size;

            if (sent_size) {
                *sent_size = data_size;
            }

            complete_info.complete(epoc::error_none);
            return;
        }

        std::uint32_t address = remote_address_;
        std::uint32_t port = remote_port_;
        std::string host = remote_host_;

        if (addr && (addr->family_ != epoc::socket::INVALID_FAMILY_ID) && (addr->family_ != 0)) {
            if (!target_of(*addr, address, port, host)) {
                h.trace("sendto", proto(), id_, std::string(), data_size, addr->family_, epoc::error_argument);
                complete_info.complete(epoc::error_argument);
                return;
            }
        } else if (!has_remote_) {
            h.trace("sendto", proto(), id_, std::string(), data_size, flags, epoc::error_not_ready);
            complete_info.complete(epoc::error_not_ready);
            return;
        }

        const int bound = ensure_bound();
        const std::string to = host + ":" + std::to_string(port);
        h.trace("sendto", proto(), id_, to, data_size, local_port_, bound ? bound : static_cast<std::int64_t>(data_size), data,
            data_size);

        if (bound != epoc::error_none) {
            complete_info.complete(bound);
            return;
        }

        if (address == 0xFFFFFFFF) {
            // A broadcast reaches nobody: the page has no network.
            if (sent_size) {
                *sent_size = data_size;
            }
            complete_info.complete(epoc::error_none);
            return;
        }

        h.emit(PAGE_OP_DATAGRAM, id_, host, port, data, data_size);
        h.count(id_, data_size, 0, 1, 0);
        tx_datagrams_++;

        if (sent_size) {
            *sent_size = data_size;
        }

        complete_info.complete(epoc::error_none);
    }

    void web_inet_socket::finish_receive(const int code, const std::int64_t length) {
        receive_request req = std::move(receive_);
        receive_ = receive_request();

        if (!can_complete(req.info)) {
            return;
        }

        if ((code == epoc::error_none) && req.received) {
            *req.received = static_cast<std::uint32_t>(length);
        }

        if (req.done) {
            req.done((code == epoc::error_none) ? length : code);
        }

        hub::get().trace("recv-done", proto(), id_, where(), req.size, code, length, (code == epoc::error_none) ? req.data : nullptr,
            (code == epoc::error_none) ? static_cast<std::size_t>(length) : 0);
        req.info.complete(code);
    }

    bool web_inet_socket::try_receive() {
        if (receive_.info.empty()) {
            return false;
        }

        if (tcp_) {
            if ((state_ == TCP_REFUSED) || (state_ == TCP_CLOSED)) {
                if (stream_.empty()) {
                    finish_receive(last_error_ ? last_error_ : epoc::error_disconnected, 0);
                    return true;
                }
            } else if (state_ != TCP_OPEN) {
                return false;
            }

            if (stream_.empty()) {
                if (peer_ended_) {
                    finish_receive(epoc::error_eof, 0);
                    return true;
                }
                return false;
            }

            // A full read waits for all it asked for, unless no more will come.
            if (!receive_.one_or_more && (stream_.size() < receive_.size) && !peer_ended_ && (state_ == TCP_OPEN)) {
                return false;
            }

            const std::size_t count = std::min<std::size_t>(receive_.size, stream_.size());
            std::copy(stream_.begin(), stream_.begin() + count, receive_.data);
            stream_.erase(stream_.begin(), stream_.begin() + count);
            rx_bytes_ += count;
            publish();
            finish_receive(epoc::error_none, static_cast<std::int64_t>(count));
            return true;
        }

        if (datagrams_.empty()) {
            return false;
        }

        datagram dg = std::move(datagrams_.front());
        datagrams_.pop_front();
        datagram_bytes_ -= dg.data.size();

        // What does not fit is lost, as with any datagram socket.
        const std::size_t count = std::min<std::size_t>(receive_.size, dg.data.size());
        if (count) {
            std::memcpy(receive_.data, dg.data.data(), count);
        }

        if (receive_.addr) {
            fill_address(*receive_.addr, dg.address, dg.port);
        }

        publish();
        finish_receive(epoc::error_none, static_cast<std::int64_t>(count));
        return true;
    }

    void web_inet_socket::receive(std::uint8_t *data, const std::uint32_t data_size, std::uint32_t *recv_size,
        epoc::socket::saddress *addr, std::uint32_t flags, epoc::notify_info &complete_info,
        epoc::socket::receive_done_callback done_callback) {
        hub &h = hub::get();

        if (!receive_.info.empty()) {
            h.trace("recv", proto(), id_, where(), data_size, flags, epoc::error_in_use);
            complete_info.complete(epoc::error_in_use);
            return;
        }

        if (tcp_ && (data_size == 0)) {
            if (recv_size) {
                *recv_size = 0;
            }
            if (done_callback) {
                done_callback(0);
            }
            complete_info.complete(epoc::error_none);
            return;
        }

        receive_.info = complete_info;
        receive_.data = data;
        receive_.size = data_size;
        receive_.received = recv_size;
        receive_.addr = addr;
        receive_.one_or_more = (flags & epoc::socket::SOCKET_FLAG_DONT_WAIT_FULL) || non_blocking_;
        receive_.done = done_callback;

        // The address is written when a datagram is taken, not before: a
        // client that asks again at once with the same address buffer (the
        // N-Gage 2.0 SNAP library does) reads the last sender's address after.

        if (tcp_ && (state_ == TCP_IDLE)) {
            h.trace("recv", proto(), id_, where(), data_size, flags, epoc::error_not_ready);
            finish_receive(epoc::error_not_ready, 0);
            return;
        }

        h.trace("recv", proto(), id_, where(), data_size, flags, static_cast<std::int64_t>(bytes_available()));

        if (try_receive()) {
            return;
        }

        if (non_blocking_) {
            finish_receive(epoc::socket::SOCKET_ERROR_WOULD_BLOCK, 0);
        }
    }

    void web_inet_socket::cancel_receive() {
        if (receive_.info.empty()) {
            return;
        }

        hub::get().trace("recv-cancel", proto(), id_, where(), receive_.size, 0, 1);
        receive_.done = nullptr;
        complete(receive_.info, epoc::error_cancel);
        receive_ = receive_request();
    }

    void web_inet_socket::cancel_send() {
        // Every send completes at once.
    }

    void web_inet_socket::cancel_connect() {
        if (connect_info_.empty()) {
            return;
        }

        hub::get().trace("connect-cancel", proto(), id_, where(), 0, 0, 0);
        complete(connect_info_, epoc::error_cancel);

        if (tcp_ && (state_ == TCP_CONNECTING)) {
            state_ = TCP_CLOSED;
            hub::get().emit(PAGE_OP_CLOSE, id_, remote_host_, remote_port_, nullptr, 0);
            publish();
        }
    }

    std::int32_t web_inet_socket::listen(const std::uint32_t backlog) {
        // Nothing on the page can call the phone.
        hub::get().trace("listen", proto(), id_, where(), backlog, 0, epoc::error_not_supported);
        return epoc::error_not_supported;
    }

    void web_inet_socket::accept(std::unique_ptr<epoc::socket::socket> *pending_sock, epoc::notify_info &complete_info) {
        hub::get().trace("accept", proto(), id_, where(), 0, 0, epoc::error_not_supported);
        complete_info.complete(epoc::error_not_supported);
    }

    void web_inet_socket::cancel_accept() {
    }

    void web_inet_socket::shutdown(epoc::notify_info &complete_info, const int reason) {
        hub &h = hub::get();
        h.trace("shutdown", proto(), id_, where(), reason, 0, 0);

        if (!tcp_) {
            input_stopped_ = true;
            datagrams_.clear();
            datagram_bytes_ = 0;
            cancel_receive();
            if (bound_) {
                h.emit(PAGE_OP_CLOSE, id_, remote_host_, remote_port_, nullptr, 0);
                bound_ = false;
                local_port_ = 0;
            }
            publish();
            complete_info.complete(epoc::error_none);
            return;
        }

        const bool live = (state_ == TCP_OPEN) || (state_ == TCP_CONNECTING);

        switch (reason) {
        case SHUTDOWN_STOP_INPUT:
            input_stopped_ = true;
            stream_.clear();
            break;

        case SHUTDOWN_STOP_OUTPUT:
            if (live && !we_ended_) {
                we_ended_ = true;
                h.emit(PAGE_OP_END, id_, remote_host_, remote_port_, nullptr, 0);
            }
            break;

        case SHUTDOWN_IMMEDIATE:
        case SHUTDOWN_NORMAL:
        default:
            if (live) {
                if ((reason != SHUTDOWN_IMMEDIATE) && !we_ended_) {
                    h.emit(PAGE_OP_END, id_, remote_host_, remote_port_, nullptr, 0);
                }
                h.emit(PAGE_OP_CLOSE, id_, remote_host_, remote_port_, nullptr, 0);
            }

            we_ended_ = true;
            state_ = TCP_CLOSED;
            complete(connect_info_, epoc::error_cancel);
            cancel_receive();
            break;
        }

        publish();
        check_select();
        complete_info.complete(epoc::error_none);
    }
}
