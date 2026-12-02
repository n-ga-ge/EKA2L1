// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// shell/arena/snap.js: the SNAP game server with made-up clients that behave
// as the documents describe snapcomm (kkClient): the login both ways (the
// challenge with a vector derived here from the documented layout: no real
// capture exists), lobbies, two players creating and joining a room and
// exchanging game data, acknowledgements and resends after a lost datagram,
// repeats and reordering from the client, and the page's transports.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
    SnapServer, SnapRemote, udpService, registerSnap, decodeDatagram, encodeMessage, datagram, parseCriteria,
    OP, F_REL, F_ACK, F_ONE, F_LOBBY, F_MORE, SNAP_HOSTS, isSnapHost,
} from '../shell/arena/snap.js';
import { Blowfish, sha1 } from '../shell/arena/crypto.js';
import { installArena } from '../shell/arena/index.js';

const ascii = (s) => new TextEncoder().encode(s);
const be32 = (b, o) => ((b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]) >>> 0;
const name = (b, o, n) => new TextDecoder().decode(b.subarray(o, o + n)).replace(/\0.*$/s, '');

function words(...values) {
    const out = new Uint8Array(values.length * 4);
    values.forEach((v, i) => new DataView(out.buffer).setUint32(i * 4, v >>> 0));
    return out;
}

function field(text, size) {
    const out = new Uint8Array(size);
    out.set(ascii(text).subarray(0, size - 1));
    return out;
}

function concat(...parts) {
    const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
    let at = 0;
    for (const p of parts) {
        out.set(p, at);
        at += p.length;
    }
    return out;
}

// A login request, operation 44: name[40], JID[60], game class, then the
// LC/MR TLVs (INITIAL_LATENCY, MAX_RETRIES).
function loginBody(user, gameClass) {
    return concat(field(user, 40), field(user + '@ngage-auth', 60), words(gameClass), ascii('LC'), words(3000), ascii('MR'), words(6));
}

// A client in the manner of snapcomm: numbers its reliable messages from 0
// after the login, acknowledges every reliable message it gets, delivers them
// in order, and can lose datagrams on purpose.
class Client {
    constructor(server, id, { gameClass = 4242 } = {}) {
        this.server = server;
        this.id = id;
        this.gameClass = gameClass;
        this.deliver = server.attach(id, (bytes) => this.arrive(bytes));
        this.uid = 0;
        this.cmd = 0;
        this.txRel = 0;
        this.rxNext = 0;
        this.inbox = [];     // reliable messages in order, and unreliable ones, not acks
        this.raw = [];       // every message as it arrived
        this.lose = 0;       // datagrams to lose before the next one arrives
        this.lost = [];
        this.held = new Map();
        this.ackSent = [];
    }

    arrive(bytes) {
        if (this.lose > 0) {
            this.lose--;
            this.lost.push(bytes);
            return;
        }
        for (const m of decodeDatagram(bytes)) {
            this.raw.push(m);
            if (m.op === OP.ACK && (m.flags & F_ACK) && !(m.flags & F_REL)) {
                continue;
            }
            if (!(m.flags & F_REL)) {
                this.inbox.push(m);
                continue;
            }
            this.ack(m.seq);
            if (m.seq < this.rxNext) {
                continue;
            }
            this.held.set(m.seq, m);
            while (this.held.has(this.rxNext)) {
                this.inbox.push(this.held.get(this.rxNext));
                this.held.delete(this.rxNext);
                this.rxNext++;
            }
        }
    }

    ack(seq) {
        this.ackSent.push(seq);
        this.deliver(datagram(encodeMessage({ flags: F_ACK | F_ONE, op: OP.ACK, user: this.uid, seq: 0, ack: seq })));
    }

    // A request; returns the message (with its command sequence).
    wire(op, body = new Uint8Array(0), flags = F_REL | F_ONE, seq) {
        const reliable = !!(flags & F_REL);
        return {
            flags, cmd: (++this.cmd) & 0xff, op, user: this.uid, body,
            seq: seq ?? (reliable ? this.txRel++ : 0),
        };
    }

    send(op, body, flags) {
        const m = this.wire(op, body, flags);
        this.deliver(datagram(encodeMessage(m)));
        return m;
    }

    login() {
        this.send(OP.LOGIN, loginBody(this.id, this.gameClass), F_ONE | F_LOBBY);
        const answer = this.take(OP.LOGIN_OK);
        this.uid = be32(answer.body, 8);
        this.txRel = 0;
        this.rxNext = 0;
        return answer;
    }

