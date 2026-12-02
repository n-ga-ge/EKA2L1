// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The N-Gage Arena's SNAP game server (kkClient's UDP lobby and room service),
// answered by the page. Each N-Gage 2.0 game with online play names one in its
// nafSettings (snap.mhp.arena.n-gage.com, snap.worms..., UDP port 9090; any
// name of that pattern is answered); the
// NAF libraries in the games speak the SNAP of the original N-Gage Arena. The
// server keeps lobbies and game rooms and passes game data between the members
// of a room. A game whose rooms have a game server behind them gets one as a
// service (addService): rooms that always exist, whose members' game data
// (operations 15, 16 and 17) goes to the service and not to the others, and
// which answers each member alone (operation 16 addressed to that member).
//
// Several pages. A room is shared by the players of one site room, so the
// server's whole state lives in one SnapServer, and each player reaches it
// through a small transport:
//
//   const deliver = server.attach(playerId, send, { address });
//   deliver(bytes)     one datagram from that player's guest to the server
//   send(bytes)        called by the server with each datagram for that guest
//   server.detach(playerId)   the player left: its rooms are told
//
// On one page the local guest is one attached player: udpService(server, id)
// makes the service object the page's socket hub (inet.js) wants, and replies
// go back through the `peer` of the guest's latest datagram, so they come from
// the host and port the guest sent to. With several pages the coordinator runs
// the SnapServer on the site room's host page, attaches every other player with
// a `send` that carries datagrams over the room relay, and on each other page a
// SnapRemote stands in for the server: it hands the guest's datagrams to the
// relay and the relay's datagrams back to the guest. The server's clock is
// `now()`; resends and idle sessions are handled by tick(), which start() runs
// on a timer.
//
// The wire (sources in README.md next to this file): big-endian; a datagram is
// one or more messages and the trailer BA 47 66 11 (only the first three bytes
// are checked). A message has a 16-byte header:
//   u16 flags | length    0x8000 reliable, 0x4000 the ack field is valid,
//                         0x2000 single packet (set by both sides on every
//                         message), 0x1000 about a lobby (else a room),
//                         0x0800 another message follows, 0x0400 game settings;
//                         bits 0..9 the message length with the header
//   u8 command sequence   a request's; its answers echo it
//   u8 operation          the low 7 bits select it
//   u32 user id           the server puts the receiving user's id here (the
//                         sending user's in relayed game data: a guess)
//   u32 sequence          reliable messages count from 0 after the login,
//                         unreliable ones on their own counter
//   u32 acknowledgement   with 0x4000: the reliable sequence acknowledged
// Every reliable message is acknowledged on its own (operation 0, 0x4000, the
// sequence in the ack field) and resent until it is: after 1, 2, 4, then every
// 8 seconds, never given up while the player is attached; a player silent for
// idleMs is logged out (it stays attached and may log in again).

import { Blowfish, sha1 } from './crypto.js';
import { nameAddress } from '../inet.js';
import {
    be16, be32, words, concat, nameField, readName, fourcc, fourccText, randomBytes, hex, utf8,
} from './bytes.js';

export const SNAP_PORT = 9090;
// Every game names a SNAP server of its own in its nafSettings, all on one
// pattern: snap.<game>.arena.n-gage.com. Any name of that pattern is answered:
// what speaks there is the games' common library (NAFSNAPComm), not the game,
// so the lobby and room server is the same for all of them, and a game whose
// name nothing answers stops at "A network error has occured" before it has
// shown what it needs. A game with a server of its own behind its rooms still
// needs that server (addService).
export const SNAP_SUFFIX = '.arena.n-gage.com';
export function isSnapHost(host) {
    return /^snap\.[a-z0-9-]+\.arena\.n-gage\.com$/.test(String(host || '').toLowerCase());
}
// The names seen so far, for whoever reads a log: Mile High Pinball, Worms
// World Party, Pro Series Golf, System Rush: Evolution, Snakes Subsonic, Reset
// Generation, Age of Empires III, AMF Bowling Pinbusters!, Million Dollar
// Poker, Dance Fabulous, Mega Monsters.
export const SNAP_HOSTS = [
    'snap.mhp.arena.n-gage.com', 'snap.worms.arena.n-gage.com', 'snap.mgolf.arena.n-gage.com',
    'snap.evolution.arena.n-gage.com', 'snap.snakes2.arena.n-gage.com', 'snap.rg.arena.n-gage.com',
    'snap.empires3.arena.n-gage.com', 'snap.pinbusters.arena.n-gage.com', 'snap.mdp.arena.n-gage.com',
    'snap.dancefabulous.arena.n-gage.com', 'snap.megamonsters.arena.n-gage.com',
];

export const F_REL = 0x8000;
export const F_ACK = 0x4000;
export const F_ONE = 0x2000;
export const F_LOBBY = 0x1000;
export const F_MORE = 0x0800;
export const F_SET = 0x0400;
export const HEADER = 16;
export const TRAILER = Uint8Array.from([0xba, 0x47, 0x66, 0x11]);
export const MAX_DATAGRAM = 896;
export const SWAN_KEY = 'SNAP-SWAN';
const hexOf = (bytes) => Array.from(bytes.subarray(0, 96), (b) => b.toString(16).padStart(2, '0')).join('');

export const OP = {
    ACK: 0, CONNECT: 1, LOGOUT: 2, LOBBY_INFO: 3, CREATE_ROOM: 4, JOIN: 6, LEAVE: 7, ATTR: 8, ATTR_GET: 9,
    USERS: 10, ROOMS: 11, PLAYER_STATE: 13, ECHO: 20, LOBBIES: 14, DATA: 15, PRIVATE_DATA: 16, TO_SERVER: 17,
    FAIL: 39, OK: 40, LOGIN_OK: 41, LOGIN: 44, ACCEPTED: 45, CHALLENGE: 64, PROOF: 65, GAME_LOBBIES: 71,
    SELECT_LOBBIES: 72, SELECT_ROOMS: 73,
};

const A_STAT = fourcc('STAT');
const A_MAXI = fourcc('MAXI');
const A_USER = fourcc('USER');
const A_LOID = fourcc('LOID');
const A_NAME = fourcc('NAME');
const A_HOST = fourcc('HOST');

