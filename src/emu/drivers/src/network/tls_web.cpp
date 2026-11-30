// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The guest's TLS in a browser build: a passthrough. In the browser the guest's
// sockets end in the page (services/internet/protocols/web), whose services
// stand in for the servers the games knew, and whose servers are gone. There is
// nobody to encrypt for, and no certificate a replacement could show that a
// game would trust. So a session here is ready at once, hands what the guest
// writes to its socket as it is, and gives the guest what the socket brings:
// a service on port 443 reads and answers plain HTTP.
//
// tls.cpp (mbedtls) is the session everywhere else; the web build compiles
// this file in its place (drivers/CMakeLists.txt).

#include <drivers/network/tls.h>

#include <arpa/inet.h>

#include <algorithm>
#include <deque>

namespace eka2l1::drivers {
    bool is_local_tls_address(const std::string &address) {
        unsigned char bytes[4]{};
        if ((address.find('\0') != std::string::npos) || (inet_pton(AF_INET, address.c_str(), bytes) != 1)) {
            return false;
        }

        return (bytes[0] == 127) || (bytes[0] == 10) || ((bytes[0] == 172) && ((bytes[1] & 0xf0) == 16))
            || ((bytes[0] == 192) && (bytes[1] == 168)) || ((bytes[0] == 169) && (bytes[1] == 254));
    }

    struct tls_session::implementation {
        static constexpr std::size_t queue_limit = 1024 * 1024;
        std::deque<std::uint8_t> incoming;
        std::deque<std::uint8_t> outgoing;
        bool configured = false;
        bool ready = false;
        bool eof = false;
    };

    tls_session::tls_session()
        : impl_(std::make_unique<implementation>()) {
    }

    tls_session::~tls_session() = default;

    bool tls_session::configure(const std::string &hostname, const std::string &peer_address) {
        if (impl_->configured || hostname.empty() || (hostname.find('\0') != std::string::npos)) {
            return false;
        }

        impl_ = std::make_unique<implementation>();
        impl_->configured = true;
        return true;
    }

    int tls_session::handshake() {
        if (!impl_->configured) {
            return static_cast<int>(tls_result::invalid_state);
        }

        impl_->ready = true;
        return 0;
    }

    int tls_session::read(std::uint8_t *data, std::size_t size) {
        if (!impl_->ready || (!data && size)) {
            return static_cast<int>(tls_result::invalid_state);
        }

        if (!size) {
            return 0;
        }

        if (impl_->incoming.empty()) {
            if (impl_->eof) {
                impl_->ready = false;
                return static_cast<int>(tls_result::closed);
            }

            return static_cast<int>(tls_result::want_read);
        }

        const auto count = std::min(size, impl_->incoming.size());
        std::copy_n(impl_->incoming.begin(), count, data);
        impl_->incoming.erase(impl_->incoming.begin(), impl_->incoming.begin() + count);
        return static_cast<int>(count);
    }

    int tls_session::write(const std::uint8_t *data, std::size_t size) {
        if (!impl_->ready || (!data && size)) {
            return static_cast<int>(tls_result::invalid_state);
        }

        if (size > implementation::queue_limit - impl_->outgoing.size()) {
            return static_cast<int>(tls_result::want_write);
        }

        impl_->outgoing.insert(impl_->outgoing.end(), data, data + size);
        return static_cast<int>(size);
    }

    int tls_session::close_notify() {
        if (!impl_->ready) {
            return static_cast<int>(tls_result::invalid_state);
        }

        impl_->ready = false;
        return 0;
    }

    bool tls_session::feed(const std::uint8_t *data, std::size_t size) {
        if ((!data && size) || impl_->eof || (size > implementation::queue_limit - impl_->incoming.size())) {
            return false;
        }

        impl_->incoming.insert(impl_->incoming.end(), data, data + size);
        return true;
    }

    void tls_session::transport_closed() {
        impl_->eof = true;
    }

    std::size_t tls_session::drain(std::uint8_t *data, std::size_t size) {
        if (!data) {
            return 0;
        }

        const auto count = std::min(size, impl_->outgoing.size());
        std::copy_n(impl_->outgoing.begin(), count, data);
        impl_->outgoing.erase(impl_->outgoing.begin(), impl_->outgoing.begin() + count);
        return count;
    }

    std::size_t tls_session::pending_output() const {
        return impl_->outgoing.size();
    }

    std::string tls_session::protocol() const {
        return impl_->ready ? "TLSv1.2" : "";
    }

    std::uint16_t tls_session::cipher_suite() const {
        // TLS_RSA_WITH_AES_128_CBC_SHA, a suite every client of the time knew.
        return impl_->ready ? 0x002F : 0;
    }

    std::vector<std::uint8_t> tls_session::peer_certificate() const {
        return {};
    }

    std::string tls_session::error() const {
        return {};
    }
}