    take(op) {
        const at = this.inbox.findIndex((m) => m.op === op);
        assert.ok(at >= 0, this.id + ' expected operation ' + op + ', has ' + this.inbox.map((m) => m.op).join(','));
        return this.inbox.splice(at, 1)[0];
    }

    ops() {
        return this.inbox.map((m) => m.op);
    }

    clear() {
        this.inbox = [];
    }
}

function setup(options = {}) {
    let now = 1_000_000;
    const logs = [];
    const server = new SnapServer({ now: () => now, log: (line) => logs.push(line), ...options });
    return { server, logs, advance: (ms) => { now += ms; server.tick(now); }, clock: () => now };
}

test('framing: one message, several in a datagram, the trailer', () => {
    const one = encodeMessage({ flags: F_REL | F_ONE | F_MORE, cmd: 7, op: OP.ATTR, user: 5, seq: 3, ack: 0, body: ascii('ARNA\0\0\0\x01') });
    const two = encodeMessage({ flags: F_REL | F_ONE, cmd: 8, op: OP.ATTR, user: 5, seq: 0, body: ascii('ARNB\0\0\0\x02') });
    const bytes = datagram(one, two);
    assert.deepEqual([...bytes.subarray(-4)], [0xba, 0x47, 0x66, 0x11]);
    assert.equal(((bytes[0] << 8) | bytes[1]) & 0x3ff, 24);
    const messages = decodeDatagram(bytes);
    assert.equal(messages.length, 2);
    assert.deepEqual(messages.map((m) => [m.op, m.cmd, m.seq, m.flags]), [[8, 7, 3, 0xa800], [8, 8, 0, 0xa000]]);
    assert.equal(decodeDatagram(ascii('not snap at all, really')), null);
    // the trailer's last byte is not checked (PhantomLink: the client sends 11)
    const other = bytes.slice();
    other[other.length - 1] = 0x00;
    assert.equal(decodeDatagram(other).length, 2);
});

test('direct login: operation 44 answered by 41 {0, 0, user id}', () => {
    const { server } = setup();
    const ann = new Client(server, 'ann');
    const answer = ann.login();
    assert.equal(answer.flags & 0xf000, F_ONE);
    assert.equal(be32(answer.body, 0), 0);
    assert.equal(answer.cmd, 1);
    assert.ok(ann.uid > 0);
    const bo = new Client(server, 'bo');
    bo.login();
    assert.notEqual(bo.uid, ann.uid);
    assert.deepEqual(server.stats().sessions.map((s) => [s.name, s.gameClass, s.loggedIn]), [['ann', 4242, true], ['bo', 4242, true]]);
});

test('challenge login: 44, 64, 65, 45, then 1 and 41, with the key from the Jabber password', () => {
    // A vector derived from the documented layout (ngage-arena snap/protocol.md):
    // the client decrypts operation 64 with SNAP-SWAN, the nonce with
    // SHA-1(password + salt), and sends it back in operation 65.
    const password = 'kayak';
    const key = sha1(ascii(password));
    const { server } = setup({ login: 'challenge', keyFor: (who) => (who === 'Ann' ? key : null), address: '10.0.0.9' });
    const ann = new Client(server, 'Ann');
    ann.send(OP.LOGIN, loginBody('Ann', 4242), F_ONE | F_LOBBY);
    const challenge = ann.take(OP.CHALLENGE);
    assert.equal(challenge.body.length, 280);
    const swan = new Blowfish('SNAP-SWAN');
    const plain = swan.decrypt(challenge.body);
    assert.equal(be32(plain, 0), 0);      // status
    assert.equal(be32(plain, 4), 0);      // salt length: empty
    const encryptedLength = be32(plain, 136);
    const nonceLength = be32(plain, 140);
    assert.equal(nonceLength, 32);
    const nonce = new Blowfish(sha1(concat(ascii(password)))).decrypt(plain.subarray(148, 148 + encryptedLength)).subarray(0, nonceLength);

    // the client asks again before it answers: the same challenge
    ann.send(OP.LOGIN, loginBody('Ann', 4242), F_ONE | F_LOBBY);
    assert.deepEqual(ann.take(OP.CHALLENGE).body, challenge.body);

    const proof = new Uint8Array(136);
    proof.set(words(nonceLength), 0);
    proof.set(nonce, 8);
    const sent = ann.wire(OP.PROOF, swan.encrypt(proof), F_ONE | F_LOBBY, 9);
    ann.deliver(datagram(encodeMessage(sent)));
    const accepted = ann.take(OP.ACCEPTED);
    assert.equal(accepted.flags, 0x7000);
    assert.equal(accepted.seq, 1);
    assert.equal(accepted.ack, 9);
    const body = swan.decrypt(accepted.body);
    assert.equal(body.length, 320);
    assert.equal(name(body, 0, 40), 'Ann');
    assert.equal(be32(body, 40), (10 << 24 | 9) >>> 0);
    assert.equal(be32(body, 44), 9090);
    const uid = be32(body, 56);
    assert.ok(uid > 0);

    const connect = concat(new Uint8Array(16), field('Ann', 16), words(4242), new Uint8Array(312 - 36));
    ann.send(OP.CONNECT, connect, F_ONE);
    const done = ann.take(OP.LOGIN_OK);
    assert.equal(done.seq, 2);
    assert.deepEqual([be32(done.body, 0), be32(done.body, 4), be32(done.body, 8)], [9090, 0, uid]);
    assert.ok(server.stats().sessions[0].loggedIn);
});

