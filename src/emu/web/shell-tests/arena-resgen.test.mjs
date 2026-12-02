// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reset Generation's game server (shell/arena/resgen.js, resgen-data.js):
// the engine's message layer, the battle data in its layouts (made up here:
// a 2 by 2 map, no game's data), and two made-up phones in the SNAP server
// that log in to CasinoSystem, are matched, take their seats and play the
// first phase of a battle.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { SnapServer, decodeDatagram, encodeMessage, datagram, OP, F_REL, F_ACK, F_ONE, F_LOBBY } from '../shell/arena/snap.js';
import {
    frames, frameReader, zlibStore, inflate, parseMessage, writeMessage, resetGeneration, RESGEN_CLASS,
} from '../shell/arena/resgen.js';
import { readCaptures, parseGame, battleStart, seedRng, rngNext, rngBytes, describeCapture, newestCaptures } from '../shell/arena/resgen-data.js';
import { installRoomArena, DATA_CAPTURES } from '../shell/arena/room.js';

const ascii = (s) => new TextEncoder().encode(s);
const be32 = (b, o) => ((b[o] << 24) | (b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]) >>> 0;

function concat(...parts) {
    const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
    let at = 0;
    for (const p of parts) { out.set(p, at); at += p.length; }
    return out;
}
const words = (...values) => { const out = new Uint8Array(values.length * 4); values.forEach((v, i) => new DataView(out.buffer).setUint32(i * 4, v >>> 0)); return out; };
const le = (v) => { const b = new Uint8Array(4); new DataView(b.buffer).setInt32(0, v | 0, true); return b; };
const u8 = (v) => Uint8Array.of(v);
const str = (t) => concat(le(1), le(t.length), le(t.length), ascii(t));
const field = (text, size) => { const out = new Uint8Array(size); out.set(ascii(text).subarray(0, size - 1)); return out; };
const djb2 = (name) => { let h = 5381; for (const c of name) h = (Math.imul(h, 33) + c.charCodeAt(0)) | 0; return h; };

// --- made-up battle data, in the engine's layouts ---

const hero = (type) => concat(str(type), str(''), ...Array(6).fill(le(0)), le(0), le(0), u8(0), le(0));
const grid = (w, h) => concat(le(w), le(h), le(0), le(0), new Uint8Array(4 * w * h));

function madeUpGame({ castles = 2, rng = seedRng(99) } = {}) {
    return concat(
        str('Reset Generation v. 0'), le(7), le(2), le(2),
        le(1), le(1), le(0), le(0), le(0),
        le(djb2('NumberOfCannonsInCastle')), le(2),
        le(djb2('IsNumCannonsEqualToNumPrincesses')), u8(0),
        le(castles), ...Array.from({ length: castles }, (_, i) => concat(le(i + 1), le(i), le(0), le(1), le(1), le(2), u8(1))),
        grid(2, 2), grid(2, 2), le(0),
        le(castles + 2), le(2),
        concat(le(2), le(1), le(0), le(0), str(''), u8(0), hero('NINJA')),
        concat(le(0), le(2), le(0), le(0), str(''), u8(0), hero('PLUMBER')),
        le(1), le(0),
        ...Array(6).fill(le(0)), le(9), ...[-1, -1, 20000, -1, 20000, 20000, -1, -1, -1].map(le),
        le(2), hero('PLUMBER'), hero('NINJA'),
        le(0), hero('PRINCESS'),
        le(0), le(0), le(0), le(0),
        le(1),
        ...Array(8).fill(le(0)),
        le(0),
        rngBytes(rng),
        new Uint8Array(40)); // the rest of the stream's buffer
}

function madeUpSnapshot(rng) {
    const battlefield = concat(new Uint8Array(16).fill(0x5a), rngBytes(rng), le(0), le(0), le(0), le(0), u8(0), u8(0), le(0), le(1), new Uint8Array(8));
    return concat(Uint8Array.of(0xef, 0xbe, 0xad, 0xde), le(battlefield.length), battlefield, le(4), le(0), le(4), le(0), u8(0), u8(0), le(0));
}

function madeUpCaptures(...seats) {
    return concat(...seats.map((n) => {
        const rng = seedRng(1000 + n);
        rngNext(rng);
        const game = madeUpGame({ castles: n, rng });
        const snapshot = madeUpSnapshot(rng);
        return concat(ascii('RGTP'), le(game.length), game, le(snapshot.length), snapshot);
    }));
}

