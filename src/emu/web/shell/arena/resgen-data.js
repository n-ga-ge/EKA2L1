// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reset Generation's battle data, as its engine writes it: what an online
// battle starts from (resgen.js). The layouts are restart-generation's
// (docs/protocol.md and docs/re/re_match.md there, which name the engine's
// functions); this file is written from those descriptions.
//
//   readCaptures(bytes)      the records of C:\private\2000AFC4\online\captures.bin
//                            (the emulator's web/src/resgen.cpp): [{ game, snapshot }]
//   newestCaptures(bytes)    the newest usable one for each number of castles, each
//                            as a record of its own with the Game cut to its length
//                            (what a page sends the room's first)
//   parseGame(bytes)         the offsets an online table changes, the castles,
//                            and the Game's length (bytes may run on past it)
//   battleStart(capture, seed, environment)
//                            the Game and snapshot of a fresh online table:
//                            no players in the Game (they arrive through the
//                            join handshake), the seed's random generator in
//                            the Game and in the snapshot's copy of it
//
// All numbers are little-endian. A string (mt::String) is u32 flags (bits
// 28..30 its encoding, 2 for UTF-16), u32 length, u32 count, then the bytes.

const MAGIC = 0x50544752; // "RGTP"

class Reader {
    constructor(bytes, at = 0) {
        this.bytes = bytes;
        this.view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
        this.at = at;
    }

    need(n) {
        if (this.at + n > this.bytes.length) {
            throw new RangeError('Reset Generation data ends early');
        }
    }

    i32() { this.need(4); const v = this.view.getInt32(this.at, true); this.at += 4; return v; }
    u32() { this.need(4); const v = this.view.getUint32(this.at, true); this.at += 4; return v; }
    u8() { this.need(1); return this.bytes[this.at++]; }
    skip(n) { this.need(n); this.at += n; }

    count(limit = 100000) {
        const n = this.i32();
        if (n < 0 || n > limit) {
            throw new RangeError('Reset Generation data: a count of ' + n);
        }
        return n;
    }

    string() {
        const flags = this.u32();
        this.u32();
        const n = this.count(1 << 16);
        const wide = ((flags >>> 28) & 7) === 2;
        const raw = this.bytes.subarray(this.at, this.at + n * (wide ? 2 : 1));
        this.skip(n * (wide ? 2 : 1));
        return wide ? String.fromCharCode(...new Uint16Array(raw.slice().buffer)) : String.fromCharCode(...raw);
    }

    ints(n = this.count()) { this.skip(4 * n); }

    grid() { const w = this.count(256); const h = this.count(256); this.skip(8); this.ints(w * h); }
    tile() { this.count(16); this.count(16); const n = this.count(256); this.skip(8 * n); }

    hero() {
        const type = this.string();
        this.string();
        this.skip(24);
        this.ints();
        this.skip(9);
        return type;
    }

    joinInfo() {
        const info = { type: this.i32(), slot: this.i32(), aiType: this.i32(), color: this.i32(), name: this.string(), random: this.u8() };
        info.hero = this.hero();
        return info;
    }
}

export function readCaptures(bytes) {
    const data = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes || []);
    const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
    const out = [];
    let at = 0;
    while (at + 12 <= data.length && view.getUint32(at, true) === MAGIC) {
        const gameLength = view.getUint32(at + 4, true);
        const snapAt = at + 8 + gameLength;
        if (snapAt + 4 > data.length) break;
        const snapLength = view.getUint32(snapAt, true);
        if (snapAt + 4 + snapLength > data.length) break;
        out.push({ game: data.slice(at + 8, snapAt), snapshot: data.slice(snapAt + 4, snapAt + 4 + snapLength) });
        at = snapAt + 4 + snapLength;
    }
    return out;
}

export function newestCaptures(bytes) {
    const newest = new Map();
    for (const capture of readCaptures(bytes)) {
        try {
            const { game, sections, seats } = describeCapture(capture);
            newest.set(seats, { game: capture.game.slice(0, game.length), snapshot: capture.snapshot.slice(0, sections.length) });
        } catch {
            // not one this page can use
        }
    }
    return [...newest.values()].map(({ game, snapshot }) => concat(word(MAGIC), word(game.length), game, word(snapshot.length), snapshot));
}

