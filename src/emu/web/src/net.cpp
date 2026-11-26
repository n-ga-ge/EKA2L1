// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The boundary between the emulated Bluetooth and the page.
//
//   page  -> eka2l1_web_net_link(self_id, name)       the room link is up (id > 0) or down (0)
//   page  -> eka2l1_web_net_peer(peer_id, present)    a room member came or went
//   page  -> eka2l1_web_net_receive(src, data, len)   one frame from a member
//   page <-  Module.eka2l1OnNetSend(dst, bytes)       one frame for a member (0 = all of them)
//
// The exports are called on the page's main thread, which must never wait for
// the emulator: they copy their arguments into the link's queue and return.
// The frames are opaque here and to the page; services/bluetooth/protocols/web/stack.h
// describes them.

#include <web/net.h>

#include <services/bluetooth/protocols/web/link.h>
#include <services/bluetooth/protocols/web/overall_web.h>

#include <emscripten.h>
#include <emscripten/threading.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace eka2l1;

namespace {
    using net_link = epoc::bt::web::link;

    // Called on whichever emulator thread sends; the page gets the frame on its
    // main thread, in the order the calls were made.
    void emit(int dst, const std::uint8_t *data, std::size_t size) {
        // The call is asynchronous, so the page gets its own copy to free.
        std::uint8_t *copy = static_cast<std::uint8_t *>(std::malloc(size ? size : 1));
        std::memcpy(copy, data, size);

        MAIN_THREAD_ASYNC_EM_ASM({
            const bytes = new Uint8Array(wasmMemory.buffer, $1, $2).slice();
            _free($1);
            if (Module['eka2l1OnNetSend']) {
                Module['eka2l1OnNetSend']($0, bytes);
            }
        }, dst, copy, static_cast<int>(size));
    }

    control::json null_if_empty(const std::string &text) {
        return text.empty() ? control::json(nullptr) : control::json(text);
    }
}

namespace eka2l1::web {
    void net_setup() {
        net_link::get().set_emitter(emit);
    }