test('the message layer: one frame, several, and bytes split anywhere', () => {
    const small = frames(0x11, Uint8Array.of(0, 5, 1, 2));
    assert.equal(small.length, 1);
    assert.deepEqual([...small[0]], [5, 0, 0x11, 0, 5, 1, 2]);
    const big = frames(0x16, new Uint8Array(2000).map((_, i) => i & 0xff));
    assert.equal(big.length, 3);
    assert.deepEqual(big.map((f) => (f[0] | (f[1] << 8)) >> 10), [1, 2, 0]);
    const read = frameReader();
    const all = concat(...small, ...big);
    const got = [];
    for (let at = 0; at < all.length; at += 7) got.push(...read(all.subarray(at, at + 7)));
    assert.equal(got.length, 2);
    assert.deepEqual([...got[0]], [0x11, 0, 5, 1, 2]);
    assert.equal(got[1].length, 2001);
    assert.equal(got[1][0], 0x16);
    assert.equal(got[1][2000], 1999 & 0xff);
});

test('zlib: stored blocks the engine inflates, and back', async () => {
    const data = new Uint8Array(70000).map((_, i) => (i * 7) & 0xff);
    assert.deepEqual(await inflate(zlibStore(data)), data);
    assert.deepEqual(await inflate(zlibStore(new Uint8Array(0))), new Uint8Array(0));
});

test('GameMessage: the header and a body', () => {
    const raw = writeMessage({ seq: 4, type: 5, sender: 2, recipients: [0], seat: 2, turn: 3, phase: 2, body: Uint8Array.of(9, 8) });
    const m = parseMessage(raw);
    assert.deepEqual([m.seq, m.reliable, m.type, m.sender, m.recipients, m.seat, m.turn, m.phase, m.hash, [...m.body]],
        [4, 1, 5, 2, [0], 2, 3, 2, 0, [9, 8]]);
});

test('battle data: the Game\'s fields, and a fresh table\'s Game and snapshot', () => {
    const [capture] = readCaptures(madeUpCaptures(2));
    const game = parseGame(capture.game);
    assert.equal(game.version, 'Reset Generation v. 0');
    assert.equal(game.castles.length, 2);
    assert.deepEqual(game.players.map((p) => p.hero), ['NINJA', 'PLUMBER']);
    assert.deepEqual(game.heroes, ['PLUMBER', 'NINJA']);
    assert.equal(game.environment, 1);
    assert.equal(game.length, capture.game.length - 40);
    assert.equal(describeCapture(capture).seats, 2);

    const start = battleStart(capture, 12345, 4);
    const fresh = parseGame(start.game);
    assert.equal(fresh.players.length, 0);
    assert.equal(fresh.playerSlots, 3);
    assert.equal(fresh.environment, 4);
    assert.equal(new DataView(start.game.buffer).getInt32(fresh.seedAt, true), 12345);
    const rng = seedRng(12345);
    const draw = rngNext(rng);
    assert.deepEqual(fresh.rng, rngBytes(rng));
    assert.equal(start.game.length, fresh.length);
    // the snapshot's copy of the generator, and the next monster kind after it
    const snapshot = new DataView(start.snapshot.buffer);
    assert.deepEqual(start.snapshot.subarray(8 + 16, 8 + 16 + 56), rngBytes(rng));
    assert.equal(snapshot.getInt32(8 + 16 + 56 + 8 + 4 + 4 + 2 + 4, true), draw % 3);
});

test('captures.bin: records one after the other, a cut one left out', () => {
    const bytes = madeUpCaptures(2, 4);
    assert.deepEqual(readCaptures(bytes).map((c) => describeCapture(c).seats), [2, 4]);
    assert.equal(readCaptures(bytes.subarray(0, bytes.length - 3)).length, 1);
    assert.equal(readCaptures(null).length, 0);
});

// --- two made-up phones ---

class Phone {
    constructor(server, id) {
        this.server = server;
        this.id = id;
        this.deliver = server.attach(id, (bytes) => this.arrive(bytes));
        this.uid = 0;
        this.cmd = 0;
        this.txRel = 0;
        this.inbox = [];
        this.read = frameReader();
        this.mt = [];
    }