test('a proof that does not match is accepted anyway (any password is)', () => {
    const { server, logs } = setup({ login: 'challenge' });
    const bo = new Client(server, 'Bo');
    bo.send(OP.LOGIN, loginBody('Bo', 1), F_ONE | F_LOBBY);
    bo.take(OP.CHALLENGE);
    bo.send(OP.PROOF, new Blowfish('SNAP-SWAN').encrypt(new Uint8Array(136)), F_ONE | F_LOBBY);
    bo.take(OP.ACCEPTED);
    assert.ok(logs.some((l) => /does not match/.test(l)));
});

test('lobbies: one on first use, by name, listed by 71, 14 and 72', () => {
    const { server } = setup({ lobbies: { 77: ['Freestyle', 'Ranked'] } });
    const ann = new Client(server, 'ann');
    ann.login();
    ann.send(OP.GAME_LOBBIES, new Uint8Array(0), F_REL | F_ONE | F_LOBBY);
    const list = ann.take(OP.GAME_LOBBIES);
    assert.deepEqual([be32(list.body, 0), be32(list.body, 4), be32(list.body, 8)], [0, 1, 1]);
    assert.equal(name(list.body, 12, 16), 'Lobby');
    assert.equal(be32(list.body, 12 + 24), 200);
    const lobbyId = be32(list.body, 12 + 32);
    assert.equal(ann.inbox.length, 0, 'no operation 40 after 71');

    ann.send(OP.LOBBY_INFO, field('Duel', 16), F_REL | F_ONE | F_LOBBY);
    const duel = ann.take(OP.LOBBY_INFO);
    assert.equal(name(duel.body, 0, 16), 'Duel');
    const ok = ann.take(OP.OK);
    assert.deepEqual([be32(ok.body, 0), be32(ok.body, 4)], [OP.LOBBY_INFO, 1]);

    ann.send(OP.LOBBIES, new Uint8Array(0), F_REL | F_ONE | F_LOBBY);
    const all = ann.take(OP.LOBBIES);
    assert.equal(be32(all.body, 4), 2);
    assert.deepEqual([name(all.body, 12, 16), be32(all.body, 28)], ['Lobby', lobbyId]);

    // op 72 with NAME = "Duel" (text form): exactly that lobby
    const criteria = concat(words(0), Uint8Array.from([1, 0, 0, 0]), ascii('NAME'), Uint8Array.from([0x41]), field('Duel', 16));
    assert.equal(parseCriteria(criteria)[0].text, 'Duel');
    ann.send(OP.SELECT_LOBBIES, criteria, F_REL | F_ONE | F_LOBBY);
    const found = ann.take(OP.SELECT_LOBBIES);
    assert.equal(be32(found.body, 4), 1);
    assert.equal(name(found.body, 12, 16), 'Duel');

    const bo = new Client(server, 'bo', { gameClass: 77 });
    bo.login();
    bo.send(OP.GAME_LOBBIES, new Uint8Array(0), F_REL | F_ONE | F_LOBBY);
    const configured = bo.take(OP.GAME_LOBBIES);
    assert.deepEqual([name(configured.body, 12, 16), name(configured.body, 48, 16)], ['Freestyle', 'Ranked']);
});

