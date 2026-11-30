// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The boundary between the guest's TCP and UDP sockets and the page.
//
//   page <-  Module.eka2l1OnInet(op, id, host, port, bytes)
//              'open'      a TCP socket connects to host:port; answer with _accept
//              'data'      bytes the guest sent on that connection
//              'end'       the guest will send no more on it
//              'close'     the socket is gone (TCP or UDP); forget the id
//              'datagram'  a UDP datagram the guest sent to host:port
//            `host` is the name the guest looked up (lower case), or an
//            address as text when it used one; `bytes` a Uint8Array or null.
//   page  -> eka2l1_web_inet_accept(id, ok)                   a service took the connection (1) or nobody (0)
//   page  -> eka2l1_web_inet_data(id, data, len)              bytes for the guest to read
//   page  -> eka2l1_web_inet_end(id)                          the service will send no more
//   page  -> eka2l1_web_inet_datagram(id, host, port, data, len)  a datagram for that UDP socket from host:port
//
// The exports are called on the page's main thread, which must never wait for
// the emulator: they copy their arguments into the hub's queue and return. A
// page without the callback refuses every connection (see emit()).

#include <web/inet.h>

#include <services/internet/protocols/web/inet_web.h>

#include <emscripten.h>
#include <emscripten/threading.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace eka2l1;

namespace {
    namespace inet = epoc::internet::web;

    // On whichever emulator thread the guest runs; the page gets the calls on
    // its main thread in the order they were made.
    void emit(int op, std::uint32_t id, const char *host, int port, const std::uint8_t *data, std::size_t size) {
        // The call is asynchronous, so the page gets its own copies to free.
        char *host_copy = nullptr;
        if (host && *host) {
            host_copy = static_cast<char *>(std::malloc(std::strlen(host) + 1));
            std::strcpy(host_copy, host);
        }

        std::uint8_t *data_copy = nullptr;
        if (data && size) {
            data_copy = static_cast<std::uint8_t *>(std::malloc(size));
            std::memcpy(data_copy, data, size);
        }

        MAIN_THREAD_ASYNC_EM_ASM({
            // No array literal: its commas would split the macro's arguments.
            const name = ($0 === 1) ? 'open' : ($0 === 2) ? 'data' : ($0 === 3) ? 'end' : ($0 === 4) ? 'close' : 'datagram';
            const host = $2 ? UTF8ToString($2) : "";
            const bytes = $4 ? new Uint8Array(wasmMemory.buffer, $4, $5).slice() : null;
            if ($2) _free($2);
            if ($4) _free($4);
            const handler = Module['eka2l1OnInet'];
            if (handler) {
                try {
                    handler(name, $1 >>> 0, host, $3, bytes);
                } catch (error) {
                    console.error('inet:', error);
                }
            } else if ($0 === 1) {
                // No page side: nobody takes the connection.
                Module['_eka2l1_web_inet_accept']($1, 0);
            }
        }, op, id, host_copy, port, data_copy, static_cast<int>(size));
    }

    std::string hex(const std::uint8_t *data, std::size_t size) {
        std::string out;
        char pair[3];
        for (std::size_t i = 0; i < size; i++) {
            std::snprintf(pair, sizeof(pair), "%02x", data[i]);
            out.append(pair, 2);
        }
        return out;
    }
}

namespace eka2l1::web {
    void inet_setup() {
        inet::hub::get().set_emitter(emit);
    }