    bool net_route(const control::request &req, control::response &res) {
        const bool calls = (req.path == std::vector<std::string>{ "v1", "net", "trace" });

        if (!calls && (req.path != std::vector<std::string>{ "v1", "net" })) {
            return false;
        }

        if (req.method != "GET") {
            res = control::response::error(405, "method_not_allowed", "only GET is supported");
            return true;
        }

        epoc::bt::web::diagnostics diag;
        diag.want_calls = calls;
        epoc::bt::web::diagnose(diag);

        if (calls) {
            // GET /v1/net/trace: the guest's last socket calls and the events
            // among them, oldest first, as text. One line each:
            //
            //   <n> <host us> <guest us> <op> <protocol> <port> <asked> <arg> <result> <first bytes, hex>
            //
            // send         asked = bytes, result = bytes sent or the error
            // recv         asked = the buffer, arg = the flags, result = bytes queued
            //              then, or the error of a read refused at once
            // recv-done    asked = the buffer, arg = the code the read completed
            //              with, result = bytes read
            // recv-cancel  result = 1 when a read was pending
            // getopt, setopt, ioctl   asked = the option or command, arg = its
            //              level, result = the value read (0 for the other two),
            //              or -1 when the inet base class answers
            // an event of GET /v1/net   arg = the peer, result = its result
            //
            // Text, since two players' traces are compared by eye and by grep.
            // `n` counts the calls since the guest's Bluetooth started: `after`
            // (a line's n) and `max` (lines) take a long trace in pieces. Times
            // would not do for that: several calls share a microsecond.
            std::uint64_t after = std::strtoull(req.param("after", "0").c_str(), nullptr, 10);
            std::size_t left = static_cast<std::size_t>(std::strtoull(req.param("max", "0").c_str(), nullptr, 10));
            if (!left) {
                left = diag.calls.size();
            }

            // A number from before the guest was started again: there is a new trace.
            if (diag.calls.empty() || (after > diag.calls.back().seq)) {
                after = 0;
            }

            std::string text;
            char line[224];

            for (const auto &call : diag.calls) {
                if (call.seq <= after) {
                    continue;
                }

                if (!left--) {
                    break;
                }

                const char *protocol = epoc::bt::web::protocol_name(call.protocol);
                int length = std::snprintf(line, sizeof(line), "%llu %llu %llu %s %s %u %u %lld %lld ",
                    static_cast<unsigned long long>(call.seq), static_cast<unsigned long long>(call.us),
                    static_cast<unsigned long long>(call.guest_us), call.op, *protocol ? protocol : "-", call.port,
                    call.asked, static_cast<long long>(call.arg), static_cast<long long>(call.result));
                text.append(line, static_cast<std::size_t>(length));

                for (std::size_t i = 0; i < call.head_size; i++) {
                    length = std::snprintf(line, sizeof(line), "%02x", call.head[i]);
                    text.append(line, static_cast<std::size_t>(length));
                }

                text.push_back('\n');
            }

            res = control::response();
            res.content_type = "text/plain";
            res.body = std::move(text);
            return true;
        }

        control::json::array peers;
        for (const auto &peer : diag.peers) {
            peers.push_back(control::json({ { "id", peer.id },
                { "address", peer.announced ? control::json(peer.address) : control::json(nullptr) },
                { "name", peer.announced ? control::json(peer.name) : control::json(nullptr) },
                { "linked", peer.linked } }));
        }

        control::json::array listeners;
        for (const auto &lis : diag.listeners) {
            listeners.push_back(control::json({ { "protocol", lis.protocol }, { "port", lis.port },
                { "queued", lis.queued }, { "accepting", lis.accepting } }));
        }

        control::json::array connections;
        for (const auto &conn : diag.connections) {
            connections.push_back(control::json({ { "peer", conn.peer }, { "id", conn.id }, { "initiator", conn.initiator },
                { "protocol", conn.protocol }, { "port", conn.port }, { "state", conn.state },
                { "txBytes", conn.tx_bytes }, { "rxBytes", conn.rx_bytes }, { "rxQueued", conn.rx_queued } }));
        }

        control::json::array events;
        for (const auto &evt : diag.events) {
            events.push_back(control::json({ { "ms", evt.ms }, { "op", evt.op }, { "protocol", null_if_empty(evt.protocol) },
                { "port", evt.port }, { "peer", evt.peer }, { "result", evt.result } }));
        }

        const auto &totals = diag.totals;

        res = control::response::from_json({
            { "link", control::json({ { "up", diag.link.up }, { "self", diag.link.self }, { "name", diag.link.name },
                          { "thread", diag.thread }, { "dropped", diag.frames_dropped } }) },
            // Without a running guest there is no Bluetooth device to have an address.
            { "attached", diag.attached },
            { "address", null_if_empty(diag.address) },
            // The device's Bluetooth name as the other players' games are told it.
            { "name", diag.attached ? control::json(diag.name) : control::json(nullptr) },
            { "peers", peers },
            { "listeners", listeners },
            { "connections", connections },
            { "totals", control::json({ { "framesIn", totals.frames_in }, { "framesOut", totals.frames_out },
                            { "badFrames", totals.bad_frames }, { "seqErrors", totals.seq_errors },
                            { "connectsIn", totals.connects_in }, { "connectsOut", totals.connects_out },
                            { "refused", totals.refused }, { "inquiries", totals.inquiries },
                            { "selections", totals.selections }, { "sdpQueries", totals.sdp_queries } }) },
            { "events", events },
        });

        return true;
    }
}

extern "C" {
// The page's room link came up (self_id is our id in the room, 1 to 255) or
// went down (0). `name` is the player's name in the room, UTF-8, at most 64
// bytes: it becomes the device's Bluetooth name, which is what the other
// players' games are shown, until the guest sets another; null or empty
// leaves the device's own name.
EMSCRIPTEN_KEEPALIVE void eka2l1_web_net_link(int self_id, const char *name) {
    net_link::get().post_link(self_id, name);
}

// A room member came (present != 0) or went.
EMSCRIPTEN_KEEPALIVE void eka2l1_web_net_peer(int peer_id, int present) {
    net_link::get().post_peer(peer_id, present != 0);
}

// One frame from the member `src_peer`, as that member's emulator sent it. The
// bytes are copied before this returns.
EMSCRIPTEN_KEEPALIVE void eka2l1_web_net_receive(int src_peer, const void *data, int len) {
    net_link::get().post_frame(src_peer, data, len);
}
}