    arrive(bytes) {
        for (const m of decodeDatagram(bytes)) {
            if (m.op === OP.ACK && !(m.flags & F_REL)) continue;
            if (m.flags & F_REL) {
                this.deliver(datagram(encodeMessage({ flags: F_ACK | F_ONE, op: OP.ACK, user: this.uid, ack: m.seq })));
            }
            if (m.op === OP.PRIVATE_DATA) {
                assert.equal(be32(m.body, 0), 1);
                assert.equal(be32(m.body, 4), this.uid);
                this.mt.push(...this.read(m.body.subarray(8)));
            } else {
                this.inbox.push(m);
            }
        }
    }

    send(op, body = new Uint8Array(0), flags = F_REL | F_ONE) {
        const reliable = !!(flags & F_REL);
        this.deliver(datagram(encodeMessage({ flags, cmd: ++this.cmd & 0xff, op, user: this.uid, body, seq: reliable ? this.txRel++ : 0 })));
    }

    login() {
        this.send(OP.LOGIN, concat(field(this.id, 40), field(this.id + '@ngage-auth', 60), words(RESGEN_CLASS)), F_ONE | F_LOBBY);
        const answer = this.inbox.find((m) => m.op === OP.LOGIN_OK);
        this.uid = be32(answer.body, 8);
        this.txRel = 0;
        this.inbox = [];
    }

    // Look for a room by name in the game's lobbies (operation 73) and enter it.
    enter(name) {
        const criteria = concat(words(0), Uint8Array.of(1, 0, 0, 0), ascii('NAME'), u8(0x41), field(name, 16));
        this.send(OP.SELECT_ROOMS, criteria, F_REL | F_ONE | F_LOBBY);
        const list = this.inbox.filter((m) => m.op === OP.SELECT_ROOMS).pop();
        assert.equal(be32(list.body, 8), 1, 'room ' + name + ' found');
        const id = be32(list.body, 12 + 36);
        this.send(OP.JOIN, words(id));
        return id;
    }

    // A message of the engine's message layer to the room's server (operation 17).
    say(type, body) {
        for (const frame of frames(type, body)) this.send(OP.TO_SERVER, frame);
    }

    take(type, kind, action) {
        const at = this.mt.findIndex((m) => m[0] === type && (kind === undefined || (m[1] === kind && m[2] === action)));
        assert.ok(at >= 0, `${this.id} expected 0x${type.toString(16)} ${kind}/${action}, has ${this.mt.map((m) => [...m.subarray(0, 3)].join('.')).join(' ')}`);
        return this.mt.splice(at, 1)[0];
    }

    async battle() {
        const out = [];
        for (const m of this.mt.filter((x) => x[0] === 0x16)) out.push(parseMessage(await inflate(m.subarray(1))));
        this.mt = this.mt.filter((x) => x[0] !== 0x16);
        return out;
    }

    order(m) {
        this.say(0x16, zlibStore(writeMessage(m)));
    }
}

const settle = () => new Promise((resolve) => setTimeout(resolve, 20));