const RX_WINDOW = 64;     // reliable messages from a client buffered ahead
const OUT_QUEUE = 128;    // reliable messages to a client waiting at most
const SERIES_MS = 5000;
// Game classes whose game data takes this long, in milliseconds, from one
// member of a room to the others. Between two pages nothing takes time, and a
// game written for phones on a mobile network may count on it:
//   4130  AMF Bowling Pinbusters!. Before the first frame each game pings
//         twice a second until it hears the other's ping, and it hears one
//         only while it pings itself. The first to choose its bowler stopped
//         pinging at the other's first ping, in the same instant, so the
//         other never heard one and both said "Waiting for opponent." for
//         ever (it went well only when the two fell into one tick). With the
//         delay the first pings on for as long as the second's ping travels.
export const DATA_DELAY_MS = new Map([[4130, 300]]);

const LIST_MAX = 20;      // entries in one list answer (it fits one datagram)
const ENTER_MS = 3000;    // a newcomer that does not ask for the room's users has entered after this

// --- framing ----------------------------------------------------------------------

// One message: { flags (upper bits), cmd, op, user, seq, ack, body }.
export function encodeMessage({ flags = 0, cmd = 0, op, user = 0, seq = 0, ack = 0, body = new Uint8Array(0) }) {
    const length = HEADER + body.length;
    if (length > 0x3ff) {
        throw new RangeError('SNAP message too long');
    }
    const out = new Uint8Array(length);
    const view = new DataView(out.buffer);
    view.setUint16(0, (flags & 0xfc00) | length);
    out[2] = cmd & 0xff;
    out[3] = op & 0xff;
    view.setUint32(4, user >>> 0);
    view.setUint32(8, seq >>> 0);
    view.setUint32(12, ack >>> 0);
    out.set(body, HEADER);
    return out;
}

export function datagram(...messages) {
    return concat(...messages, TRAILER);
}

// The messages of one datagram, or null when it is not SNAP.
export function decodeDatagram(bytes) {
    if (bytes.length < HEADER + 4 || bytes[bytes.length - 4] !== 0xba || bytes[bytes.length - 3] !== 0x47 ||
        bytes[bytes.length - 2] !== 0x66) {
        return null;
    }
    const end = bytes.length - 4;
    const out = [];
    let at = 0;
    while (at + HEADER <= end) {
        const word = be16(bytes, at);
        const length = word & 0x3ff;
        if (length < HEADER || at + length > end) {
            return out.length ? out : null;
        }
        out.push({
            flags: word & 0xfc00,
            cmd: bytes[at + 2],
            op: bytes[at + 3] & 0x7f,
            user: be32(bytes, at + 4),
            seq: be32(bytes, at + 8),
            ack: be32(bytes, at + 12),
            body: bytes.slice(at + HEADER, at + length),
            raw: bytes.slice(at, at + length),
        });
        at += length;
    }
    return out.length ? out : null;
}

function ipv4(address) {
    if (typeof address === 'number') {
        return address >>> 0;
    }
    const parts = String(address).split('.').map(Number);
    return parts.length === 4 && parts.every((p) => p >= 0 && p < 256)
        ? ((parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3]) >>> 0 : 0x7f000001;
}

// The search criteria of operations 72 and 73: {u32 value, u8 count, 3 bytes},
// then count x {u32 attribute, u8 operator, value}; the operator's upper three
// bits give the value's form (1: value and mask, 2: 16 bytes of text, else one
// word), its lower five bits the comparison (PhantomLink gcs_snap.c).
export function parseCriteria(body) {
    const count = body.length >= 5 ? body[4] : 0;
    const out = [];
    let at = 8;
    while (out.length < count && out.length < 32 && at + 5 <= body.length) {
        const operator = body[at + 4];
        const form = operator >> 5;
        const size = form === 1 ? 8 : form === 2 ? 16 : 4;
        if (at + 5 + size > body.length) {
            break;
        }
        const criterion = { attribute: be32(body, at), operator, form, value: 0, mask: 0xffffffff, text: '' };
        if (form === 2) {
            criterion.text = readName(body, at + 5, 16);
        } else {
            criterion.value = be32(body, at + 5);
            if (form === 1) {
                criterion.mask = be32(body, at + 9);
            }
        }
        out.push(criterion);
        at += 5 + size;
    }
    return out;
}

function compare(have, { operator, form, value, mask }) {
    if (form === 1) {
        return ((have & mask) >>> 0) === ((value & mask) >>> 0);
    }
    switch (operator & 0x1f) {
        case 1: return have === value;
        case 2: return have !== value;
        case 3: return have > value;
        case 4: return have >= value;
        case 5: return have <= value;
        case 6: return have < value;
        default: return true;
    }
}

function textMatches(have, criterion) {
    const equal = !criterion.text || have.toLowerCase() === criterion.text.toLowerCase();
    return (criterion.operator & 0x1f) === 2 ? !equal : equal;
}

// --- the server --------------------------------------------------------------------

export class SnapServer {
    // options:
    //   log(message), now() in ms
    //   login       'direct': operation 44 answered by 41 at once (PhantomLink,
    //               on hardware); 'challenge': 64, 65, 45, then 1 and 41
    //               (ngage-arena, High Seize)
    //   keyFor(name)   the 20-byte key of a player's challenge (xmpp.js's
    //               password field), or null; any proof is accepted either way
    //   address, port  where operation 45 sends the client (challenge login)
    //   defaultLobby   the name of the lobby a game class gets on first use
    //   lobbies     { [gameClass]: ['name', ...] } lobbies to offer a class
    //   resendMs, resendMaxMs, idleMs, window (reliable messages in flight)
    constructor({
        log = () => {}, now = () => Date.now(), login = 'direct', keyFor = () => null,
        address = '127.0.0.1', port = SNAP_PORT, defaultLobby = 'Lobby', lobbies = {},
        resendMs = 1000, resendMaxMs = 8000, idleMs = 30 * 60 * 1000, window = 16, debug = false,
        dataDelay = DATA_DELAY_MS,
    } = {}) {
        Object.assign(this, { log, now, login, keyFor, address, port, defaultLobby, lobbyNames: lobbies,
            resendMs, resendMaxMs, idleMs, window, debug, dataDelay });
        this.later = [];             // { at, run }: game data on its way (dataDelay)
        this.sessions = new Map();   // playerId -> session
        this.lobbies = new Map();    // id -> { id, name, gameClass, max }
        this.rooms = new Map();      // id -> { id, name, lobby, gameClass, max, status, owner, attrs, members: [uid] }
        this.nextUser = 1;
        this.nextLobby = 1;
        this.nextRoom = 0x100;
        this.swan = new Blowfish(SWAN_KEY);
        this.counters = { datagramsIn: 0, datagramsOut: 0, resends: 0, bad: 0, dropped: 0 };
        this.trace = [];
        this.timer = null;
        this.services = [];
    }

