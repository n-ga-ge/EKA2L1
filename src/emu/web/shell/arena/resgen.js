// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reset Generation's own game server, answered by the page of the room's
// first member: RedLynx's CasinoSystem (log in, statistics, Quick Match) and
// the battles it hosted. Written from restart-generation's description of the
// protocol for the PC game (its docs/protocol.md and docs/re/), which the
// phone's game speaks too.
//
//   const service = resetGeneration({ log, captures, random, now });
//   snapServer.addService(service);
//
// The game looks for the room CasinoSystem in its lobby "resgen" (its
// game.rsc); that room is the service's, and each member's line to it is its
// own. Inside a room the game speaks the engine's message layer (MT): a byte
// stream of frames {u16 index << 10 | length, bytes}, a message being one
// frame of index 0 or frames 1, 2, ... with the last renumbered 0; a message
// is a type byte and its body. The server speaks first in every room (a
// PING), or the game drops what it sends and gives up after 80 s.
//
// CasinoSystem messages (types 0x11 the system, 0x12 the ranked casino, 0x15
// a table) are {u8 kind (0 request, 1 response, 2 event), u8 action, ...}; a
// response continues with u8 result and a u32, an event with the subject's
// user id as a string. Matched players get a table, a room of its own
// (table_N), and in it the battle (type 0x16, one zlib stream holding one
// GameMessage each): the server stands in for the engine's ServerBattleLogic,
// which ran on RedLynx's server as player 0. It hands out the Game and the
// snapshot, acknowledges and passes on the players' orders, and ends the
// phases the way the engine did. The Game and the snapshot are the engine's
// own: the emulator keeps the start of every battle the game plays, and
// makes some (for 2, 3 and 4 players, from random maps) the first time the
// game's main menu runs without any (web/src/resgen.cpp; data layouts in
// resgen-data.js). Those of every page of the room are used; a table needs
// one with at least as many castles as it has players.

import { battleStart, describeCapture, readCaptures } from './resgen-data.js';

export const RESGEN_CLASS = 42713;
export const RESGEN_LOBBY = 'resgen';
export const CAPTURES_PATH = 'C:/private/2000AFC4/online/captures.bin';

const T = { PING: 1, PONG: 2, HELLO: 3, PING_CONFIG: 0x0c, CASINO: 0x11, RANKED: 0x12, FRIENDLY: 0x13, TABLE: 0x15, GAME: 0x16 };
const A = {
    LOGIN: 0, LOGOUT: 1, F_CASINO: 3, RANKINGS: 4, STATISTICS: 5, ACHIEVEMENTS: 6, FRIENDLY_LIST: 7,
    ENTER: 8, MATCHMAKING: 9, CANCEL_MATCHMAKING: 0x0a, EXIT: 0x0b, SEAT_RESERVE: 0x0c, SEAT_TAKE: 0x0d,
    SEAT_LEAVE: 0x0e, LOCK_PLAYER: 0x1d, UNLOCK_PLAYER: 0x1e, MATCHED_UP: 0x1f, CREATE: 0x14,
    FRIENDLY_UPDATE: 0x19, FRIENDLY_START: 0x1c, REGISTER_FRIENDS: 0x21, FRIEND_REMOVE: 0x23, FRIEND_ADD: 0x24,
    CASINO_NOT_FOUND: 0x25,
};
const REQUEST = 0;
const RESPONSE = 1;
const EVENT = 2;

const GM = {
    INIT: 0, BATTLE_BEGIN: 1, MOVE_UNIT: 3, FIRE_CANNON: 4, PLACE_TILE: 5, ATTACK: 6, END_TURN: 7, POINT: 8,
    END_TURN_REQUEST: 9, END_GAME: 10, PLAYER_JOINED: 12, IGNORED_ORDER: 13, ACCEPTED: 14, CHAT: 15, SPECIAL_SKILL: 16,
};
const ORDERS = new Set([GM.MOVE_UNIT, GM.FIRE_CANNON, GM.PLACE_TILE, GM.ATTACK, GM.POINT, GM.SPECIAL_SKILL]);
const PHASE = { TILES: 2, TURNS: 4, CANNONS: 5 };

