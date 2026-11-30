// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The hub: names and their addresses, the sockets by id, the queue of what the
// page hands in, and the account /v1/inet gives of it. See inet_web.h.

#include <services/internet/protocols/web/inet_web.h>

#include <common/thread.h>
#include <kernel/kernel.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <thread>

namespace eka2l1::epoc::internet::web {
    std::string clean_host(const std::string &name) {
        std::size_t begin = 0;
        std::size_t end = name.size();

        while ((begin < end) && std::isspace(static_cast<unsigned char>(name[begin]))) {
            begin++;
        }

        while ((end > begin) && std::isspace(static_cast<unsigned char>(name[end - 1]))) {
            end--;
        }

        // A name ends in a dot when it is written fully qualified.
        if ((end > begin) && (name[end - 1] == '.')) {
            end--;
        }

        std::string out;
        for (std::size_t i = begin; (i < end) && (out.size() < hub::MAX_HOST_SIZE); i++) {
            const unsigned char c = static_cast<unsigned char>(name[i]);
            if ((c < 0x21) || (c > 0x7E)) {
                // Nothing a host name may hold; it would not match anything anyway.
                continue;
            }

            out.push_back(static_cast<char>(std::tolower(c)));
        }

        return out;
    }

    std::string dotted(const std::uint32_t address) {
        return std::to_string((address >> 24) & 0xFF) + "." + std::to_string((address >> 16) & 0xFF) + "."
            + std::to_string((address >> 8) & 0xFF) + "." + std::to_string(address & 0xFF);
    }

    std::optional<std::uint32_t> parse_dotted(const std::string &text) {
        std::uint32_t result = 0;
        int parts = 0;
        std::size_t i = 0;

        while (parts < 4) {
            if ((i >= text.size()) || !std::isdigit(static_cast<unsigned char>(text[i]))) {
                return std::nullopt;
            }

            std::uint32_t part = 0;
            int digits = 0;
            while ((i < text.size()) && std::isdigit(static_cast<unsigned char>(text[i]))) {
                part = part * 10 + static_cast<std::uint32_t>(text[i] - '0');
                if ((++digits > 3) || (part > 255)) {
                    return std::nullopt;
                }
                i++;
            }

            result = (result << 8) | part;
            parts++;

            if (parts < 4) {
                if ((i >= text.size()) || (text[i] != '.')) {
                    return std::nullopt;
                }
                i++;
            }
        }

        if (i != text.size()) {
            return std::nullopt;
        }

        return result;
    }

    hub &hub::get() {
        static hub instance;
        return instance;
    }

    void hub::push(event &&evt) {
        bool start = false;

        {
            const std::lock_guard<std::mutex> guard(queue_mutex_);

            if (queued_bytes_ + evt.data.size() > MAX_QUEUED_BYTES) {
                // So far behind that the guest cannot be reading. The service on
                // the page learns of the loss when its connection is closed.
                const std::lock_guard<std::mutex> state_guard(mutex_);
                totals_.dropped++;
                return;
            }

            if (!thread_started_) {
                thread_started_ = true;
                start = true;
            }

            queued_bytes_ += evt.data.size();
            queue_.push_back(std::move(evt));
        }

        if (start) {
            std::thread([this]() { drain(); }).detach();
        }

        queue_signal_.notify_one();
    }

    void hub::post_accept(const std::uint32_t id, const bool ok) {
        event evt;
        evt.type = EVENT_ACCEPT;
        evt.id = id;
        evt.ok = ok;
        push(std::move(evt));
    }

    void hub::post_data(const std::uint32_t id, const void *data, const int size) {
        if (!data || (size <= 0) || (static_cast<std::size_t>(size) > MAX_DATA_SIZE)) {
            return;
        }

        event evt;
        evt.type = EVENT_DATA;
        evt.id = id;
        evt.data.assign(static_cast<const std::uint8_t *>(data), static_cast<const std::uint8_t *>(data) + size);
        push(std::move(evt));
    }

    void hub::post_end(const std::uint32_t id) {
        event evt;
        evt.type = EVENT_END;
        evt.id = id;
        push(std::move(evt));
    }

    void hub::post_datagram(const std::uint32_t id, const char *host, const int port, const void *data, const int size) {
        if (!host || (port < 0) || (port > 65535) || (size < 0) || (static_cast<std::size_t>(size) > MAX_DATA_SIZE)
            || (size && !data)) {
            return;
        }

        event evt;
        evt.type = EVENT_DATAGRAM;
        evt.id = id;
        evt.host = clean_host(std::string(host, strnlen(host, MAX_HOST_SIZE + 1)));
        evt.port = static_cast<std::uint32_t>(port);
        if (size) {
            evt.data.assign(static_cast<const std::uint8_t *>(data), static_cast<const std::uint8_t *>(data) + size);
        }
        push(std::move(evt));
    }