test('two players: a room is created, found, joined, and game data passes between them', () => {
    const { server } = setup();
    const ann = new Client(server, 'Ann');
    const bo = new Client(server, 'Bo');
    ann.login();
    bo.login();
    // both enter the class's lobby
    for (const c of [ann, bo]) {
        c.send(OP.GAME_LOBBIES, new Uint8Array(0), F_REL | F_ONE | F_LOBBY);
        const lobby = be32(c.take(OP.GAME_LOBBIES).body, 12 + 32);
        // op 6 packed with op 13 (player state), as the client sends them
        const join = c.wire(OP.JOIN, words(lobby), F_REL | F_ONE | F_LOBBY | F_MORE);
        const state = { ...c.wire(OP.PLAYER_STATE, words(1), F_REL | F_ONE), seq: 0 };
        c.txRel = join.seq + 1;
        c.deliver(datagram(encodeMessage(join), encodeMessage(state)));
        const ok = c.take(OP.OK);
        assert.deepEqual([be32(ok.body, 0), be32(ok.body, 4)], [OP.JOIN, lobby]);
        assert.equal(ok.flags & F_LOBBY, F_LOBBY);
        assert.equal(ok.cmd, join.cmd);
        assert.deepEqual([be32(c.take(OP.OK).body, 0)], [OP.PLAYER_STATE]);
    }

    // Ann creates a room: op 4 entry, op 40, HOST (op 8); no entry of her own
    const create = ann.send(OP.CREATE_ROOM, concat(field('Duel of Ann', 16), words(2), new Uint8Array(16), words(0, 0)));
    assert.deepEqual(ann.ops(), [OP.CREATE_ROOM, OP.OK, OP.ATTR]);
    const entry = ann.take(OP.CREATE_ROOM);
    const roomId = be32(entry.body, 32);
    assert.equal(name(entry.body, 0, 16), 'Duel of Ann');
    assert.equal(be32(entry.body, 28), 2);
    const created = ann.take(OP.OK);
    assert.deepEqual([be32(created.body, 0), be32(created.body, 4), created.cmd], [OP.CREATE_ROOM, roomId, create.cmd]);
    const host = ann.take(OP.ATTR);
    assert.deepEqual([be32(host.body, 0), name(host.body, 4, 4), be32(host.body, 8)], [roomId, 'HOST', ann.uid]);

    // four attributes in one datagram (the first numbered, with 0x0800; the
    // rest with sequence 0), then the room status
    const attrs = ['ARNA', 'ARNB', 'ARNC', 'ARND'].map((a, i) => {
        const m = ann.wire(OP.ATTR, concat(ascii(a), words(i + 1)), F_REL | F_ONE | (i === 0 ? F_MORE : 0));
        if (i > 0) {
            m.seq = 0;
        }
        return m;
    });
    ann.txRel = attrs[0].seq + 1;
    ann.deliver(datagram(...attrs.map(encodeMessage)));
    const confirmations = [ann.take(OP.OK), ann.take(OP.OK), ann.take(OP.OK), ann.take(OP.OK)];
    assert.deepEqual(confirmations.map((m) => m.cmd), attrs.map((m) => m.cmd));
    ann.send(OP.ATTR, concat(ascii('STAT'), words(0x90000000)));
    ann.take(OP.OK);

    // Bo searches the rooms of every lobby (op 73: open rooms, 40-byte entries)
    const search = concat(words(0), Uint8Array.from([2, 0, 0, 0]),
        ascii('STAT'), Uint8Array.from([0x21]), words(0x90000000, 0xf0000000),
        ascii('USER'), Uint8Array.from([0x06]), words(0x7fff));
    bo.send(OP.SELECT_ROOMS, search, F_REL | F_ONE | F_LOBBY);
    const rooms = bo.take(OP.SELECT_ROOMS);
    assert.deepEqual([be32(rooms.body, 4), be32(rooms.body, 8)], [1, 1]);
    const room40 = rooms.body.subarray(12, 52);
    assert.equal(name(room40, 0, 16), 'Duel of Ann');
    assert.equal(be32(room40, 16), server.stats().sessions[1].lobby);
    assert.deepEqual([be32(room40, 20), be32(room40, 28), be32(room40, 32), be32(room40, 36)], [1, 0x90000000, 2, roomId]);

    // Bo joins: the room entry, op 40, HOST; Ann hears of him; Bo asks for
    // the users (op 10) and finds each of them once
    bo.send(OP.JOIN, concat(words(roomId), new Uint8Array(16), words(0)));
    assert.deepEqual(bo.ops(), [OP.CREATE_ROOM, OP.OK, OP.ATTR]);
    assert.equal(be32(bo.take(OP.CREATE_ROOM).body, 16), 2);
    assert.equal(be32(bo.take(OP.OK).body, 4), roomId);
    assert.equal(be32(bo.take(OP.ATTR).body, 8), ann.uid);
    bo.send(OP.USERS, words(roomId));
    const inRoom = bo.take(OP.USERS);
    assert.deepEqual([be32(inRoom.body, 4), name(inRoom.body, 12, 16), name(inRoom.body, 36, 16)], [2, 'Ann', 'Bo']);
    const arrived = ann.take(OP.JOIN);
    assert.deepEqual([name(arrived.body, 0, 16), be32(arrived.body, 16)], ['Bo', bo.uid]);

    // later attribute changes reach the other member
    ann.send(OP.ATTR, concat(ascii('STAT'), words(0x91000000)));
    ann.take(OP.OK);
    const change = bo.take(OP.ATTR);
    assert.deepEqual([be32(change.body, 0), name(change.body, 4, 4), be32(change.body, 8)], [roomId, 'STAT', 0x91000000]);
    // and can be read (op 9)
    bo.send(OP.ATTR_GET, concat(words(roomId), ascii('ARNC')));
    const read = bo.take(OP.ATTR_GET);
    assert.equal(be32(read.body, 8), 3);
    bo.take(OP.OK);
    // the room is full now: a search does not show it
    bo.send(OP.SELECT_ROOMS, search, F_REL | F_ONE | F_LOBBY);
    assert.equal(be32(bo.take(OP.SELECT_ROOMS).body, 4), 0);
    // the room's users (op 10)
    ann.send(OP.USERS, new Uint8Array(0));
    const users = ann.take(OP.USERS);
    assert.deepEqual([be32(users.body, 4), name(users.body, 12, 16), name(users.body, 36, 16)], [2, 'Ann', 'Bo']);

    // game data: reliable to the room, unreliable, to one user; 17 is dropped
    ann.send(OP.DATA, ascii('turn 1'), F_REL | F_ONE | 0x0400);
    const data = bo.take(OP.DATA);
    assert.equal(new TextDecoder().decode(data.body), 'turn 1');
    assert.equal(data.flags & 0x8400, 0x8400);
    assert.equal(data.user, ann.uid);
    bo.send(OP.DATA, ascii('ping'), F_ONE);
    const quick = ann.take(OP.DATA);
    assert.equal(quick.flags & F_REL, 0);
    assert.equal(new TextDecoder().decode(quick.body), 'ping');
    bo.send(OP.PRIVATE_DATA, concat(words(1, ann.uid), ascii('psst')));
    const secret = ann.take(OP.PRIVATE_DATA);
    assert.equal(new TextDecoder().decode(secret.body.subarray(8)), 'psst');
    // as it was sent: the receiver finds itself in the list, the header names the sender
    assert.deepEqual([be32(secret.body, 0), be32(secret.body, 4)], [1, ann.uid]);
    assert.equal(secret.user, bo.uid);
    // an echo packet comes back to its sender
    bo.send(20, Uint8Array.from([0x4b]), F_REL | F_ONE);
    assert.deepEqual([...bo.take(20).body], [0x4b]);
    bo.send(OP.TO_SERVER, ascii('to nobody'));
    assert.equal(ann.inbox.length, 0);

    // Ann leaves: Bo hears it and becomes the host; then Bo leaves and the room closes
    ann.send(OP.LEAVE, new Uint8Array(0));
    assert.equal(be32(ann.take(OP.OK).body, 4), roomId);
    assert.equal(be32(bo.take(OP.LEAVE).body, 0), ann.uid);
    assert.equal(be32(bo.take(OP.ATTR).body, 8), bo.uid);
    bo.send(OP.LEAVE, new Uint8Array(0));
    bo.take(OP.OK);
    assert.equal(server.stats().rooms.length, 0);
});