// The heroes in the engine's order, which is each one's id (restart-generation's shared/heroes.js).
export const HERO_TYPES = ['HEDGEHOG', 'PLUMBER', 'CYBORG', 'LEVEL_50_ELF', 'BABE_GUNNER', 'MONSTER_TRAINER',
    'SCIFI_KNIGHT', 'NINJA', 'DR_LOVEBOMBER', 'AGGRESSOR'];

const MAX_SEATS = 4;
const GATHER_MS = 15000;        // a smaller table waits this long for more players
const NO_START_MS = 30000;      // players are told no match can start after this
const START_DEADLINE_MS = 40000; // the battle begins without the missing players after this
const OVERTIME_MS = 30000;      // a phase is ended this long after its time limit
const SILENT_TURN = 10;         // a player silent for a whole turn is not waited for
// What one SNAP message can carry for a member: its datagram holds at most
// 896 bytes, of which the header, the trailer and the list of receivers take 28.
const CHUNK = 860;
const MAX_FRAME = CHUNK - 2;

// --- bytes ---------------------------------------------------------------------------

function concat(...parts) {
    const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
    let at = 0;
    for (const p of parts) { out.set(p, at); at += p.length; }
    return out;
}
const u8 = (v) => Uint8Array.of(v & 0xff);
const u32 = (v) => { const b = new Uint8Array(4); new DataView(b.buffer).setUint32(0, v >>> 0, true); return b; };
const i32 = (v) => { const b = new Uint8Array(4); new DataView(b.buffer).setInt32(0, v | 0, true); return b; };
const latin1 = (text) => Uint8Array.from(String(text), (c) => c.charCodeAt(0) & 0xff);
// mt::String: flags, length, count, bytes (8-bit)
const str = (text) => { const b = latin1(text); return concat(u32(0), u32(b.length), u32(b.length), b); };

function readStr(bytes, at) {
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    const wide = ((view.getUint32(at, true) >>> 28) & 7) === 2;
    const n = view.getUint32(at + 8, true) * (wide ? 2 : 1);
    const raw = bytes.subarray(at + 12, at + 12 + n);
    let text = '';
    if (wide) {
        for (let i = 0; i + 1 < raw.length; i += 2) text += String.fromCharCode(raw[i] | (raw[i + 1] << 8));
    } else {
        text = String.fromCharCode(...raw);
    }
    return [text, at + 12 + n];
}

// --- the message layer -------------------------------------------------------------

// Frames of one message (type + body).
export function frames(type, body = new Uint8Array(0)) {
    const message = concat(u8(type), body);
    const out = [];
    for (let at = 0, index = 1; at < message.length; at += MAX_FRAME, index++) {
        const part = message.subarray(at, at + MAX_FRAME);
        const last = at + MAX_FRAME >= message.length;
        const head = ((last ? 0 : index) << 10) | part.length;
        out.push(concat(Uint8Array.of(head & 0xff, head >> 8), part));
    }
    return out;
}

// Feeds a connection's bytes; returns its complete messages.
export function frameReader() {
    let buffer = new Uint8Array(0);
    let parts = [];
    return (chunk) => {
        buffer = concat(buffer, chunk);
        const out = [];
        while (buffer.length >= 2) {
            const head = buffer[0] | (buffer[1] << 8);
            const length = head & 0x3ff;
            if (buffer.length < 2 + length) break;
            parts.push(buffer.slice(2, 2 + length));
            buffer = buffer.slice(2 + length);
            if (head >> 10 === 0) {
                out.push(concat(...parts));
                parts = [];
            }
        }
        return out;
    };
}

// --- zlib -----------------------------------------------------------------------------

function adler32(bytes) {
    let a = 1;
    let b = 0;
    for (let i = 0; i < bytes.length; i++) {
        a = (a + bytes[i]) % 65521;
        b = (b + a) % 65521;
    }
    return ((b << 16) | a) >>> 0;
}

// A zlib stream of stored blocks: the engine inflates any level.
export function zlibStore(bytes) {
    const blocks = [Uint8Array.of(0x78, 0x01)];
    for (let at = 0; at < bytes.length || at === 0; at += 0xffff) {
        const part = bytes.subarray(at, at + 0xffff);
        const last = at + 0xffff >= bytes.length;
        blocks.push(Uint8Array.of(last ? 1 : 0, part.length & 0xff, part.length >> 8, ~part.length & 0xff, (~part.length >> 8) & 0xff), part);
        if (!bytes.length) break;
    }
    const sum = adler32(bytes);
    blocks.push(Uint8Array.of(sum >>> 24, (sum >>> 16) & 0xff, (sum >>> 8) & 0xff, sum & 0xff));
    return concat(...blocks);
}