    void hub::drain() {
        common::set_thread_name("Internet page thread");

        for (;;) {
            event evt;

            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
                queue_signal_.wait(lock, [this] { return !queue_.empty(); });

                evt = std::move(queue_.front());
                queue_.pop_front();
                queued_bytes_ -= evt.data.size();
            }

            // The kernel lock comes first. It is never waited for: the kernel
            // could be on its way out, and the thread taking it down may hold
            // that lock while it waits for this one to finish (detach()).
            for (;;) {
                kernel_system *kern = nullptr;

                {
                    const std::lock_guard<std::mutex> guard(mutex_);
                    kern = kern_;
                    if (!kern) {
                        totals_.dropped++;
                        break;
                    }

                    in_flight_++;
                }

                const bool locked = kern->try_lock();
                if (locked) {
                    handle(evt);
                    kern->unlock();
                }

                {
                    const std::lock_guard<std::mutex> guard(mutex_);
                    in_flight_--;
                }

                idle_.notify_all();

                if (locked) {
                    break;
                }

                std::this_thread::sleep_for(std::chrono::microseconds(250));
            }
        }
    }

    void hub::handle(event &evt) {
        web_inet_socket *sock = nullptr;

        {
            const std::lock_guard<std::mutex> guard(mutex_);
            const auto found = sockets_.find(evt.id);
            if (found != sockets_.end()) {
                sock = found->second.sock;
            }
        }

        if (!sock) {
            {
                const std::lock_guard<std::mutex> guard(mutex_);
                totals_.dropped++;
                trace_locked("page-lost", "", evt.id, evt.host, static_cast<std::int64_t>(evt.data.size()), evt.type, 0,
                    nullptr, 0);
            }

            // The guest let go of that socket: whatever on the page still
            // writes to it is told so.
            if (evt.type != EVENT_END) {
                emit(PAGE_OP_CLOSE, evt.id, std::string(), 0, nullptr, 0);
            }

            return;
        }

        switch (evt.type) {
        case EVENT_ACCEPT:
            sock->on_accept(evt.ok);
            break;

        case EVENT_DATA:
            sock->on_data(evt.data.data(), evt.data.size());
            break;

        case EVENT_END:
            sock->on_end();
            break;

        case EVENT_DATAGRAM:
            sock->on_datagram(evt.host, evt.port, evt.data.data(), evt.data.size());
            break;
        }
    }

    void hub::attach(kernel_system *kern) {
        const std::lock_guard<std::mutex> guard(mutex_);
        if (kern_ && (kern_ != kern)) {
            attached_ = 0;
        }

        kern_ = kern;
        attached_++;
    }

    void hub::detach(kernel_system *kern) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (kern_ != kern) {
            return;
        }

        if (--attached_ > 0) {
            return;
        }

        attached_ = 0;
        kern_ = nullptr;

        // A drain in flight holds the kernel lock or is about to let go of its
        // try; either way it ends without waiting for anything held here.
        idle_.wait(lock, [this] { return in_flight_ == 0; });
    }

    std::uint32_t hub::add_socket(web_inet_socket *sock, const char *proto) {
        const std::lock_guard<std::mutex> guard(mutex_);
        std::uint32_t id = next_id_++;
        if (!next_id_) {
            next_id_ = 1;
        }

        entry &item = sockets_[id];
        item.sock = sock;
        item.info.id = id;
        item.info.proto = proto;
        item.info.state = "open";

        return id;
    }

    void hub::remove_socket(const std::uint32_t id) {
        const std::lock_guard<std::mutex> guard(mutex_);
        sockets_.erase(id);
    }

    void hub::update(const std::uint32_t id, const char *state, const std::string &host, const std::uint32_t address,
        const std::uint32_t port, const std::uint32_t local_port, const std::uint64_t queued, const int error,
        const bool reuse) {
        const std::lock_guard<std::mutex> guard(mutex_);
        const auto found = sockets_.find(id);
        if (found == sockets_.end()) {
            return;
        }

        auto &info = found->second.info;
        info.state = state;
        info.host = host;
        info.address = address;
        info.port = port;
        info.local_port = local_port;
        info.queued = queued;
        info.error = error;
        info.reuse = reuse;
    }

    void hub::count(const std::uint32_t id, const std::uint64_t tx_bytes, const std::uint64_t rx_bytes,
        const std::uint64_t tx_datagrams, const std::uint64_t rx_datagrams) {
        const std::lock_guard<std::mutex> guard(mutex_);
        totals_.tx_bytes += tx_bytes;
        totals_.rx_bytes += rx_bytes;
        totals_.tx_datagrams += tx_datagrams;
        totals_.rx_datagrams += rx_datagrams;

        const auto found = sockets_.find(id);
        if (found == sockets_.end()) {
            return;
        }

        auto &info = found->second.info;
        info.tx_bytes += tx_bytes;
        info.rx_bytes += rx_bytes;
        info.tx_datagrams += tx_datagrams;
        info.rx_datagrams += rx_datagrams;
    }

    void hub::count_open(const bool accepted, const bool refused) {
        const std::lock_guard<std::mutex> guard(mutex_);
        if (!accepted && !refused) {
            totals_.opens++;
        }
        if (accepted) {
            totals_.accepted++;
        }
        if (refused) {
            totals_.refused++;
        }
    }

    bool hub::port_taken(const char *proto, const std::uint32_t port, const std::uint32_t except_id, const bool reuse) {
        // Under the kernel lock, so the sockets cannot change their ports meanwhile.
        const std::lock_guard<std::mutex> guard(mutex_);
        for (const auto &[id, item] : sockets_) {
            if ((id == except_id) || (std::strcmp(item.info.proto, proto) != 0) || (item.info.local_port != port)) {
                continue;
            }

            // As on a phone: a port is shared only by sockets that all asked for it.
            if (reuse && item.info.reuse) {
                continue;
            }

            return true;
        }

        return false;
    }

    std::uint32_t hub::free_port(const char *proto) {
        // Symbian's stack hands out ports from 49152 up; any free one will do.
        static std::uint32_t next = 49152;

        for (int tries = 0; tries < 16384; tries++) {
            const std::uint32_t port = next;
            next = (next >= 65535) ? 49152 : (next + 1);

            if (!port_taken(proto, port, 0, false)) {
                return port;
            }
        }

        return 0;
    }

    std::uint32_t hub::resolve(const std::string &name) {
        const std::string host = clean_host(name);
        if (const auto literal = parse_dotted(host)) {
            return *literal;
        }

        const std::lock_guard<std::mutex> guard(mutex_);
        totals_.lookups++;

        const auto known = by_name_.find(host);
        if (known != by_name_.end()) {
            lookups_[known->second]++;
            return known->second;
        }

        // FNV-1a of the name, so a name gets the same address in every session
        // and two pages agree. 10.0.x.x is the phone's own network; .0 and .255
        // are not hosts.
        std::uint32_t hash = 2166136261u;
        for (const char c : host) {
            hash = (hash ^ static_cast<std::uint8_t>(c)) * 16777619u;
        }

        for (;;) {
            std::uint32_t address = NAME_NETWORK | (hash & 0x00FFFFFF);
            const std::uint32_t second = (address >> 16) & 0xFF;
            const std::uint32_t last = address & 0xFF;

            if ((second != 0) && (last != 0) && (last != 255) && !by_address_.count(address)) {
                by_name_[host] = address;
                by_address_[address] = host;
                lookups_[address] = 1;
                return address;
            }

            hash = hash * 31 + 7;
        }
    }

    std::optional<std::string> hub::known_name(const std::uint32_t address) {
        const std::lock_guard<std::mutex> guard(mutex_);
        const auto found = by_address_.find(address);
        if (found == by_address_.end()) {
            return std::nullopt;
        }

        return found->second;
    }

    std::string hub::name_of(const std::uint32_t address) {
        if (auto name = known_name(address)) {
            return *name;
        }

        return dotted(address);
    }

    void hub::trace_locked(const char *op, const char *proto, const std::uint32_t id, const std::string &where,
        const std::int64_t asked, const std::int64_t arg, const std::int64_t result, const std::uint8_t *data,
        const std::size_t size) {
        diagnostics::call entry;
        entry.seq = ++calls_total_;
        entry.us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - born_).count());
        entry.op = op;
        entry.proto = proto;
        entry.id = id;
        entry.where = where;
        entry.asked = asked;
        entry.arg = arg;
        entry.result = result;
        entry.head_size = data ? std::min<std::size_t>(size, sizeof(entry.head)) : 0;
        if (entry.head_size) {
            std::memcpy(entry.head, data, entry.head_size);
        }

        calls_.push_back(std::move(entry));
        while (calls_.size() > MAX_CALLS) {
            calls_.pop_front();
        }
    }

    void hub::trace(const char *op, const char *proto, const std::uint32_t id, const std::string &where,
        const std::int64_t asked, const std::int64_t arg, const std::int64_t result, const std::uint8_t *data,
        const std::size_t size) {
        const std::lock_guard<std::mutex> guard(mutex_);
        trace_locked(op, proto, id, where, asked, arg, result, data, size);
    }

    bool hub::emit(const page_op op, const std::uint32_t id, const std::string &host, const std::uint32_t port,
        const std::uint8_t *data, const std::size_t size) {
        const page_emitter fn = emitter_;
        if (!fn) {
            return false;
        }

        fn(static_cast<int>(op), id, host.c_str(), static_cast<int>(port), data, size);
        return true;
    }

    void hub::diagnose(diagnostics &out) {
        {
            const std::lock_guard<std::mutex> guard(queue_mutex_);
            out.thread = thread_started_;
        }

        const std::lock_guard<std::mutex> guard(mutex_);
        out.attached = (kern_ != nullptr);
        out.totals = totals_;

        for (const auto &[id, item] : sockets_) {
            out.sockets.push_back(item.info);
        }

        for (const auto &[name, address] : by_name_) {
            diagnostics::name_entry entry;
            entry.name = name;
            entry.address = address;
            const auto count = lookups_.find(address);
            entry.lookups = (count != lookups_.end()) ? count->second : 0;
            out.names.push_back(std::move(entry));
        }

        if (out.want_calls) {
            out.calls.assign(calls_.begin(), calls_.end());
        }
    }
}