test('CasinoSystem: two phones log in, are matched, take their seats and play the first phase', async () => {
    let now = 1_000_000;
    const logs = [];
    const server = new SnapServer({ now: () => now, log: (line) => logs.push(line) });
    const service = resetGeneration({ now: () => now, random: () => 0.25, captures: async () => madeUpCaptures(2), log: (line) => logs.push(line) });
    server.addService(service);
    await service.refresh();
    const advance = (ms) => { now += ms; server.tick(now); };

    const ann = new Phone(server, 'Ann');
    const bo = new Phone(server, 'Bo');
    for (const phone of [ann, bo]) {
        phone.login();
        phone.enter('CasinoSystem');
        // the server speaks first: PING with a word, which the phone answers
        assert.deepEqual([...phone.take(0x01)], [0x01, 0x20, 0x4e, 0, 0]);
        phone.say(0x02, u8(0));
        phone.say(0x11, concat(Uint8Array.of(0, 0), le(1), str('Reset Generation v. 0')));
        const login = phone.take(0x11, 1, 0);
        assert.equal(login[3], 0); // result
        phone.say(0x01, u8(0x10));
        assert.deepEqual([...phone.take(0x02)], [0x02, 0x10]);
        phone.say(0x12, concat(Uint8Array.of(0, 8), le(1)));
        phone.take(0x12, 1, 8);
    }
    await settle();
    ann.say(0x12, concat(Uint8Array.of(0, 9), str('PLUMBER'), str('FALSE')));
    bo.say(0x12, concat(Uint8Array.of(0, 9), str('NINJA'), str('FALSE')));
    const listed = bo.take(0x12, 1, 9);
    assert.equal(listed[8], 1, 'Ann waits already');
    ann.take(0x12, 2, 9); // Bo came

    advance(16000);
    for (const phone of [ann, bo]) {
        phone.take(0x11, 0, 0x1d); // locked in the game
        const matched = phone.take(0x12, 2, 0x1f);
        assert.ok(new TextDecoder().decode(matched).includes('naf://snap.rg.arena.n-gage.com:9090/table_1'));
    }

    for (const phone of [ann, bo]) {
        phone.enter('table_1');
        phone.take(0x01);
        phone.say(0x15, concat(Uint8Array.of(0, 0x0d), le(phone.uid)));
        phone.take(0x15, 1, 0x0d);
    }
    const first = [await ann.battle(), await bo.battle()];
    for (const [m] of first) {
        assert.equal(m.type, 0);
        const game = parseGame(m.body.subarray(4));
        assert.equal(game.players.length, 0);
        assert.equal(game.castles.length, 2);
    }

    const joinInfo = (name, type) => concat(le(0), le(-1), le(0), le(-1), str(name), u8(0), hero(type));
    ann.order({ seq: 1, type: 0, sender: 0, body: concat(le(0), joinInfo('Ann', 'PLUMBER')) });
    await settle();
    bo.order({ seq: 1, type: 0, sender: 0, body: concat(le(0), joinInfo('Bo', 'NINJA')) });
    await settle();
    const annGot = await ann.battle();
    const boGot = await bo.battle();
    // steps 2 and 3, then PlayerJoined for each and BattleBegin
    assert.deepEqual(annGot.map((m) => m.type), [0, 0, 12, 12, 1]);
    assert.deepEqual(boGot.map((m) => m.type), [0, 0, 12, 1]);
    const seatOf = (got) => new DataView(got[0].body.buffer).getInt32(got[0].body.byteOffset + 4, true);
    const annSeat = seatOf(annGot);
    const boSeat = seatOf(boGot);
    assert.deepEqual([annSeat, boSeat].sort(), [1, 2]);
    // the snapshot and the (empty) history in step 3
    assert.deepEqual([...boGot[1].body.subarray(4, 8)], [0xef, 0xbe, 0xad, 0xde]);

    // Phase 2 of turn 1: a tile each; the order is acknowledged and passed on, then the phase ends.
    ann.order({ seq: 2, type: 5, sender: annSeat, turn: 1, phase: 2, body: le(3) });
    await settle();
    const afterAnn = await bo.battle();
    assert.deepEqual(afterAnn.map((m) => [m.type, m.sender]), [[5, annSeat]]);
    assert.deepEqual((await ann.battle()).map((m) => m.type), [14]);
    bo.order({ seq: 2, type: 5, sender: boSeat, turn: 1, phase: 2, body: le(4) });
    await settle();
    assert.deepEqual((await ann.battle()).map((m) => m.type), [5, 7]);
    assert.deepEqual((await bo.battle()).map((m) => [m.type, m.turn, m.phase]), [[14, 1, 2], [7, 1, 2]]);
    assert.ok(logs.some((line) => line.includes('table_1 (1, 2) ended: every player acted')));
});

test('two players and a battle start of four castles: two castles stay empty', async () => {
    let now = 1_000_000;
    const logs = [];
    const server = new SnapServer({ now: () => now });
    const service = resetGeneration({ now: () => now, random: () => 0.5, captures: async () => madeUpCaptures(4), log: (l) => logs.push(l) });
    server.addService(service);
    await service.refresh();
    const phones = [new Phone(server, 'Ann'), new Phone(server, 'Bo')];
    for (const phone of phones) {
        phone.login();
        phone.enter('CasinoSystem');
        phone.say(0x12, concat(Uint8Array.of(0, 9), str('PLUMBER'), str('FALSE')));
    }
    now += 16000;
    server.tick(now);
    assert.ok(logs.some((l) => l.includes('into table_1 (4 castles')));
    for (const phone of phones) {
        phone.enter('table_1');
        phone.say(0x15, concat(Uint8Array.of(0, 0x0d), le(phone.uid)));
        phone.order({ seq: 1, type: 0, sender: 0, body: concat(le(0), le(0), le(-1), le(0), le(-1), str(phone.id), u8(0), hero('PLUMBER')) });
        await settle();
    }
    assert.ok(logs.some((l) => l.includes('table_1 begins')));
    assert.equal(service.stats().tables[0].players.length, 2);
});