test('a reliable message lost on the way to the client is sent again until acknowledged', () => {
    const { server, advance } = setup();
    const ann = new Client(server, 'Ann');
    const bo = new Client(server, 'Bo');
    ann.login();
    bo.login();
    ann.send(OP.CREATE_ROOM, concat(field('R', 16), words(4), new Uint8Array(24)));
    const roomId = be32(ann.take(OP.CREATE_ROOM).body, 32);
    bo.send(OP.JOIN, concat(words(roomId), new Uint8Array(20)));
    ann.clear();
    bo.clear();

    bo.lose = 1;
    ann.send(OP.DATA, ascii('move'), F_REL | F_ONE);
    assert.equal(bo.lost.length, 1);
    assert.equal(bo.inbox.length, 0);
    advance(500);
    assert.equal(bo.inbox.length, 0, 'not yet');
    advance(600);
    assert.equal(new TextDecoder().decode(bo.take(OP.DATA).body), 'move');
    const before = server.counters.resends;
    advance(10_000);
    assert.equal(server.counters.resends, before, 'acknowledged: no more resends');

    // lost twice: 1 s, then 2 s later
    bo.lose = 2;
    ann.send(OP.DATA, ascii('again'), F_REL | F_ONE);
    advance(1000);
    advance(1500);
    assert.equal(bo.inbox.length, 0);
    advance(500);
    assert.equal(new TextDecoder().decode(bo.take(OP.DATA).body), 'again');
});