    // A game server behind rooms of a game class (PhantomLink's gcs_snap_game):
    //   service.gameClass, service.rooms: [{ name, lobby }]  rooms that always exist
    //   service.data(room, uid, bytes)    game data a member sent into one of its rooms
    //   service.joined(room, uid), service.left(room, uid), service.tick(now)
    // and it is handed `api` (attach): send(uid, bytes) to a member,
    // openRoom(name, lobbyName, max) and closeRoom(room) for rooms of its own,
    // nameOf(uid), log(text).
    addService(service) {
        this.services.push(service);
        service.attach?.({
            send: (uid, bytes) => this.sendToMember(uid, bytes),
            openRoom: (name, lobbyName, max = 64) => this.openServiceRoom(service, name, lobbyName, max),
            closeRoom: (room) => this.closeServiceRoom(room),
            nameOf: (uid) => this.sessionOf(uid)?.name || '',
            log: (text) => this.log(text),
        });
    }

    openServiceRoom(service, name, lobbyName, max) {
        const lobby = this.lobbyByName(lobbyName, service.gameClass, true) || this.lobbiesOf(service.gameClass)[0];
        const room = {
            id: this.nextRoom++, name, lobby: lobby.id, gameClass: service.gameClass, max, status: 1, owner: 0,
            attrs: new Map(), members: [], service,
        };
        this.rooms.set(room.id, room);
        this.log('snap: ' + name + ' (room ' + room.id + ') answered by the page');
        return room;
    }

    closeServiceRoom(room) {
        for (const member of this.members(room)) {
            this.leaveRoom(member);
        }
        this.rooms.delete(room.id);
    }

    // The fixed rooms of the services of a game class, made when its players look.
    serviceRooms(gameClass) {
        for (const service of this.services) {
            if (service.gameClass !== gameClass) {
                continue;
            }
            for (const spec of service.rooms || []) {
                const there = [...this.rooms.values()].some((r) => r.service === service && r.name === spec.name);
                if (!there) {
                    this.openServiceRoom(service, spec.name, spec.lobby, 64).fixed = true;
                }
            }
        }
    }

    // Game data from a service to one member: operation 16 with the member as
    // its only receiver, from user 0 (gcs_snap_send_user_data).
    sendToMember(uid, bytes) {
        const session = this.sessionOf(uid);
        if (!session) {
            return false;
        }
        this.message(session, OP.PRIVATE_DATA, concat(words(1, uid), bytes), { flags: F_REL, user: 0 });
        return true;
    }

    attach(playerId, send, { address } = {}) {
        this.detach(playerId);
        const session = {
            player: playerId, send, address: address ?? this.address, name: '', uid: 0, gameClass: 0,
            loggedIn: false, challenge: null, nonce: null, accepted: null, lobby: 0, room: 0,
            entering: 0, held: [],
            txRel: 0, txUnrel: 1, inflight: [], waiting: [], rxNext: 0, rxEarly: new Map(),
            seq0: [], series: 0, seriesSeq: 0, seriesAt: 0, heard: this.now(),
        };
        this.sessions.set(playerId, session);
        return (bytes) => this.receive(session, bytes);
    }

    detach(playerId) {
        const session = this.sessions.get(playerId);
        if (session) {
            this.leaveRoom(session);
            this.sessions.delete(playerId);
            this.log('snap: ' + (session.name || playerId) + ' detached');
        }
    }

    start(intervalMs = 250) {
        this.stop();
        this.timer = setInterval(() => this.tick(), intervalMs);
    }

    stop() {
        if (this.timer) {
            clearInterval(this.timer);
            this.timer = null;
        }
    }

    stats() {
        return {
            ...this.counters,
            sessions: [...this.sessions.values()].map((s) => ({
                player: s.player, name: s.name, user: s.uid, gameClass: s.gameClass, loggedIn: s.loggedIn,
                lobby: s.lobby, room: s.room, inflight: s.inflight.length, waiting: s.waiting.length, rxNext: s.rxNext,
            })),
            lobbies: [...this.lobbies.values()].map((l) => ({ ...l })),
            rooms: [...this.rooms.values()].map((r) => ({ ...r, attrs: Object.fromEntries(
                [...r.attrs].map(([k, v]) => [fourccText(k), hex(v)])), members: [...r.members] })),
            last: this.trace.slice(-20),
        };
    }

    note(direction, session, m) {
        this.trace.push({ at: this.now(), dir: direction, user: session.uid, op: m.op, cmd: m.cmd,
            flags: m.flags, seq: m.seq, ack: m.ack, length: m.body.length });
        if (this.trace.length > 256) {
            this.trace.shift();
        }
    }

    // --- sending ---

    transmit(session, bytes) {
        if (bytes.length > MAX_DATAGRAM) {
            this.log('snap: datagram of ' + bytes.length + ' bytes not sent');
            return;
        }
        this.counters.datagramsOut++;
        if (this.debug && bytes.length > 20) this.log(`snap: > ${session.name || session.player} ${hexOf(bytes)}`);
        try {
            session.send(bytes);
        } catch (error) {
            this.log('snap: send failed: ' + error.message);
        }
    }

    // A message to one session; reliable ones wait for their acknowledgement.
    message(session, op, body = new Uint8Array(0), { flags = 0, cmd = 0, user, seq, ack } = {}) {
        const reliable = !!(flags & F_REL);
        const m = {
            flags: flags | F_ONE, cmd, op, user: user ?? session.uid, body,
            seq: seq ?? (reliable ? session.txRel++ : session.txUnrel++), ack: ack ?? 0,
        };
        m.seq >>>= 0;
        this.note('out', session, m);
        const wire = datagram(encodeMessage(m));
        if (!reliable) {
            this.transmit(session, wire);
            return;
        }
        const entry = { seq: m.seq, wire, sentAt: 0, tries: 0 };
        if (session.inflight.length < this.window) {
            this.launch(session, entry);
        } else if (session.waiting.length < OUT_QUEUE) {
            session.waiting.push(entry);
        } else {
            this.counters.dropped++;
            this.log('snap: send queue of ' + session.name + ' full, operation ' + op + ' dropped');
        }
    }

    launch(session, entry) {
        entry.sentAt = this.now();
        entry.tries = 1;
        session.inflight.push(entry);
        this.transmit(session, entry.wire);
    }