// The Game (Game::write): where the fields an online table changes are, and its castles.
export function parseGame(bytes) {
    const r = new Reader(bytes);
    const game = { version: r.string() };
    game.seedAt = r.at;
    r.i32();
    game.mapWidth = r.count(256);
    game.mapHeight = r.count(256);
    const sizes = [r.u32(), r.u32(), r.u32(), r.u32(), r.u32()];
    if (sizes.some((n) => n > 10000)) throw new RangeError('Reset Generation data: settings');
    const settings = new Map();
    for (let i = 0; i < sizes[0]; i++) { const key = r.i32(); settings.set(key, r.i32()); }
    for (let i = 0; i < sizes[1]; i++) { const key = r.i32(); settings.set(key, r.u8()); }
    for (let i = 0; i < sizes[2]; i++) { r.i32(); r.grid(); }
    for (let i = 0; i < sizes[3]; i++) { r.i32(); r.tile(); }
    for (let i = 0; i < sizes[4]; i++) { r.i32(); r.string(); }
    game.settings = settings;
    game.castles = [];
    const castles = r.count(16);
    for (let i = 0; i < castles; i++) {
        game.castles.push({ owner: r.i32(), x: r.i32(), y: r.i32(), width: r.i32(), height: r.i32(), cannons: r.i32(), princess: r.u8() });
    }
    r.grid();
    r.grid();
    const objects = r.u32();
    if (objects > 10000) throw new RangeError('Reset Generation data: objects');
    r.skip(24 * objects);
    game.playersAt = r.at;
    game.playerSlots = r.count(16);
    game.players = [];
    const players = r.count(16);
    for (let i = 0; i < players; i++) game.players.push(r.joinInfo());
    game.heroSlotsAt = r.at;
    game.heroSlots = r.count(256);
    const slotHeroes = r.count(256);
    for (let i = 0; i < slotHeroes; i++) { r.i32(); r.hero(); }
    game.afterSlotHeroes = r.at;
    r.ints(6);
    game.timeLimitAt = r.at;
    game.timeLimit = [];
    for (let i = 0, n = r.count(16); i < n; i++) game.timeLimit.push(r.i32());
    game.heroes = [];
    const heroes = r.u32();
    if (heroes > 256) throw new RangeError('Reset Generation data: heroes');
    for (let i = 0; i < heroes; i++) game.heroes.push(r.hero());
    for (let i = 0, n = r.count(64); i < n; i++) r.hero();
    r.hero();
    for (let i = 0; i < 4; i++) r.ints();
    game.environmentAt = r.at;
    game.environment = r.i32();
    for (let i = 0; i < 4; i++) r.ints(i % 2 ? game.mapHeight : game.mapWidth);
    const triggers = r.u32();
    if (triggers > 100000) throw new RangeError('Reset Generation data: triggers');
    r.skip(triggers);
    game.rngAt = r.at;
    r.skip(8);
    if (r.i32() !== 11) throw new RangeError('Reset Generation data: the random generator');
    r.skip(44);
    game.length = r.at;
    game.rng = bytes.slice(game.rngAt, game.length);
    return game;
}

// The engine's random generator (restart-generation's gameblob.js):
// i, j and eleven words of lagged-Fibonacci state.
export function seedRng(seed) {
    let x = seed >>> 0 || 0xffffffff;
    const rng = { i: 0, j: 7, state: [] };
    for (let k = 0; k < 11; k++) {
        x = (x ^ (x << 13)) >>> 0;
        x = (x ^ (x >>> 17)) >>> 0;
        x = (x ^ (x << 5)) >>> 0;
        rng.state.push(x);
    }
    for (let k = 0; k < 9; k++) rngNext(rng);
    return rng;
}