test('three players and a battle start of two castles: two play, the third waits', async () => {
    let now = 1_000_000;
    const server = new SnapServer({ now: () => now });
    const service = resetGeneration({ now: () => now, captures: async () => madeUpCaptures(2) });
    server.addService(service);
    await service.refresh();
    const phones = [new Phone(server, 'Ann'), new Phone(server, 'Bo'), new Phone(server, 'Cy')];
    for (const phone of phones) {
        phone.login();
        phone.enter('CasinoSystem');
        phone.say(0x12, concat(Uint8Array.of(0, 9), str('PLUMBER'), str('FALSE')));
    }
    now += 60000;
    server.tick(now);
    // two of the three play; the third waits for another player
    assert.equal(service.stats().queue.length, 1);
    assert.equal(service.stats().tables.length, 1);
});

test('the newest battle start for each number of castles, cut to its length', () => {
    const records = newestCaptures(madeUpCaptures(2, 4, 2));
    assert.equal(records.length, 2);
    const back = records.flatMap((r) => readCaptures(r));
    assert.deepEqual(back.map((c) => describeCapture(c).seats).sort(), [2, 4]);
    // the Game without the rest of the engine's buffer
    assert.equal(back[0].game.length, parseGame(back[0].game).length);
});

test('battle starts from another page of the room, asked for at each log in', async () => {
    let now = 1_000_000;
    let asked = 0;
    const server = new SnapServer({ now: () => now });
    const service = resetGeneration({ now: () => now, captures: async () => null, askOthers: () => { asked++; } });
    server.addService(service);
    const phones = [new Phone(server, 'Ann'), new Phone(server, 'Bo')];
    for (const phone of phones) {
        phone.login();
        phone.enter('CasinoSystem');
        phone.say(0x11, concat(Uint8Array.of(0, 0), le(1), str('Reset Generation v. 0')));
    }
    await settle();
    assert.equal(asked, 2);
    for (const record of newestCaptures(madeUpCaptures(2))) service.addCaptures(record);
    for (const phone of phones) phone.say(0x12, concat(Uint8Array.of(0, 9), str('PLUMBER'), str('FALSE')));
    now += 16000;
    server.tick(now);
    for (const phone of phones) phone.take(0x12, 2, 0x1f);
});

test('nobody in the room has a battle start: the game\'s own "matchmaking failed"', async () => {
    let now = 1_000_000;
    const server = new SnapServer({ now: () => now });
    const service = resetGeneration({ now: () => now, captures: async () => null });
    server.addService(service);
    const phones = [new Phone(server, 'Ann'), new Phone(server, 'Bo')];
    for (const phone of phones) {
        phone.login();
        phone.enter('CasinoSystem');
        phone.say(0x12, concat(Uint8Array.of(0, 9), str('PLUMBER'), str('FALSE')));
    }
    now += 31000;
    server.tick(now);
    for (const phone of phones) {
        phone.take(0x11, 0, 0x1d);
        phone.take(0x11, 0, 0x1e);
    }
    assert.equal(service.stats().queue.length, 0);
});

// Two pages of one room: the room's first asks, the other answers.
function roomOf(id, peers, wire) {
    const session = {
        state: 'open', id, peers,
        sendArena: (dst, bytes) => { wire.push({ from: id, dst, bytes }); return true; },
    };
    const hub = { register() {}, registerSuffix() {} };
    return { session, arena: installRoomArena(hub, session) };
}

test('game data between the pages of a room: a question and its answers', async () => {
    const wire = [];
    const peers = new Map([[1, 'Ann'], [2, 'Bo']]);
    const first = roomOf(1, peers, wire);
    const second = roomOf(2, peers, wire);
    const got = [];
    first.arena.receive(DATA_CAPTURES, (bytes, from) => got.push([from, bytes.length]));
    second.arena.answer(DATA_CAPTURES, async () => [Uint8Array.of(1, 2, 3), Uint8Array.of(4)]);
    assert.equal(second.arena.ask(DATA_CAPTURES), false); // only the room's first asks
    assert.equal(first.arena.ask(DATA_CAPTURES), true);
    const deliver = async () => {
        while (wire.length) {
            const { from, dst, bytes } = wire.shift();
            (dst === 1 ? first : second).session.onArena(from, bytes);
            await settle();
        }
    };
    await deliver();
    assert.deepEqual(got, [[2, 3], [2, 1]]);
    first.arena.stop();
    second.arena.stop();
});