export async function inflate(bytes) {
    const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream('deflate'));
    return new Uint8Array(await new Response(stream).arrayBuffer());
}

// --- GameMessage ------------------------------------------------------------------------

// Header: seq, reliable, type, sender, recipients (counted), seat, turn,
// phase, state hash, a word; then the type's body. All little-endian.
export function parseMessage(bytes) {
    const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    let at = 0;
    const next = () => { const v = view.getInt32(at, true); at += 4; return v; };
    const m = { seq: next(), reliable: next(), type: next(), sender: next() };
    const n = Math.max(0, Math.min(next(), 64));
    m.recipients = Array.from({ length: n }, next);
    m.seat = next();
    m.turn = next();
    m.phase = next();
    m.hash = view.getUint32(at, true);
    at += 4;
    m.word = next();
    m.body = bytes.slice(at);
    return m;
}

export function writeMessage(m) {
    const recipients = m.recipients ?? [0];
    const head = [m.seq, m.reliable ?? 1, m.type, m.sender ?? 0, recipients.length, ...recipients, m.seat ?? -1, m.turn ?? 0, m.phase ?? 0];
    return concat(...head.map(i32), u32(m.hash ?? 0), i32(m.word ?? 0), m.body ?? new Uint8Array(0));
}

// JoinInfo: type, slot, two words, name, u8 random, hero (whose first
// string is its type).
function parseJoinInfo(body) {
    let at = 16;
    const [name, afterName] = readStr(body, at);
    at = afterName;
    const random = body[at];
    const heroAt = at + 1;
    const [type] = readStr(body, heroAt);
    return { name, random, heroType: type, hero: body.slice(heroAt) };
}

// --- the service ------------------------------------------------------------------------