test('a newcomer hears what changed in the room once it has entered, not while it enters', () => {
    const { server, advance } = setup();
    const ann = new Client(server, 'Ann');
    const bo = new Client(server, 'Bo');
    const cy = new Client(server, 'Cy');
    for (const c of [ann, bo, cy]) {
        c.login();
        c.send(OP.GAME_LOBBIES, new Uint8Array(0), F_REL | F_ONE | F_LOBBY);
        c.send(OP.JOIN, words(be32(c.take(OP.GAME_LOBBIES).body, 12 + 32)), F_REL | F_ONE | F_LOBBY);
        c.take(OP.OK);
    }
    ann.send(OP.CREATE_ROOM, concat(field('Lane 1', 16), words(3), new Uint8Array(16), words(0, 0)));
    const roomId = be32(ann.take(OP.CREATE_ROOM).body, 32);
    ann.clear();

    // Bo joins, and Ann, whose room is full enough, starts the game at once:
    // her status reaches the server before Bo has asked who is in the room
    bo.send(OP.JOIN, concat(words(roomId), new Uint8Array(16), words(0)));
    ann.send(OP.ATTR, concat(ascii('STAT'), words(0xd0000000)));
    ann.send(OP.ATTR, concat(ascii('ARNA'), words(1)));
    assert.deepEqual(bo.ops(), [OP.CREATE_ROOM, OP.OK, OP.ATTR]);          // his entry and HOST, nothing of the start yet
    bo.take(OP.CREATE_ROOM); bo.take(OP.OK); bo.take(OP.ATTR);
    bo.send(OP.ATTR_GET, concat(words(roomId), ascii('ARNA')));
    assert.deepEqual(bo.ops(), [OP.ATTR_GET, OP.OK]);
    bo.take(OP.ATTR_GET); bo.take(OP.OK);
    bo.send(OP.USERS, words(roomId));
    assert.deepEqual(bo.ops(), [OP.USERS, OP.ATTR, OP.ATTR]);             // the list, then what was held, in order
    bo.take(OP.USERS);
    const status = bo.take(OP.ATTR);
    assert.deepEqual([be32(status.body, 0), name(status.body, 4, 4), be32(status.body, 8)], [roomId, 'STAT', 0xd0000000]);
    assert.equal(name(bo.take(OP.ATTR).body, 4, 4), 'ARNA');
    // from then on a change reaches him as it is made
    ann.send(OP.ATTR, concat(ascii('ARNB'), words(2)));
    assert.equal(name(bo.take(OP.ATTR).body, 4, 4), 'ARNB');

    // Cy never asks for the users: what was held goes out after three seconds
    cy.send(OP.JOIN, concat(words(roomId), new Uint8Array(16), words(0)));
    cy.take(OP.CREATE_ROOM); cy.take(OP.OK); cy.take(OP.ATTR);
    ann.send(OP.ATTR, concat(ascii('ARNC'), words(3)));
    assert.deepEqual(cy.ops(), []);
    advance(2000);
    assert.deepEqual(cy.ops(), []);
    advance(1500);
    assert.equal(name(cy.take(OP.ATTR).body, 4, 4), 'ARNC');
    // a member that left while entering is sent nothing more
    cy.send(OP.LEAVE, new Uint8Array(0));
    cy.take(OP.OK);
    ann.send(OP.ATTR, concat(ascii('ARND'), words(4)));
    advance(4000);
    assert.deepEqual(cy.ops(), []);
});