    acked(session, seq) {
        const before = session.inflight.length;
        session.inflight = session.inflight.filter((e) => e.seq !== seq);
        if (session.inflight.length !== before) {
            while (session.waiting.length && session.inflight.length < this.window) {
                this.launch(session, session.waiting.shift());
            }
        }
    }

    sendAck(session, seq) {
        const m = { flags: F_ACK | F_ONE, op: OP.ACK, user: session.uid,
            seq: session.txUnrel ? session.txUnrel - 1 : 0, ack: seq, body: new Uint8Array(0) };
        this.transmit(session, datagram(encodeMessage(m)));
    }

    // Success: op 40 {op, value, 0}; failure: op 39 {op, reason}. Reliable, the
    // request's lobby flag and command sequence.
    result(session, request, ok, value = 0) {
        this.message(session, ok ? OP.OK : OP.FAIL, ok ? words(request.op, value, 0) : words(request.op, value),
            { flags: F_REL | (request.flags & F_LOBBY), cmd: request.cmd });
    }

    // Runs `run` after `ms` (in order with what else waits): on the server's
    // clock, by tick(), and by a timer of its own while the server runs.
    after(ms, run) {
        this.later.push({ at: this.now() + ms, run });
        if (this.timer) {
            setTimeout(() => this.due(), ms + 1);
        }
    }

    due(now = this.now()) {
        while (this.later.length && this.later[0].at <= now) {
            this.later.shift().run();
        }
    }

    tick(now = this.now()) {
        this.due(now);
        for (const service of this.services) {
            service.tick?.(now);
        }
        for (const session of [...this.sessions.values()]) {
            if (session.loggedIn && now - session.heard >= this.idleMs) {
                // logged out, but still attached: a new login on the same
                // transport starts again
                this.log('snap: ' + (session.name || session.player) + ' silent, logged out');
                this.leaveRoom(session);
                session.loggedIn = false;
                session.lobby = 0;
                session.inflight = [];
                session.waiting = [];
                continue;
            }
            if (session.entering && now - session.entering >= ENTER_MS) {
                this.settle(session); // it never asked who is in the room
            }
            for (const entry of session.inflight) {
                const interval = Math.min(this.resendMaxMs, this.resendMs * 2 ** (entry.tries - 1));
                if (now - entry.sentAt >= interval) {
                    entry.sentAt = now;
                    entry.tries++;
                    this.counters.resends++;
                    this.transmit(session, entry.wire);
                }
            }
        }
    }

    // --- receiving ---

    receive(session, bytes) {
        if (!this.sessions.has(session.player) || this.sessions.get(session.player) !== session) {
            return;
        }
        this.counters.datagramsIn++;
        const messages = decodeDatagram(bytes);
        if (!messages) {
            this.counters.bad++;
            this.log('snap: not a SNAP datagram (' + hex(bytes, 24) + ')');
            return;
        }
        const now = this.now();
        // the client was quiet: what is unacknowledged goes again at once
        const kick = session.loggedIn && now - session.heard >= 2 * this.resendMs;
        const waiting = kick ? new Set(session.inflight) : null;
        session.heard = now;
        for (let i = 0; i < messages.length; i++) {
            const m = messages[i];
            this.note('in', session, m);
            if (m.flags & F_ACK) {
                this.acked(session, m.ack);
            }
            if (!(m.flags & F_REL)) {
                if (m.op !== OP.ACK || m.body.length) {
                    this.dispatch(session, m);
                }
                continue;
            }
            // A reliable unit: this message and those packed behind it with
            // sequence 0 (snapcomm numbers only a datagram's first one).
            const unit = [m];
            if (m.flags & F_MORE) {
                while (i + 1 < messages.length && (messages[i + 1].flags & F_REL) && messages[i + 1].seq === 0) {
                    unit.push(messages[++i]);
                }
            }
            this.reliable(session, unit, now);
        }
        if (kick) {
            // what was sent before this datagram; answers to it went out just now
            for (const entry of session.inflight.filter((e) => waiting.has(e))) {
                entry.sentAt = now;
                this.counters.resends++;
                this.transmit(session, entry.wire);
            }
        }
    }

    // Reliable messages are processed in order, each once. Two shapes from
    // PhantomLink's hardware logs: messages with sequence 0 sent alone after
    // the first (processed on arrival, repeats told apart by operation and
    // command sequence), and a series (a numbered message with 0x0800, the
    // rest in datagrams of their own carrying stale sequence numbers).
    reliable(session, unit, now) {
        const head = unit[0];
        const seq = head.seq;
        const distance = (seq - session.rxNext) >>> 0;
        const inWindow = distance < RX_WINDOW;
        if (session.series && !(head.flags & F_MORE) && !inWindow) {
            if (now - session.seriesAt < SERIES_MS) {
                this.sendAck(session, session.seriesSeq);
                if (session.series > 0 && (head.op === OP.TO_SERVER || !this.seenSeq0(session, head))) {
                    unit.forEach((m) => this.dispatch(session, m));
                }
                return;
            }
            session.series = 0;
        }
        if (head.flags & F_MORE) {
            session.series = inWindow ? 1 : -1;
            session.seriesSeq = seq;
            session.seriesAt = now;
        } else if (inWindow) {
            session.series = 0;
        }
        this.sendAck(session, seq);
        if (seq === 0) {
            // remembered even when it is the first numbered message, so that
            // its repeat is known for one once rxNext has moved on
            const seen = this.seenSeq0(session, head);
            if (session.rxNext > 0) {
                if (!seen) {
                    unit.forEach((m) => this.dispatch(session, m));
                }
                return;
            }
        }
        if (!inWindow || session.rxEarly.has(seq)) {
            return; // a repeat (or too far ahead)
        }
        session.rxEarly.set(seq, unit);
        while (session.rxEarly.has(session.rxNext)) {
            const next = session.rxEarly.get(session.rxNext);
            session.rxEarly.delete(session.rxNext);
            session.rxNext = (session.rxNext + 1) >>> 0;
            next.forEach((m) => this.dispatch(session, m));
            if (this.sessions.get(session.player) !== session) {
                return;
            }
        }
    }

    seenSeq0(session, m) {
        const key = (m.op << 8) | m.cmd;
        if (session.seq0.includes(key)) {
            return true;
        }
        session.seq0.push(key);
        if (session.seq0.length > 16) {
            session.seq0.shift();
        }
        return false;
    }

    // --- operations ---