    bool inet_route(const control::request &req, control::response &res) {
        const bool calls = (req.path == std::vector<std::string>{ "v1", "inet", "trace" });
        if (!calls && (req.path != std::vector<std::string>{ "v1", "inet" })) {
            return false;
        }

        if (req.method != "GET") {
            res = control::response::error(405, "method_not_allowed", "only GET is supported");
            return true;
        }

        inet::diagnostics diag;
        diag.want_calls = calls;
        inet::hub::get().diagnose(diag);

        if (calls) {
            // GET /v1/inet/trace[?after=<n>&max=<lines>]: the guest's last
            // socket calls and the page's answers, oldest first, as text.
            //
            //   <n> <us> <op> <proto> <socket> <where> <asked> <arg> <result> <first bytes, hex>
            //
            // resolve        where = the name, result = the address it got (a number)
            // open, close    a socket was made or let go; close: result 1 when the page was told
            // connect        asked = the address, arg = 1 when non-blocking, result 0 or the error
            // send, sendto   asked = bytes, arg = the flags (sendto: the local port), result = bytes or the error
            // recv           asked = the buffer, arg = the flags, result = bytes waiting then
            // recv-done      asked = the buffer, arg = the code, result = bytes read
            // select         asked = the events, result = those ready then; select-done: result = ready
            // getopt, setopt asked = the option, arg = its level, result = the value (-1 not supported)
            // ioctl          asked = the command, arg = its level, result the code
            // bind           asked = the port, arg = 1 with KSoReuseAddr, result 0 or the error
            // shutdown       asked = the reason
            // page-accept, page-data, page-end, page-datagram, page-lost   what the page handed in
            std::uint64_t after = std::strtoull(req.param("after", "0").c_str(), nullptr, 10);
            std::size_t left = static_cast<std::size_t>(std::strtoull(req.param("max", "0").c_str(), nullptr, 10));
            if (!left) {
                left = diag.calls.size();
            }

            if (diag.calls.empty() || (after > diag.calls.back().seq)) {
                after = 0;
            }

            std::string text;
            char line[512];

            for (const auto &call : diag.calls) {
                if (call.seq <= after) {
                    continue;
                }

                if (!left--) {
                    break;
                }

                const int length = std::snprintf(line, sizeof(line), "%llu %llu %s %s %u %s %lld %lld %lld ",
                    static_cast<unsigned long long>(call.seq), static_cast<unsigned long long>(call.us), call.op,
                    *call.proto ? call.proto : "-", call.id, call.where.empty() ? "-" : call.where.c_str(),
                    static_cast<long long>(call.asked), static_cast<long long>(call.arg), static_cast<long long>(call.result));
                text.append(line, static_cast<std::size_t>(std::min<int>(length, sizeof(line) - 1)));
                text += hex(call.head, call.head_size);
                text.push_back('\n');
            }

            res = control::response();
            res.content_type = "text/plain";
            res.body = std::move(text);
            return true;
        }

        control::json::array sockets;
        for (const auto &sock : diag.sockets) {
            sockets.push_back(control::json({ { "id", static_cast<double>(sock.id) }, { "proto", sock.proto },
                { "state", sock.state }, { "host", sock.host.empty() ? control::json(nullptr) : control::json(sock.host) },
                { "address", sock.address ? control::json(inet::dotted(sock.address)) : control::json(nullptr) },
                { "port", static_cast<double>(sock.port) }, { "localPort", static_cast<double>(sock.local_port) },
                { "txBytes", static_cast<double>(sock.tx_bytes) }, { "rxBytes", static_cast<double>(sock.rx_bytes) },
                { "txDatagrams", static_cast<double>(sock.tx_datagrams) },
                { "rxDatagrams", static_cast<double>(sock.rx_datagrams) }, { "queued", static_cast<double>(sock.queued) },
                { "error", sock.error }, { "reuse", sock.reuse } }));
        }

        control::json::array names;
        for (const auto &name : diag.names) {
            names.push_back(control::json({ { "name", name.name }, { "address", inet::dotted(name.address) },
                { "lookups", static_cast<double>(name.lookups) } }));
        }

        const auto &totals = diag.totals;
        res = control::response::from_json({
            { "attached", diag.attached },
            { "thread", diag.thread },
            { "sockets", sockets },
            { "names", names },
            { "totals", control::json({ { "lookups", static_cast<double>(totals.lookups) },
                            { "opens", static_cast<double>(totals.opens) },
                            { "accepted", static_cast<double>(totals.accepted) },
                            { "refused", static_cast<double>(totals.refused) },
                            { "txBytes", static_cast<double>(totals.tx_bytes) },
                            { "rxBytes", static_cast<double>(totals.rx_bytes) },
                            { "txDatagrams", static_cast<double>(totals.tx_datagrams) },
                            { "rxDatagrams", static_cast<double>(totals.rx_datagrams) },
                            { "dropped", static_cast<double>(totals.dropped) } }) },
        });

        return true;
    }
}

extern "C" {
// The page's answer to 'open': a service took the connection (ok != 0), or
// nobody did, and the guest's connect fails with KErrCouldNotConnect.
EMSCRIPTEN_KEEPALIVE void eka2l1_web_inet_accept(unsigned int id, int ok) {
    inet::hub::get().post_accept(id, ok != 0);
}

// Bytes for the guest to read on the TCP socket `id`, at most 65536 a call.
// They are copied before this returns.
EMSCRIPTEN_KEEPALIVE void eka2l1_web_inet_data(unsigned int id, const void *data, int len) {
    inet::hub::get().post_data(id, data, len);
}

// The service closed its side: once it has read what is queued, the guest
// reads the end of the stream.
EMSCRIPTEN_KEEPALIVE void eka2l1_web_inet_end(unsigned int id) {
    inet::hub::get().post_end(id);
}

// A datagram for the UDP socket `id`, from `host` (a name or an address as
// text, UTF-8) and `port`. Copied before this returns.
EMSCRIPTEN_KEEPALIVE void eka2l1_web_inet_datagram(unsigned int id, const char *host, int port, const void *data, int len) {
    inet::hub::get().post_datagram(id, host, port, data, len);
}
}