export function rngNext(rng) {
    const v = (rng.state[rng.i] + rng.state[rng.j]) >>> 0;
    rng.state[rng.i] = ((v << 13) | (v >>> 19)) >>> 0;
    const out = rng.state[rng.i];
    rng.i = (rng.i + 10) % 11;
    rng.j = (rng.j + 10) % 11;
    return out;
}

export function rngBytes(rng) {
    const out = new Uint8Array(56);
    const view = new DataView(out.buffer);
    view.setInt32(0, rng.i, true);
    view.setInt32(4, rng.j, true);
    view.setInt32(8, 11, true);
    rng.state.forEach((word, k) => view.setUint32(12 + 4 * k, word, true));
    return out;
}

function indexOf(haystack, needle, from = 0) {
    outer: for (let i = from; i + needle.length <= haystack.length; i++) {
        for (let j = 0; j < needle.length; j++) {
            if (haystack[i + j] !== needle[j]) continue outer;
        }
        return i;
    }
    return -1;
}

const word = (n) => { const b = new Uint8Array(4); new DataView(b.buffer).setInt32(0, n, true); return b; };

function concat(...parts) {
    const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
    let at = 0;
    for (const p of parts) { out.set(p, at); at += p.length; }
    return out;
}

// The snapshot: 0xDEADBEEF, the battlefield, the players and the units,
// each after its size, then two bytes and a word.
export function snapshotSections(bytes) {
    const r = new Reader(bytes);
    if (r.u32() !== 0xdeadbeef) throw new RangeError('Reset Generation data: not a snapshot');
    const out = {};
    for (const name of ['battlefield', 'players', 'units']) {
        const n = r.count(1 << 20);
        out[name] = { at: r.at, length: n };
        r.skip(n);
    }
    r.skip(6);
    out.length = r.at;
    return out;
}

// What a capture is good for: its castles (one a seat), and where the
// snapshot keeps its copy of the random generator (once, or it is not used).
export function describeCapture(capture) {
    const game = parseGame(capture.game);
    const sections = snapshotSections(capture.snapshot);
    const field = capture.snapshot.subarray(sections.battlefield.at, sections.battlefield.at + sections.battlefield.length);
    const at = indexOf(field, game.rng);
    if (at < 0 || indexOf(field, game.rng, at + 1) >= 0) {
        throw new RangeError('Reset Generation data: the snapshot does not hold the Game\'s random generator once');
    }
    return { game, sections, rngInSnapshot: sections.battlefield.at + at, seats: game.castles.length };
}

// The Game and snapshot of a fresh online table (restart-generation's
// battle.js tableState): the seed in the Game, its generator after one draw
// in both copies, the snapshot's next monster kind from that draw, the
// environment (0 space, 1 clouds and grass, 2 speedball, 3 soccer, 4 race
// track), as many player slots as seats and one more, and no players.
export function battleStart(capture, seed, environment) {
    const { game, sections, rngInSnapshot } = describeCapture(capture);
    const rng = seedRng(seed);
    const firstDraw = rngNext(rng);
    const fresh = rngBytes(rng);
    const g = capture.game;
    const out = concat(
        g.subarray(0, game.seedAt), word(seed),
        g.subarray(game.seedAt + 4, game.playersAt), word(game.castles.length + 1), word(0),
        word(game.heroSlots), word(0),
        g.subarray(game.afterSlotHeroes, game.environmentAt), word(environment),
        g.subarray(game.environmentAt + 4, game.rngAt), fresh);

    const snapshot = capture.snapshot.slice(0, sections.length);
    snapshot.set(fresh, rngInSnapshot);
    // The battlefield's next monster kind, after the generator: two words, a
    // counted list of words, a counted list of 8-byte pairs, two bytes, a word.
    const view = new DataView(snapshot.buffer);
    let at = rngInSnapshot + 56 + 8;
    at += 4 + 4 * view.getInt32(at, true);
    at += 4 + 8 * view.getUint32(at, true);
    at += 6;
    if (at + 4 <= sections.battlefield.at + sections.battlefield.length) {
        view.setInt32(at, firstDraw % 3, true);
    }
    return { game: out, snapshot, seats: game.castles.length };
}