    dispatch(session, m) {
        if (this.debug && m.op !== OP.ACK) this.log(`snap: < ${session.name || session.player} op ${m.op} flags ${m.flags.toString(16)} ${hexOf(m.body)}`);
        switch (m.op) {
            case OP.LOGIN: return this.onLogin(session, m);
            case OP.PROOF: return this.onProof(session, m);
            case OP.CONNECT: return this.onConnect(session, m);
            case OP.ACK: return undefined;
            default:
                break;
        }
        if (!session.loggedIn) {
            this.log('snap: operation ' + m.op + ' before the login ignored');
            return undefined;
        }
        switch (m.op) {
            case OP.LOGOUT:
                this.leaveRoom(session);
                session.loggedIn = false;
                session.lobby = 0;
                // what it has not acknowledged it will not: its library is
                // gone, and resending for ever reached the next log in
                session.inflight = [];
                session.waiting = [];
                return undefined;
            case OP.LOBBY_INFO: return this.onLobbyInfo(session, m);
            case OP.LOBBIES: return this.onLobbies(session, m);
            case OP.GAME_LOBBIES: return this.onGameLobbies(session, m);
            case OP.SELECT_LOBBIES: return this.onSelectLobbies(session, m);
            case OP.JOIN: return this.onJoin(session, m);
            case OP.LEAVE: return this.onLeave(session, m);
            case OP.CREATE_ROOM: return this.onCreateRoom(session, m);
            case OP.ROOMS: return this.onRooms(session, m, false);
            case OP.SELECT_ROOMS: return this.onRooms(session, m, true);
            case OP.USERS: return this.onUsers(session, m);
            case OP.ATTR: return this.onSetAttribute(session, m);
            case OP.ATTR_GET: return this.onGetAttribute(session, m);
            case OP.DATA:
            case OP.PRIVATE_DATA:
                return this.onData(session, m);
            case OP.TO_SERVER: {
                const room = this.rooms.get(session.room);
                if (room && room.service) {
                    room.service.data(room, session.uid, m.body);
                } else {
                    // Passing it on to the room, or to its host, starts nothing
                    // (tried with Million Dollar Poker, whose players wait for
                    // a dealer): it is for a server only the game's makers had.
                    this.log('snap: ' + m.body.length + ' bytes for a game server dropped (none here)');
                }
                return undefined;
            }
            case OP.ECHO:
                // the client's echo packet (ArenaGlue's ResultEchoPacketCallback):
                // its data back to it, as it came; NAFSNAPComm hands an
                // incoming op 20 to that callback
                return this.message(session, OP.ECHO, m.body, { flags: m.flags & F_REL, cmd: m.cmd });
            case 5: case 12: case OP.PLAYER_STATE: case 37: case 67: case 70: case 74: case 75:
                // not identified: success, as PhantomLink's server answers them
                return this.result(session, m, true, 0);
            default:
                this.log('snap: unknown operation ' + m.op + ' (' + hex(m.body, 24) + ')');
                return undefined;
        }
    }

    onLogin(session, m) {
        if (m.body.length < 40) {
            return;
        }
        const name = readName(m.body, 0, 40);
        const gameClass = m.body.length >= 104 ? be32(m.body, 100) : 0;
        if (this.login === 'challenge' && session.challenge && session.name === name && !session.accepted) {
            this.transmit(session, session.challenge); // the client asks again: the same challenge
            return;
        }
        this.leaveRoom(session);
        session.name = name;
        session.gameClass = gameClass;
        session.uid = this.nextUser++;
        session.lobby = 0;
        session.loggedIn = false;
        session.accepted = null;
        this.log('snap: login of ' + name + ' (game class ' + gameClass + ', ' + this.login + ')');
        if (this.login === 'challenge') {
            session.nonce = randomBytes(32);
            const key = this.keyFor(name) || sha1(utf8(''));
            const encrypted = new Blowfish(key).encrypt(session.nonce);
            const plain = new Uint8Array(276);
            plain.set(words(encrypted.length, session.nonce.length), 136);
            plain.set(encrypted, 148);
            const body = this.swan.encrypt(plain);
            const message = { flags: F_ONE | F_LOBBY, op: OP.CHALLENGE, user: this.port, seq: 0, ack: 0, body };
            this.note('out', session, message);
            session.challenge = datagram(encodeMessage(message));
            this.transmit(session, session.challenge);
            return;
        }
        this.connected(session, m, 0);
    }

    onProof(session, m) {
        if (!session.challenge || m.body.length !== 136) {
            return;
        }
        if (!session.accepted) {
            const proof = this.swan.decrypt(m.body);
            const size = be32(proof, 0);
            const matches = size === session.nonce.length &&
                session.nonce.every((b, i) => proof[8 + i] === b);
            if (!matches) {
                this.log('snap: ' + session.name + "'s proof does not match (accepted anyway)");
            }
            const plain = new Uint8Array(320);
            plain.set(nameField(session.name, 40), 0);
            plain.set(words(ipv4(session.address), this.port, 0, 0, session.uid), 40);
            const message = { flags: F_ACK | F_ONE | F_LOBBY, op: OP.ACCEPTED, user: this.port, seq: 1, ack: m.seq,
                body: this.swan.encrypt(plain) };
            this.note('out', session, message);
            session.accepted = datagram(encodeMessage(message));
        }
        this.transmit(session, session.accepted);
    }

    // Operation 1 to the game endpoint after a challenge login (or alone).
    onConnect(session, m) {
        if (!session.name && m.body.length >= 32) {
            session.name = readName(m.body, 16, 16);
            session.uid = this.nextUser++;
        }
        if (!session.name) {
            return;
        }
        if (m.body.length >= 36 && !session.gameClass) {
            session.gameClass = be32(m.body, 32);
        }
        this.connected(session, m, this.port);
    }

    // The login answer, operation 41 {port (0: keep), 0, user id}; both
    // reliable streams start again from 0.
    connected(session, request, port) {
        const already = session.loggedIn;
        session.loggedIn = true;
        if (!already) {
            session.txRel = 0;
            session.rxNext = 0;
            session.rxEarly.clear();
            session.inflight = [];
            session.waiting = [];
            session.seq0 = [];
            session.series = 0;
        }
        const options = { cmd: request.cmd };
        if (this.login === 'challenge') {
            Object.assign(options, { flags: F_LOBBY, user: this.port, seq: 2 });
        }
        this.message(session, OP.LOGIN_OK, words(port, 0, session.uid), options);
    }