test('game data of a class with a delay reaches the others that much later, in order', () => {
    const { server, advance } = setup({ dataDelay: new Map([[4242, 300]]) });
    const ann = new Client(server, 'Ann');
    const bo = new Client(server, 'Bo');
    for (const c of [ann, bo]) {
        c.login();
        c.send(OP.GAME_LOBBIES, new Uint8Array(0), F_REL | F_ONE | F_LOBBY);
        c.send(OP.JOIN, words(be32(c.take(OP.GAME_LOBBIES).body, 12 + 32)), F_REL | F_ONE | F_LOBBY);
        c.take(OP.OK);
    }
    ann.send(OP.CREATE_ROOM, concat(field('Lane 1', 16), words(2), new Uint8Array(16), words(0, 0)));
    const roomId = be32(ann.take(OP.CREATE_ROOM).body, 32);
    bo.send(OP.JOIN, concat(words(roomId), new Uint8Array(16), words(0)));
    bo.send(OP.USERS, words(roomId));
    ann.clear();
    bo.clear();
    ann.send(OP.DATA, ascii('ping 1'));
    advance(100);
    ann.send(OP.DATA, ascii('ping 2'));
    bo.send(OP.DATA, ascii('pong'));
    assert.deepEqual([ann.ops(), bo.ops()], [[], []]);
    advance(150);
    assert.deepEqual([ann.ops(), bo.ops()], [[], []]);                       // 250 ms: nothing yet
    advance(60);
    assert.equal(new TextDecoder().decode(bo.take(OP.DATA).body), 'ping 1');   // 310 ms: the first
    assert.deepEqual([ann.ops(), bo.ops()], [[], []]);
    advance(100);
    assert.equal(new TextDecoder().decode(bo.take(OP.DATA).body), 'ping 2');
    assert.equal(new TextDecoder().decode(ann.take(OP.DATA).body), 'pong');
    // a class without one passes game data on at once
    const fast = setup();
    const cy = new Client(fast.server, 'Cy');
    const di = new Client(fast.server, 'Di');
    for (const c of [cy, di]) {
        c.login();
        c.send(OP.GAME_LOBBIES, new Uint8Array(0), F_REL | F_ONE | F_LOBBY);
        c.send(OP.JOIN, words(be32(c.take(OP.GAME_LOBBIES).body, 12 + 32)), F_REL | F_ONE | F_LOBBY);
    }
    cy.send(OP.CREATE_ROOM, concat(field('Lane 2', 16), words(2), new Uint8Array(16), words(0, 0)));
    di.send(OP.JOIN, concat(words(be32(cy.take(OP.CREATE_ROOM).body, 32)), new Uint8Array(16), words(0)));
    cy.send(OP.DATA, ascii('now'));
    assert.equal(new TextDecoder().decode(di.take(OP.DATA).body), 'now');
});

test('the client resending, reordering and sending a series: each request once, in order', () => {
    const { server } = setup();
    const ann = new Client(server, 'Ann');
    ann.login();
    const lobbyQuery = ann.wire(OP.GAME_LOBBIES, new Uint8Array(0), F_REL | F_ONE | F_LOBBY);
    const twice = datagram(encodeMessage(lobbyQuery));
    ann.deliver(twice);
    ann.deliver(twice); // our acknowledgement was lost: the client sends it again
    assert.equal(ann.inbox.filter((m) => m.op === OP.GAME_LOBBIES).length, 1);
    assert.equal(ann.raw.filter((m) => m.op === OP.ACK && m.ack === lobbyQuery.seq).length, 2, 'acknowledged both times');
    ann.clear();

    // seq 2 arrives before seq 1: held until 1 comes
    const first = ann.wire(OP.LOBBY_INFO, field('First', 16), F_REL | F_ONE | F_LOBBY);
    const second = ann.wire(OP.LOBBY_INFO, field('Second', 16), F_REL | F_ONE | F_LOBBY);
    ann.deliver(datagram(encodeMessage(second)));
    assert.equal(ann.inbox.length, 0);
    ann.deliver(datagram(encodeMessage(first)));
    assert.deepEqual(ann.inbox.filter((m) => m.op === OP.LOBBY_INFO).map((m) => name(m.body, 0, 16)), ['First', 'Second']);
    ann.clear();

    // a series: one numbered message with 0x0800, the rest alone with stale numbers
    const head = ann.wire(OP.PLAYER_STATE, words(1), F_REL | F_ONE | F_MORE);
    const rest = [ann.wire(OP.PLAYER_STATE, words(2), F_REL | F_ONE, 0x03000000), ann.wire(OP.PLAYER_STATE, words(3), F_REL | F_ONE, 1)];
    ann.txRel = head.seq + 1;
    ann.deliver(datagram(encodeMessage(head)));
    rest.forEach((m) => ann.deliver(datagram(encodeMessage(m))));
    rest.forEach((m) => ann.deliver(datagram(encodeMessage(m)))); // and again: repeats are ignored
    assert.deepEqual(ann.inbox.filter((m) => m.op === OP.OK).map((m) => m.cmd), [head.cmd, ...rest.map((m) => m.cmd)]);
    assert.ok(ann.raw.filter((m) => m.op === OP.ACK && m.ack === head.seq).length >= 3, 'the series is acknowledged by its number');
});