// `captures` reads this page's kept battle starts; `askOthers` asks the other
// pages of the room for theirs, which arrive through addCaptures(bytes).
export function resetGeneration({ log = () => {}, captures = async () => null, askOthers = () => {}, random = Math.random,
    now = () => Date.now() } = {}) {
    let api = null;
    let own = [];            // usable captures of this page: { seats, capture, key }
    let others = [];         // and of the other pages
    let known = [];          // both
    let nextTable = 1;
    const lines = new Map(); // `${room.id}:${uid}` -> { room, uid, read, chain }
    const players = new Map(); // uid -> { uid, match, achievements, queuedAt, table }
    const queue = [];        // uids waiting for a ranked match
    const tables = new Map(); // room id -> table

    const randomInt = (n) => Math.floor(random() * n);
    const say = (text) => log('resgen: ' + text);

    function usable(bytes) {
        const list = [];
        for (const capture of readCaptures(bytes)) {
            try {
                const key = capture.snapshot.length + ':' + Array.from(capture.snapshot.subarray(0, 96)).join(',');
                list.push({ seats: describeCapture(capture).seats, capture, key });
            } catch (error) {
                say('a kept battle start not used: ' + error.message);
            }
        }
        return list;
    }

    function merge() {
        const seen = new Set();
        known = [...own, ...others].filter((c) => !seen.has(c.key) && seen.add(c.key));
    }

    async function refresh() {
        askOthers();
        try {
            own = usable(await captures());
            merge();
            const counts = [...new Set(known.map((c) => c.seats))].sort();
            say(counts.length ? 'battle starts kept for ' + counts.join(', ') + ' castles' : 'no battle start kept yet');
        } catch (error) {
            say('no battle starts read: ' + error.message);
        }
    }

    // A record from another page of the room.
    function addCaptures(bytes) {
        const list = usable(bytes);
        if (!list.length) return;
        others = [...others, ...list].slice(-12);
        merge();
        say('battle starts from another page: ' + list.map((c) => c.seats + ' castles').join(', '));
    }

    function player(uid) {
        let p = players.get(uid);
        if (!p) {
            p = { uid, match: null, achievements: new Uint8Array(200), queuedAt: 0 };
            players.set(uid, p);
        }
        return p;
    }

    function line(room, uid) {
        const key = room.id + ':' + uid;
        let l = lines.get(key);
        if (!l) {
            l = { room, uid, read: frameReader(), chain: Promise.resolve() };
            lines.set(key, l);
        }
        return l;
    }

    function send(uid, type, body) {
        for (const frame of frames(type, body)) {
            api.send(uid, frame);
        }
    }

    // --- CasinoSystem ---

    const header = (kind, action) => Uint8Array.of(kind, action);
    const response = (action, ...parts) => concat(header(RESPONSE, action), u8(0), u32(0), ...parts);
    const event = (action, subject, ...parts) => concat(header(EVENT, action), str(subject), ...parts);
    const list = (items, encode) => concat(u32(items.length), ...items.map(encode));
    const profile = (o) => list(Object.entries(o), ([k, v]) => concat(str(k), str(v)));
    const casinoInfo = (c) => concat(u8(c.type), u32(c.id), u32(c.inLobby), u32(c.waiting), u32(c.playing), str(c.name));
    const rankedInfo = () => ({ type: 1, id: 1, name: 'Global', inLobby: players.size, waiting: queue.length, playing: tables.size });
    const nameOf = (uid) => api.nameOf(uid) || ('player' + uid);
    // A listed profile must have fameLevel, heroType and random, or the matchmaking screen crashes.
    const profileOf = (uid) => ({ id: String(uid), name: nameOf(uid), fame: '0', fameLevel: '1', ...(player(uid).match || {}) });
    const statsRecord = (uid) => concat(str(nameOf(uid)), i32(1), i32(0), i32(0), i32(1), i32(0), i32(0), i32(0), i32(-1), i32(0),
        u32(0), u32(0));
    // The table's address is a SNAP room: naf://<host>:<port>/<room>; the game joins the room named by the path.
    const tableDescriptor = (t) => concat(str(String(t.id)), str(t.name), u8(0), u8(t.seats), i32(0),
        u8(0), u8(1), str('naf://snap.rg.arena.n-gage.com:9090/' + t.name), u8(1));

    function onCasino(room, uid, type, body) {
        const kind = body[0];
        const action = body[1];
        const rest = body.subarray(2);
        if (kind !== REQUEST) {
            return; // the game's answer to LOCK_PLAYER_IN_GAME
        }
        const reply = (...parts) => send(uid, type, response(action, ...parts));
        const p = player(uid);
        switch (action) {
            case A.LOGIN:
                say(nameOf(uid) + ' logs in to CasinoSystem');
                refresh();
                return reply(profile(profileOf(uid)), u8(1), casinoInfo(rankedInfo()));
            case A.LOGOUT:
            case A.EXIT:
                unqueue(uid);
                return reply();
            case A.STATISTICS:
                return reply(statsRecord(uid));
            case A.RANKINGS:
                return reply(list([uid], statsRecord), list([uid], statsRecord), list([uid], statsRecord));
            case A.ACHIEVEMENTS:
                p.achievements.set(rest.subarray(0, 48));
                return reply(p.achievements);
            case A.FRIENDLY_LIST:
                return send(uid, type, response(A.F_CASINO, u8(0)));
            case A.REGISTER_FRIENDS:
            case A.FRIEND_ADD:
            case A.FRIEND_REMOVE:
                return undefined;
            case A.CREATE:
            case A.FRIENDLY_START:
                // friendly rooms need friends, which this service does not keep
                return send(uid, type, concat(header(RESPONSE, action), u8(1), u32(0)));
            case A.FRIENDLY_UPDATE:
                return send(uid, type, concat(header(RESPONSE, A.CASINO_NOT_FOUND), u8(0), rest.subarray(0, 4)));
            case A.ENTER:
                return reply(profile(profileOf(uid)), casinoInfo(rankedInfo()));
            case A.MATCHMAKING: {
                const [heroType, next] = readStr(rest, 0);
                const [random] = readStr(rest, next);
                p.match = { heroType, random };
                const others = queue.filter((q) => q !== uid);
                reply(u8(others.length), ...others.map((o) => profile(profileOf(o))));
                for (const o of others) {
                    send(o, T.RANKED, event(A.MATCHMAKING, String(uid), profile(profileOf(uid))));
                }
                if (!queue.includes(uid)) {
                    p.queuedAt = now();
                    queue.push(uid);
                }
                say(nameOf(uid) + ' looks for a match (' + heroType + '), ' + queue.length + ' waiting');
                return matchmake();
            }
            case A.CANCEL_MATCHMAKING:
                unqueue(uid);
                return reply();
            case A.SEAT_RESERVE:
                return reply();
            case A.SEAT_TAKE: {
                reply();
                const table = tables.get(room.id);
                for (const m of room.members) {
                    if (m !== uid) send(m, type, event(action, String(uid)));
                }
                return table ? seat(table, uid) : undefined;
            }
            case A.SEAT_LEAVE: {
                reply();
                const table = tables.get(room.id);
                if (table) leaveTable(table, uid, 0);
                return undefined;
            }
            default:
                say('casino action ' + action + ' on 0x' + type.toString(16) + ' not answered');
                return undefined;
        }
    }

    function unqueue(uid) {
        const at = queue.indexOf(uid);
        if (at >= 0) {
            queue.splice(at, 1);
            for (const o of queue) {
                send(o, T.RANKED, event(A.CANCEL_MATCHMAKING, String(uid)));
            }
        }
    }

    // A table of n players needs a battle start with at least n castles: one
    // with as many is taken first; in a bigger one the castles left over stay
    // empty.
    const fitting = (n) => {
        const exact = known.filter((c) => c.seats === n);
        if (exact.length) return exact;
        const bigger = known.filter((c) => c.seats > n);
        const least = Math.min(...bigger.map((c) => c.seats));
        return bigger.filter((c) => c.seats === least);
    };

    function tableSize() {
        const most = Math.max(0, ...known.map((c) => c.seats));
        const sizes = [];
        for (let n = 2; n <= Math.min(MAX_SEATS, queue.length, most); n++) sizes.push(n);
        if (!sizes.length) return 0;
        const best = Math.max(...sizes);
        // A full table starts at once; a smaller one once the first in the queue has waited GATHER_MS for more.
        return best === MAX_SEATS || now() - player(queue[0]).queuedAt >= GATHER_MS ? best : 0;
    }

    function matchmake() {
        for (let size; (size = tableSize());) {
            startTable(queue.splice(0, size));
        }
        // Nobody in the room has played a battle alone yet: no table can
        // start. The players get the game's own "matchmaking failed" (the
        // lock and its release) instead of waiting for ever.
        if (queue.length >= 2 && !known.some((c) => c.seats >= 2) && now() - player(queue[0]).queuedAt >= NO_START_MS) {
            say('no battle start kept in this room: ' + queue.map(nameOf).join(', ') + ' cannot be matched');
            for (const uid of queue.splice(0)) {
                send(uid, T.CASINO, concat(header(REQUEST, A.LOCK_PLAYER), u32(0)));
                send(uid, T.CASINO, concat(header(REQUEST, A.UNLOCK_PLAYER), u32(0)));
            }
        }
    }

    function startTable(uids) {
        const fit = fitting(uids.length);
        const chosen = fit[randomInt(fit.length)];
        const seats = chosen.seats;
        const seed = (randomInt(0x100000000) | 0) || 1;
        const start = battleStart(chosen.capture, seed, randomInt(5));
        const id = nextTable++;
        const name = 'table_' + id;
        const room = api.openRoom(name, RESGEN_LOBBY, uids.length);
        const describe = describeCapture({ game: start.game, snapshot: start.snapshot }).game;
        const limits = describe.timeLimit;
        const settings = describe.settings;
        const table = {
            id, name, room, seats, expected: uids.length, game: start.game, snapshot: start.snapshot, seed,
            freeSeats: shuffled(seats), players: [], history: [], seq: 3, started: false,
            deadline: now() + START_DEADLINE_MS, turn: 0, phase: 0, phaseStart: 0, part: 0,
            done: new Set(), ended4: new Set(), fired: new Map(), losers: [], limits, finished: false,
            cannons: settings.get(djb2('IsNumCannonsEqualToNumPrincesses')) ? -1 : (settings.get(djb2('NumberOfCannonsInCastle')) ?? -1),
        };
        tables.set(room.id, table);
        say('matched ' + uids.map(nameOf).join(', ') + ' into ' + name + ' (' + seats + ' castles, seed ' + seed + ')');
        for (const uid of uids) {
            player(uid).table = table;
            // LOCK_PLAYER_IN_GAME first, while the player is still in CasinoSystem
            send(uid, T.CASINO, concat(header(REQUEST, A.LOCK_PLAYER), u32(0)));
            send(uid, T.RANKED, event(A.MATCHED_UP, String(uid), tableDescriptor({ id, name, seats: uids.length })));
        }
    }

    function shuffled(n) {
        const seats = Array.from({ length: n }, (_, i) => i + 1);
        for (let i = n - 1; i > 0; i--) {
            const j = randomInt(i + 1);
            [seats[i], seats[j]] = [seats[j], seats[i]];
        }
        return seats;
    }

    // --- the battle (ServerBattleLogic's part) ---

    function sendMessage(uid, m) {
        send(uid, T.GAME, zlibStore(m instanceof Uint8Array ? m : writeMessage(m)));
    }

    const listens = (p) => p.state === 'playing';
    const alive = (table) => table.players.filter((p) => p.state === 'playing' && !table.losers.includes(p));
    const serverMessage = (table, type, body) => ({ seq: ++table.seq, type, sender: 0, recipients: [0], turn: table.turn, phase: table.phase, body });
    const initBody = (payload) => concat(u32(payload.length), payload);

    function broadcast(table, m, except) {
        const raw = writeMessage(m);
        if (m.reliable !== 0) table.history.push(raw);
        for (const p of table.players) {
            if (p !== except && listens(p)) sendMessage(p.uid, raw);
        }
    }

    // Join, step 1: the Game and a connection id.
    function seat(table, uid) {
        if (table.players.some((p) => p.uid === uid) || table.players.length >= table.expected) return;
        const p = { uid, state: 'joining', index: 0, team: 0, lastSeq: 0, seen: step(1, PHASE.TILES) };
        table.players.push(p);
        sendMessage(uid, { seq: 1, type: GM.INIT, body: initBody(concat(table.game, i32(1))) });
    }

    // Steps 3 to 5, after the player's JoinInfo: its index and seat, the
    // snapshot and every reliable message so far, then PlayerJoined to all.
    function onJoinInfo(table, p, body) {
        const info = parseJoinInfo(body.subarray(4));
        p.index = p.team = table.freeSeats.shift();
        sendMessage(p.uid, { seq: 2, type: GM.INIT, body: initBody(concat(i32(p.index), i32(p.team))) });
        sendMessage(p.uid, { seq: 3, type: GM.INIT, body: initBody(concat(table.snapshot, i32(table.history.length), ...table.history)) });
        p.state = 'playing';
        say(nameOf(p.uid) + ' joined ' + table.name + ' as player ' + p.index + ' (' + info.heroType + ')');
        const heroId = HERO_TYPES.indexOf(info.heroType);
        broadcast(table, serverMessage(table, GM.PLAYER_JOINED, concat(i32(p.index), i32(p.team), u8(1), str(info.name),
            i32(heroId), i32(-1), u8(info.random), info.hero, i32(3))));
        maybeBegin(table);
    }

    function maybeBegin(table) {
        if (table.started) return;
        const joined = table.players.filter((p) => p.state === 'playing');
        const waiting = table.players.length < table.expected || table.players.some((p) => p.state === 'joining');
        if (waiting && now() < table.deadline) return;
        if (joined.length < 2) return;
        table.started = true;
        say(table.name + ' begins');
        broadcast(table, serverMessage(table, GM.BATTLE_BEGIN));
        enterPhase(table, 1, PHASE.TILES);
    }

    function enterPhase(table, turn, phase) {
        table.turn = turn;
        table.phase = phase;
        table.phaseStart = now();
        table.part++;
        table.done.clear();
        table.fired.clear();
        if (phase === PHASE.TILES) table.ended4.clear();
    }

    // Phases 2 (tiles, all at once), 4 (one turn per player in seat order)
    // and 5 (cannons, all at once) wait for the players; 1, 3, 6 and 7 pass
    // by themselves in every game.
    function endTurn(table, why) {
        say(table.name + ' (' + table.turn + ', ' + table.phase + ') ended: ' + why);
        broadcast(table, serverMessage(table, GM.END_TURN));
        const { turn, phase } = table;
        if (phase === PHASE.TILES) return enterPhase(table, turn, PHASE.TURNS);
        if (phase === PHASE.TURNS) {
            if (alive(table).some((p) => !table.ended4.has(p.team))) {
                table.phaseStart = now();
                table.part++;
                return undefined;
            }
            return enterPhase(table, turn, PHASE.CANNONS);
        }
        return enterPhase(table, turn + 1, PHASE.TILES);
    }

    const step = (turn, phase) => turn * 10 + phase;
    const silent = (table, p) => step(table.turn, table.phase) - p.seen >= SILENT_TURN;
    const allDone = (table) => alive(table).every((p) => table.done.has(p.team) || silent(table, p));
    const endIfAllDone = (table) => { if (allDone(table)) endTurn(table, 'every player acted'); };

    function onEndTurnRequest(table, p, m) {
        p.seen = Math.max(p.seen, step(table.turn, table.phase));
        if (m.turn !== table.turn || m.phase !== table.phase) return;
        if (table.phase === PHASE.TURNS) {
            if (table.ended4.has(p.team)) return;
            for (const o of alive(table)) {
                if (o.team < p.team) table.ended4.add(o.team);
            }
            table.ended4.add(p.team);
            endTurn(table, 'player ' + p.team + ' ended its turn');
            return;
        }
        table.done.add(p.team);
        endIfAllDone(table);
    }

    function onGame(table, p, bytes) {
        const m = parseMessage(bytes);
        if (p.state === 'left') return;
        if (p.state === 'joining') {
            if (m.type === GM.INIT) onJoinInfo(table, p, m.body);
            return;
        }
        if (m.type === GM.END_TURN_REQUEST) {
            onEndTurnRequest(table, p, m);
            return;
        }
        // The games are ahead: follow them.
        if (m.turn > table.turn || (m.turn === table.turn && m.phase > table.phase)) {
            enterPhase(table, m.turn, m.phase);
        }
        p.lastSeq = Math.max(p.lastSeq, m.seq);
        if (m.reliable && m.type !== GM.ACCEPTED) {
            sendMessage(p.uid, serverMessage(table, GM.ACCEPTED, concat(i32(m.seq), i32(m.sender))));
        }
        let raw = bytes;
        if (m.type === GM.END_GAME) {
            if (new DataView(m.body.buffer).getInt32(0, true) === 3) {
                m.body = i32(2); // a sync error is told as a disconnection
                raw = writeMessage(m);
            }
            lose(table, p);
        }
        if (ORDERS.has(m.type)) {
            p.seen = Math.max(p.seen, step(table.turn, table.phase));
        }
        if (m.reliable) table.history.push(raw);
        for (const o of table.players) {
            if (o !== p && listens(o)) sendMessage(o.uid, raw);
        }
        if (table.phase === PHASE.TILES && m.type === GM.PLACE_TILE) {
            table.done.add(p.team);
            endIfAllDone(table);
        }
        // No player asks for the end of the cannon phase: it ends once each has fired its shots.
        if (table.phase === PHASE.CANNONS && m.type === GM.FIRE_CANNON && table.cannons > 0) {
            const n = (table.fired.get(p.team) ?? 0) + 1;
            table.fired.set(p.team, n);
            if (n >= table.cannons) {
                table.done.add(p.team);
                endIfAllDone(table);
            }
        }
    }

    function lose(table, p) {
        if (!table.losers.includes(p)) table.losers.push(p);
        table.ended4.delete(p.team);
        if (!table.started || table.finished) return;
        if (table.phase === PHASE.TILES || table.phase === PHASE.CANNONS) endIfAllDone(table);
        else if (table.phase === PHASE.TURNS && alive(table).length && alive(table).every((o) => table.ended4.has(o.team))) {
            enterPhase(table, table.turn, PHASE.CANNONS);
        }
    }

    // A player who leaves a running battle: the others get EndGame from that
    // player (reason 2, disconnected; 0, left), numbered after its last message.
    function leaveTable(table, uid, reason) {
        const p = table.players.find((o) => o.uid === uid);
        if (!p || p.state === 'left') return;
        const wasPlaying = p.state === 'playing';
        p.state = 'left';
        if (wasPlaying && table.started && !table.losers.includes(p)) {
            lose(table, p);
            broadcast(table, { seq: p.lastSeq + 1, type: GM.END_GAME, sender: p.index, recipients: [0], turn: table.turn,
                phase: table.phase, body: i32(reason) });
        }
        if (table.players.every((o) => o.state === 'left')) {
            table.finished = true;
            tables.delete(table.room.id);
            say(table.name + ' is over');
        }
    }

    function tickTable(table) {
        if (!table.started) {
            maybeBegin(table);
            if (!table.started && now() >= table.deadline && table.players.filter(listens).length < 2) {
                say(table.name + ' did not begin: not enough players came');
                for (const p of table.players) {
                    send(p.uid, T.TABLE, concat(header(REQUEST, 0x11), u32(0))); // GAME_START_FAILED
                }
                table.finished = true;
                tables.delete(table.room.id);
            }
            return;
        }
        if (table.finished) return;
        const limit = table.limits[table.phase] ?? -1;
        if (limit > 0 && now() - table.phaseStart > limit + OVERTIME_MS) {
            if (table.phase === PHASE.TURNS) {
                const current = alive(table).filter((p) => !table.ended4.has(p.team)).sort((a, b) => a.team - b.team)[0];
                if (current) table.ended4.add(current.team);
            }
            endTurn(table, 'its time ran out');
        } else if (table.phase === PHASE.TILES || table.phase === PHASE.CANNONS) {
            endIfAllDone(table);
        }
    }

    // --- the rooms ---

    function onMessage(room, uid, message) {
        const type = message[0];
        const body = message.subarray(1);
        switch (type) {
            case T.PING:
                // The first PING carries a word and is answered with 0; the later ones a sequence byte, answered with it.
                return send(uid, T.PONG, body.length >= 4 ? u8(0) : u8(body[0] ?? 0));
            case T.PONG:
            case T.HELLO:
                return undefined;
            case T.CASINO:
            case T.RANKED:
            case T.FRIENDLY:
            case T.TABLE:
                return onCasino(room, uid, type, body);
            case T.GAME: {
                const table = tables.get(room.id);
                const p = table && table.players.find((o) => o.uid === uid);
                if (!p) return undefined;
                const l = line(room, uid);
                // inflated in the order the messages came
                l.chain = l.chain.then(() => inflate(body)).then((bytes) => onGame(table, p, bytes))
                    .catch((error) => say('a battle message not read: ' + error.message));
                return undefined;
            }
            default:
                say('message type 0x' + type.toString(16) + ' not answered');
                return undefined;
        }
    }

    return {
        gameClass: RESGEN_CLASS,
        rooms: [{ name: 'CasinoSystem', lobby: RESGEN_LOBBY }],
        attach(handle) {
            api = handle;
        },
        refresh,
        addCaptures,
        joined(room, uid) {
            lines.delete(room.id + ':' + uid);
            // The server speaks first: until then the game's line is not up.
            send(uid, T.PING, u32(20000));
        },
        left(room, uid) {
            lines.delete(room.id + ':' + uid);
            if (room.name === 'CasinoSystem') {
                unqueue(uid);
            }
            const table = tables.get(room.id);
            if (table) leaveTable(table, uid, 2);
            if (room.service && !room.fixed && !room.members.length && !tables.has(room.id)) {
                api.closeRoom(room);
            }
        },
        data(room, uid, bytes) {
            const l = line(room, uid);
            for (const message of l.read(bytes)) {
                onMessage(room, uid, message);
            }
        },
        tick() {
            matchmake();
            for (const table of [...tables.values()]) {
                tickTable(table);
            }
        },
        stats: () => ({ captures: known.map((c) => c.seats), queue: [...queue], tables: [...tables.values()].map((t) => ({
            name: t.name, seats: t.seats, started: t.started, turn: t.turn, phase: t.phase,
            players: t.players.map((p) => ({ uid: p.uid, state: p.state, team: p.team })) })) }),
    };
}

// Settings keys: djb2 hashes of their names.
function djb2(name) {
    let h = 5381;
    for (let i = 0; i < name.length; i++) h = (Math.imul(h, 33) + name.charCodeAt(i)) | 0;
    return h;
}