    // --- lobbies ---

    lobbiesOf(gameClass) {
        let list = [...this.lobbies.values()].filter((l) => l.gameClass === gameClass);
        if (!list.length) {
            const names = this.lobbyNames[gameClass] || [this.defaultLobby];
            list = names.map((name) => this.createLobby(name, gameClass));
        }
        return list;
    }

    // The lobbies a game's class has, by name (a game's own settings name the
    // one its Play Now looks for: settings.js). Kept for the class's first
    // lobby list, and opened now when the class has lobbies already.
    nameLobbies(gameClass, names) {
        const wanted = names.map((name) => String(name).trim()).filter(Boolean);
        if (!gameClass || !wanted.length) {
            return;
        }
        this.lobbyNames = { ...this.lobbyNames, [gameClass]: wanted };
        if ([...this.lobbies.values()].some((l) => l.gameClass === gameClass)) {
            wanted.forEach((name) => this.lobbyByName(name, gameClass, true));
        }
    }

    createLobby(name, gameClass) {
        const lobby = { id: this.nextLobby++, name: name.slice(0, 15), gameClass, max: 200 };
        this.lobbies.set(lobby.id, lobby);
        this.log('snap: lobby ' + lobby.id + ' "' + lobby.name + '" for game class ' + gameClass);
        return lobby;
    }

    lobbyByName(name, gameClass, create) {
        this.lobbiesOf(gameClass);
        const found = [...this.lobbies.values()].find((l) => l.gameClass === gameClass &&
            l.name.toLowerCase() === name.toLowerCase());
        return found || (create && name ? this.createLobby(name, gameClass) : null);
    }

    lobbyMembers(id) {
        return [...this.sessions.values()].filter((s) => s.loggedIn && s.lobby === id).length;
    }

    // 36 bytes (ops 71, 72): name[16], users, -, max, status, id
    lobbyEntry(lobby) {
        return concat(nameField(lobby.name, 16), words(this.lobbyMembers(lobby.id), 0, lobby.max, 0, lobby.id));
    }

    onLobbyInfo(session, m) {
        const name = readName(m.body, 0, 16);
        const list = name ? [this.lobbyByName(name, session.gameClass, true)] : this.lobbiesOf(session.gameClass);
        for (const lobby of list) {
            this.message(session, OP.LOBBY_INFO, concat(nameField(lobby.name, 16), words(lobby.id)),
                { flags: F_REL, cmd: m.cmd });
        }
        this.result(session, m, true, list.length);
    }

    // op 14: {0, count, count} + 28 bytes {name[16], id, users, max}
    onLobbies(session, m) {
        const list = this.lobbiesOf(session.gameClass).slice(0, LIST_MAX);
        const entries = list.map((l) => concat(nameField(l.name, 16), words(l.id, this.lobbyMembers(l.id), l.max)));
        this.message(session, OP.LOBBIES, concat(words(0, list.length, list.length), ...entries),
            { flags: F_REL | F_LOBBY, cmd: m.cmd });
    }

    // op 71: {0, count, total} + 36-byte lobby entries, and no op 40 after it
    onGameLobbies(session, m) {
        const all = this.lobbiesOf(session.gameClass);
        const list = all.slice(0, LIST_MAX);
        this.message(session, OP.GAME_LOBBIES, concat(words(0, list.length, all.length), ...list.map((l) => this.lobbyEntry(l))),
            { flags: F_REL | (m.flags & F_LOBBY), cmd: m.cmd });
    }

    // op 72: lobbies matching criteria on NAME, USER, MAXI or LOID; criteria on
    // room attributes make it a room search of the player's lobby.
    onSelectLobbies(session, m) {
        const criteria = parseCriteria(m.body);
        if (criteria.some((c) => ![A_NAME, A_USER, A_MAXI, A_LOID].includes(c.attribute))) {
            return this.onRooms(session, m, false, criteria);
        }
        const named = criteria.find((c) => c.attribute === A_NAME && c.form === 2 && c.text &&
            (c.operator & 0x1f) !== 2);
        if (named) {
            this.lobbyByName(named.text, session.gameClass, true); // a lobby on first use
        }
        const matches = this.lobbiesOf(session.gameClass).filter((lobby) => criteria.every((c) => {
            if (c.form === 2) {
                return c.attribute === A_NAME ? textMatches(lobby.name, c) : true;
            }
            const have = c.attribute === A_USER ? this.lobbyMembers(lobby.id) : c.attribute === A_MAXI ? lobby.max : lobby.id;
            return compare(have, c);
        }));
        const list = matches.slice(0, LIST_MAX);
        return this.message(session, m.op, concat(words(0, matches.length, list.length), ...list.map((l) => this.lobbyEntry(l))),
            { flags: F_REL | (m.flags & F_LOBBY), cmd: m.cmd });
    }

    // --- rooms ---

    members(room) {
        return room.members.map((uid) => this.sessionOf(uid)).filter(Boolean);
    }

    sessionOf(uid) {
        for (const s of this.sessions.values()) {
            if (s.uid === uid && s.loggedIn) {
                return s;
            }
        }
        return null;
    }

    attribute(room, attribute) {
        const value = room.attrs.get(attribute);
        if (value) {
            return value;
        }
        switch (attribute) {
            case A_STAT: return words(room.status);
            case A_MAXI: return words(room.max);
            case A_USER: return words(room.members.length);
            case A_HOST: return words(room.owner);
            case A_LOID: return words(room.lobby);
            case A_NAME: return nameField(room.name, 16);
            default: return words(0);
        }
    }

    // 36 bytes (ops 4, 11, 72): name[16], users, lobby, status, max, id
    roomEntry(room) {
        return concat(nameField(room.name, 16), words(room.members.length, room.lobby, room.status, room.max, room.id));
    }

    // 40 bytes (op 73): name[16], lobby, users, -, status, max, id
    roomEntry40(room) {
        return concat(nameField(room.name, 16), words(room.lobby, room.members.length, 0, room.status, room.max, room.id));
    }

    // 24 bytes: name[16], user id, property size 0
    userEntry(session) {
        return concat(nameField(session.name, 16), words(session.uid, 0));
    }

