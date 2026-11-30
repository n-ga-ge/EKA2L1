// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The N-Gage 2.0 service (N-Gage Arena) answered by the page, put on the
// page's socket hub (inet.js, InetHub) in one call:
//
//   const arena = installArena(hub, { log, playerId });
//
// registers the web services (community.js) on new.arena.n-gage.com:80 and the
// two public page hosts, the Jabber server (xmpp.js) on
// imps.arena.n-gage.com:5222, and the SNAP servers (snap.js) of every game on
// UDP 9090. Without options.snap the page runs its own SnapServer and the local
// guest is its player `playerId`; with options.snap set to a SnapServer (the
// room host's, on the host page) the guest joins that one; with options.remote
// set to a SnapRemote the guest's SNAP datagrams go to another page's server.
// arena.stats() collects what each part counts, for a /v1-style report.

import { Community } from './community.js';
import { Xmpp } from './xmpp.js';
import { SnapServer, SnapRemote, udpService, registerSnap } from './snap.js';

export { Community, Xmpp, SnapServer, SnapRemote, udpService };

function keyFromPassword(password) {
    if (!/^[0-9a-fA-F]{40}$/.test(password || '')) {
        return null;
    }
    const out = new Uint8Array(20);
    for (let i = 0; i < 20; i++) {
        out[i] = parseInt(password.slice(i * 2, i * 2 + 2), 16);
    }
    return out;
}

export function installArena(hub, { log = () => {}, playerId = 'local', snap = null, remote = null, snapOptions = {} } = {}) {
    const keys = new Map();
    const community = new Community({ log });
    const xmpp = new Xmpp({
        log,
        onLogin(name, password) {
            const key = keyFromPassword(password);
            if (key) {
                keys.set(name.toLowerCase(), key);
            }
        },
    });
    let server = snap;
    let owned = false;
    if (!server && !remote) {
        server = new SnapServer({ log, keyFor: (name) => keys.get(name.toLowerCase()) || null, ...snapOptions });
        server.start();
        owned = true;
    }
    community.register(hub);
    xmpp.register(hub);
    const service = remote || udpService(server, playerId);
    registerSnap(hub, service);
    return {
        community,
        xmpp,
        snap: server,
        remote,
        keyFor: (name) => keys.get(name.toLowerCase()) || null,
        stats() {
            return {
                community: community.stats(),
                xmpp: xmpp.stats(),
                snap: server ? server.stats() : null,
                remote: remote ? remote.counters : null,
            };
        },
        stop() {
            if (owned) {
                server.stop();
            }
            if (service.detach) {
                service.detach();
            }
        },
    };
}