test('a silent player is logged out and its room told; it can log in again; a detached one is gone', () => {
    const { server, advance } = setup({ idleMs: 60_000 });
    const ann = new Client(server, 'Ann');
    const bo = new Client(server, 'Bo');
    ann.login();
    bo.login();
    ann.send(OP.CREATE_ROOM, concat(field('R', 16), words(4), new Uint8Array(24)));
    const roomId = be32(ann.take(OP.CREATE_ROOM).body, 32);
    bo.send(OP.JOIN, concat(words(roomId), new Uint8Array(20)));
    ann.clear();
    advance(30_000);
    ann.send(OP.USERS, new Uint8Array(0));
    advance(40_000);
    assert.equal(server.sessions.get('Bo').loggedIn, false);
    assert.equal(be32(ann.take(OP.LEAVE).body, 0), bo.uid);
    const before = bo.uid;
    bo.login();
    assert.notEqual(bo.uid, before);
    server.detach('Ann');
    assert.equal(server.sessions.has('Ann'), false);
    assert.equal(server.stats().rooms.length, 0);
});

test('the page transports: udpService answers through the latest peer; SnapRemote carries another page', () => {
    const { server } = setup();
    const replies = [];
    const service = udpService(server, 'local');
    const peer = { reply: (bytes) => replies.push(bytes) };
    const login = encodeMessage({ flags: F_ONE | F_LOBBY, cmd: 1, op: OP.LOGIN, body: loginBody('Ann', 5) });
    service.datagram(peer, datagram(login));
    assert.equal(decodeDatagram(replies[0])[0].op, OP.LOGIN_OK);

    // a second page: its guest's datagrams go over a relay to the host's server
    const toGuest = [];
    let hostSide;
    const remote = new SnapRemote((bytes) => hostSide(bytes));
    hostSide = server.attach('page-2', (bytes) => remote.receive(bytes));
    remote.datagram({ reply: (bytes) => toGuest.push(bytes) },
        datagram(encodeMessage({ flags: F_ONE | F_LOBBY, cmd: 1, op: OP.LOGIN, body: loginBody('Bo', 5) })));
    assert.equal(decodeDatagram(toGuest[0])[0].op, OP.LOGIN_OK);
    assert.deepEqual(remote.counters, { up: 1, down: 1 });
    assert.deepEqual(server.stats().sessions.map((s) => s.name), ['Ann', 'Bo']);

    // every game's SNAP host is answered, by its pattern; nothing else under the suffix is
    const registered = [];
    const got = [];
    registerSnap({ registerSuffix: (proto, suffix, port, s) => registered.push([proto + ' ' + suffix + ':' + port, s]) },
        { datagram: (peer, bytes) => got.push(peer.host + ' ' + bytes.length) });
    assert.deepEqual(registered.map((r) => r[0]), ['udp .arena.n-gage.com:9090']);
    for (const host of [...SNAP_HOSTS, 'snap.a-game-not-seen-yet.arena.n-gage.com']) {
        assert.ok(isSnapHost(host), host);
        assert.ok(host.endsWith('.arena.n-gage.com'));
    }
    for (const host of ['new.arena.n-gage.com', 'imps.arena.n-gage.com', 'snap.arena.n-gage.com', 'snap.x.y.arena.n-gage.com',
        'snap.mhp.arena.n-gage.com.example', '']) {
        assert.equal(isSnapHost(host), false, host);
    }
    registered[0][1].datagram({ host: 'snap.empires3.arena.n-gage.com' }, new Uint8Array(3));
    registered[0][1].datagram({ host: 'imps.arena.n-gage.com' }, new Uint8Array(5));
    assert.deepEqual(got, ['snap.empires3.arena.n-gage.com 3']);
});

test('installArena puts all three on a hub and hands the Jabber password to the SNAP challenge', () => {
    const services = new Map();
    const hub = {
        register: (proto, host, port, service) => services.set(proto + ' ' + host + ':' + port, service),
        registerSuffix: (proto, suffix, port, service) => services.set(proto + ' *' + suffix + ':' + port, service),
    };
    const arena = installArena(hub, { snapOptions: { login: 'challenge' } });
    try {
        assert.ok(services.has('tcp new.arena.n-gage.com:80'));
        assert.ok(services.has('tcp imps.arena.n-gage.com:5222'));
        assert.ok(services.has('udp *.arena.n-gage.com:9090'));
        const xmppConn = { host: 'imps.arena.n-gage.com', port: 5222, write() {}, end() {} };
        services.get('tcp imps.arena.n-gage.com:5222').accept(xmppConn);
        const verifier = Buffer.from(sha1(ascii('kayak'))).toString('hex');
        xmppConn.onread(ascii("<stream:stream xmlns:stream='http://etherx.jabber.org/streams'><iq type='set' id='a'>" +
            "<query xmlns='jabber:iq:auth'><username>Ann</username><password>" + verifier + '</password></query></iq>'));
        assert.deepEqual([...arena.keyFor('ann')], [...sha1(ascii('kayak'))]);
        assert.ok(arena.stats().xmpp.logins === 1);
    } finally {
        arena.stop();
    }
});