    onCreateRoom(session, m) {
        if (!session.lobby) {
            session.lobby = this.lobbiesOf(session.gameClass)[0].id;
        }
        let max = m.body.length >= 20 ? be32(m.body, 16) : 4;
        if (!max || max > 64) {
            max = 4;
        }
        // {name[16], max, password[16], word, status}: the room's first status
        // (STAT). The N-Gage 2.0 Play Now creates rooms with 0x10000000 and
        // finds them (op 73) by that bit.
        const status = m.body.length >= 44 ? be32(m.body, 40) : 0;
        const room = {
            id: this.nextRoom++, name: readName(m.body, 0, 16) || 'Room', lobby: session.lobby,
            gameClass: session.gameClass, max, status, owner: session.uid, attrs: new Map(), members: [],
        };
        this.rooms.set(room.id, room);
        this.log('snap: ' + session.name + ' created room ' + room.id + ' "' + room.name + '" (max ' + max + ')');
        this.message(session, OP.CREATE_ROOM, this.roomEntry(room), { flags: F_REL | (m.flags & F_LOBBY), cmd: m.cmd });
        this.result(session, m, true, room.id);
        this.enterRoom(session, room);
    }

    // A room entry: the members already there hear of the newcomer (op 6);
    // the newcomer is told who is host (op 8 HOST) and asks for the list of
    // users itself (op 10), as the N-Gage 2.0 Play Now does after every entry.
    // An entry of its own or of the others besides (as ngage-arena's High
    // Seize server sends them to kkClient 2.1) counts them twice there: Worms
    // World Party then waits for a team from a player who is not there, and
    // Snakes Subsonic gives that player up as disconnected ("host quit").
    enterRoom(session, room) {
        this.leaveRoom(session);
        const others = this.members(room);
        room.members.push(session.uid);
        session.room = room.id;
        if (room.service) {
            // each member's line to the server is its own: the others are not told
            room.service.joined?.(room, session.uid);
            return;
        }
        for (const other of others) {
            this.message(other, OP.JOIN, this.userEntry(session), { flags: F_REL });
        }
        this.message(session, OP.ATTR, concat(words(room.id, A_HOST), words(room.owner)), { flags: F_REL });
        // Until the newcomer has asked who is in the room (the last step of
        // its entry), what the others change in the room waits for it.
        if (others.length) {
            session.entering = this.now();
            session.held = [];
        }
    }

    // The newcomer has entered: what was held back for it goes out, in order.
    settle(session) {
        const held = session.held || [];
        session.entering = 0;
        session.held = [];
        for (const body of held) {
            this.message(session, OP.ATTR, body, { flags: F_REL });
        }
    }

    leaveRoom(session) {
        const room = this.rooms.get(session.room);
        session.room = 0;
        session.entering = 0;
        session.held = [];
        if (!room) {
            return;
        }
        room.members = room.members.filter((uid) => uid !== session.uid);
        const others = this.members(room);
        if (room.service) {
            room.service.left?.(room, session.uid);
            return;
        }
        for (const other of others) {
            this.message(other, OP.LEAVE, words(session.uid), { flags: F_REL });
        }
        if (!others.length) {
            this.rooms.delete(room.id);
            this.log('snap: room ' + room.id + ' closed');
        } else if (room.owner === session.uid) {
            room.owner = others[0].uid;
            for (const other of others) {
                this.message(other, OP.ATTR, concat(words(room.id, A_HOST), words(room.owner)), { flags: F_REL });
            }
        }
    }

    onJoin(session, m) {
        const id = m.body.length >= 4 ? be32(m.body, 0) : 0;
        if (m.flags & F_LOBBY) {
            let lobby = this.lobbies.get(id);
            if (!lobby && m.body.length >= 20) {
                lobby = this.lobbyByName(readName(m.body, 0, 16), session.gameClass, true) ||
                    this.lobbies.get(be32(m.body, 16));
            }
            if (!lobby && id === 0) {
                lobby = this.lobbiesOf(session.gameClass)[0];
            }
            if (!lobby) {
                return this.result(session, m, false, 3); // KK_OBJECT_CAN_NOT_FIND
            }
            this.leaveRoom(session);
            session.lobby = lobby.id;
            return this.result(session, m, true, lobby.id);
        }
        const room = this.rooms.get(id);
        if (!room) {
            return this.result(session, m, false, 3);
        }
        if (session.room !== room.id && room.members.length >= room.max) {
            return this.result(session, m, false, 10); // KK_OBJECT_HAS_MAXIMUM_USER
        }
        if (session.room === room.id) {
            return this.result(session, m, true, room.id);
        }
        this.message(session, OP.CREATE_ROOM, this.roomEntry({ ...room, members: [...room.members, session.uid] }),
            { flags: F_REL, cmd: m.cmd });
        this.result(session, m, true, room.id);
        this.enterRoom(session, room);
        return undefined;
    }

    onLeave(session, m) {
        let id;
        if (m.flags & F_LOBBY) {
            id = session.lobby;
            this.leaveRoom(session);
            session.lobby = 0;
        } else {
            id = session.room;
            this.leaveRoom(session);
        }
        this.result(session, m, true, id);
    }

    // op 11 (rooms of the player's lobby), op 73 (rooms of every lobby of the
    // game class, 40-byte entries) and op 72 with room criteria: open rooms
    // that are not full and match.
    onRooms(session, m, all, criteria = parseCriteria(m.body)) {
        this.serviceRooms(session.gameClass);
        const lobby = m.op === OP.ROOMS && m.body.length >= 4 && this.lobbies.has(be32(m.body, 0))
            ? be32(m.body, 0) : session.lobby;
        const matches = [...this.rooms.values()].filter((room) => {
            if (all || !lobby ? room.gameClass !== session.gameClass : room.lobby !== lobby) {
                return false;
            }
            if (m.op !== OP.ROOMS && room.members.length >= room.max) {
                return false;
            }
            return criteria.every((c) => {
                if (c.form === 2) {
                    const value = c.attribute === A_NAME && !room.attrs.has(A_NAME)
                        ? room.name : readName(this.attribute(room, c.attribute), 0, 16);
                    return textMatches(value, c);
                }
                return compare(be32(this.attribute(room, c.attribute), 0), c);
            });
        });
        const list = matches.slice(0, LIST_MAX);
        const entries = list.map((room) => (all ? this.roomEntry40(room) : this.roomEntry(room)));
        this.message(session, m.op, concat(words(all ? 0 : lobby, matches.length, list.length), ...entries),
            { flags: F_REL | (m.flags & F_LOBBY), cmd: m.cmd });
    }

    // op 10: {where, count, count} + 24-byte user entries
    onUsers(session, m) {
        const lobbyList = !!(m.flags & F_LOBBY);
        const where = lobbyList ? session.lobby : session.room;
        const users = [...this.sessions.values()].filter((s) => s.loggedIn &&
            (lobbyList ? s.lobby === where : s.room === where && where)).slice(0, LIST_MAX);
        this.message(session, OP.USERS, concat(words(where, users.length, users.length), ...users.map((u) => this.userEntry(u))),
            { flags: F_REL | (m.flags & F_LOBBY), cmd: m.cmd });
        if (!lobbyList && session.entering) {
            this.settle(session);
        }
    }

    // op 8 {attribute, value}: kept for the room (STAT is its status, MAXI its
    // size) and passed to the other members as op 8 {room id, attribute, value}
    onSetAttribute(session, m) {
        const room = m.flags & F_LOBBY ? null : this.rooms.get(session.room);
        if (room && m.body.length >= 4) {
            const attribute = be32(m.body, 0);
            const value = m.body.slice(4, 4 + 16);
            room.attrs.set(attribute, value);
            if (attribute === A_STAT && value.length >= 4) {
                room.status = be32(value, 0);
            } else if (attribute === A_MAXI && value.length >= 4 && be32(value, 0) > 0 && be32(value, 0) <= 64) {
                room.max = be32(value, 0);
            }
            for (const other of this.members(room)) {
                if (other === session) {
                    continue;
                }
                const body = concat(words(room.id), m.body.slice(0, 4 + value.length));
                if (other.entering) {
                    // A host starts the game the moment its room is full, and
                    // the joiner's library drops a status that reaches it
                    // while it still reads the room (AMF Bowling: the host
                    // went on to its bowler, the joiner stayed in the menu).
                    other.held.push(body);
                } else {
                    this.message(other, OP.ATTR, body, { flags: F_REL });
                }
            }
        }
        this.result(session, m, true, 0);
    }

    // op 9 {object id, attribute}: answered with op 9 {id, attribute, value},
    // then success (PhantomLink); a lobby has NAME, MAXI and USER
    onGetAttribute(session, m) {
        const id = m.body.length >= 8 ? be32(m.body, 0) : session.room;
        const attribute = m.body.length >= 8 ? be32(m.body, 4) : m.body.length >= 4 ? be32(m.body, 0) : 0;
        let value = words(0);
        const room = this.rooms.get(id);
        const lobby = this.lobbies.get(id);
        if (room) {
            value = this.attribute(room, attribute);
        } else if (lobby) {
            value = attribute === A_NAME ? nameField(lobby.name, 16)
                : attribute === A_MAXI ? words(lobby.max)
                    : attribute === A_USER ? words(this.lobbyMembers(lobby.id)) : words(0);
        }
        if (value.length < 4) {
            value = concat(value, new Uint8Array(4 - value.length));
        }
        if (attribute) {
            this.message(session, OP.ATTR_GET, concat(words(id, attribute), value),
                { flags: F_REL | (m.flags & F_LOBBY), cmd: m.cmd });
        }
        this.result(session, m, true, 0);
    }

    // ops 15 (to the room) and 16 ({count, user ids}, then the data: to some
    // members): passed on with the same operation, reliability and game
    // settings flag; op 16 keeps its list (PhantomLink).
    onData(session, m) {
        const room = this.rooms.get(session.room);
        if (!room) {
            return;
        }
        if (room.service) {
            let payload = m.body;
            if (m.op === OP.PRIVATE_DATA) {
                const count = m.body.length >= 4 ? be32(m.body, 0) : 0;
                payload = m.body.subarray(Math.min(m.body.length, 4 + 4 * count));
            }
            room.service.data(room, session.uid, payload);
            return;
        }
        let targets = null;
        if (m.op === OP.PRIVATE_DATA) {
            const count = m.body.length >= 4 ? be32(m.body, 0) : 0;
            if (count > 32 || m.body.length < 4 + 4 * count) {
                return;
            }
            targets = [];
            for (let i = 0; i < count; i++) {
                targets.push(be32(m.body, 4 + 4 * i));
            }
        }
        // Private data goes out as it came, with its list of receivers: each
        // receiver's ArenaGlue (NAFSNAPUtil) takes it only when its own user
        // id is in that list ("Private data is addressed to me") and hands
        // the game the data after it. The header names the sender.
        const body = m.body;
        const pass = () => {
            for (const other of this.members(room)) {
                if (other === session || (targets && !targets.includes(other.uid))) {
                    continue;
                }
                this.message(other, m.op, body, { flags: m.flags & (F_REL | F_SET), user: session.uid });
            }
        };
        const delay = this.dataDelay.get(room.gameClass) || 0;
        if (delay) {
            this.after(delay, pass);
        } else {
            pass();
        }
    }
}

// --- the page's side ------------------------------------------------------------

// The service object inet.js wants for the local guest's SNAP socket: each
// datagram goes to the server as player `playerId`; answers go back through
// the peer of the guest's latest datagram.
export function udpService(server, playerId, options = {}) {
    let last = null;
    let deliver = null;
    return {
        datagram(peer, bytes) {
            last = peer;
            if (!deliver || server.sessions.get(playerId)?.send !== send) {
                // Operation 45 sends the client back to where it sent this:
                // the address the emulator gave the server's name (inet.js).
                const address = options.address ?? (peer.host ? nameAddress(peer.host) : undefined);
                deliver = server.attach(playerId, send, { ...options, address });
            }
            deliver(bytes);
        },
        detach() {
            server.detach(playerId);
            deliver = null;
        },
    };
    function send(bytes) {
        if (last) {
            last.reply(bytes);
        }
    }
}

// On a page that is not the host's: the guest's datagrams go to the host's
// server through `forward(bytes)` (the room relay); what the relay brings back
// is handed to receive(bytes).
export class SnapRemote {
    constructor(forward) {
        this.forward = forward;
        this.last = null;
        this.counters = { up: 0, down: 0 };
    }

    datagram(peer, bytes) {
        this.last = peer;
        this.counters.up++;
        this.forward(bytes);
    }

    receive(bytes) {
        if (this.last) {
            this.counters.down++;
            this.last.reply(bytes);
        }
    }
}

// Puts the SNAP service on a hub: UDP 9090 of every game's SNAP host.
export function registerSnap(hub, service) {
    hub.registerSuffix('udp', SNAP_SUFFIX, SNAP_PORT, {
        datagram(peer, bytes) {
            if (isSnapHost(peer.host)) {
                service.datagram(peer, bytes);
            }
        },
    });
}
