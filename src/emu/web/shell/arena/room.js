// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The N-Gage 2.0 service of a page, and how the pages of one multiplayer room
// share its game server.
//
//   const arena = installRoomArena(hub, session, { log });
//
// Every page answers the web services and Jabber itself (community.js,
// xmpp.js): any name and password logs in, and nothing is kept. The SNAP game
// server, where the players meet in lobbies and rooms and their games' data
// passes, must be one for all of them: it runs on the page of the room's first
// member (id 1, who made the room), and the other members' guests reach it
// through the room relay. Alone, or out of a room, a page plays against its own
// server, which then only has its own player.
//
// On the relay a frame of this service starts with ARENA_MAGIC (net.js); after
// it, one byte of kind and the kind's body:
//
//   KIND_SNAP  1  host length (1 byte), host name (ASCII), one SNAP datagram.
//                 From a member to the room's first: what its guest sent to that
//                 host. Back: the server's answer to that member's guest. The
//                 host name lets the server tell the guest, in its login answer,
//                 the address the emulator gave that name (inet.js nameAddress),
//                 so its guest comes back to the same name.
//
//   KIND_GAME_DATA  2  a game service's data between pages: one byte of what
//                 it is, then its bytes. From the room's first to every
//                 member: a question (empty); from a member to the room's
//                 first: the answer. Reset Generation's kept battle starts
//                 (resgen.js) travel so, one per frame (DATA_CAPTURES).
//
//   KIND_SCORES  3  ranking reports, as JSON text: a list of { gameClass,
//                 name, values, at } (rankings.js). Every page keeps its own
//                 rankings; a page sends each score its player submits to
//                 all the others, and everything its player submitted so far
//                 to a member that is new to it. So the boards of a room's
//                 pages hold the scores of all its players, whoever came
//                 first and whoever leaves.
//
// A member that leaves the room, or the room's first becoming someone else,
// detaches that member from the server like a player that went silent.

import { installArena, SnapServer, udpService } from './index.js';
import { nameAddress } from '../inet.js';

export const KIND_SNAP = 1;
export const KIND_GAME_DATA = 2;
export const KIND_SCORES = 3;
export const DATA_CAPTURES = 1;
const SCORES_FRAME = 16000;   // bytes of reports in one frame, about
const SCORES_MAX = 512;       // reports taken from one frame

const encoder = new TextEncoder();
const decoder = new TextDecoder();

function snapFrame(host, datagram) {
    const name = encoder.encode(String(host || '').slice(0, 255));
    const frame = new Uint8Array(2 + name.length + datagram.length);
    frame[0] = KIND_SNAP;
    frame[1] = name.length;
    frame.set(name, 2);
    frame.set(datagram, 2 + name.length);
    return frame;
}

function gameDataFrame(what, bytes) {
    const frame = new Uint8Array(2 + bytes.length);
    frame[0] = KIND_GAME_DATA;
    frame[1] = what;
    frame.set(bytes, 2);
    return frame;
}

// Ranking reports as frames of KIND_SCORES, each under the relay's limit.
export function scoreFrames(reports) {
    const frames = [];
    let batch = [];
    let size = 2;
    const flush = () => {
        if (batch.length) {
            const text = encoder.encode('[' + batch.join(',') + ']');
            const frame = new Uint8Array(1 + text.length);
            frame[0] = KIND_SCORES;
            frame.set(text, 1);
            frames.push(frame);
        }
        batch = [];
        size = 2;
    };
    for (const report of reports) {
        const one = JSON.stringify(report);
        if (one.length > SCORES_FRAME) continue;
        if (size + one.length + 1 > SCORES_FRAME) flush();
        batch.push(one);
        size += one.length + 1;
    }
    flush();
    return frames;
}

// The reports of one KIND_SCORES frame; an empty list when it is not one.
export function parseScoreFrame(bytes) {
    if (bytes.length < 3 || bytes[0] !== KIND_SCORES) return [];
    try {
        const list = JSON.parse(decoder.decode(bytes.subarray(1)));
        return Array.isArray(list) ? list.slice(0, SCORES_MAX).filter((item) => item && typeof item === 'object') : [];
    } catch {
        return [];
    }
}

function parseSnapFrame(bytes) {
    if (bytes.length < 2 || bytes[0] !== KIND_SNAP || bytes.length < 2 + bytes[1]) return null;
    const host = decoder.decode(bytes.subarray(2, 2 + bytes[1]));
    return { host, datagram: bytes.slice(2 + bytes[1]) };
}

export function installRoomArena(hub, session, { log = () => {}, snapOptions = {} } = {}) {
    let arena = null;
    const server = new SnapServer({ log, keyFor: (name) => (arena ? arena.keyFor(name) : null), login: 'challenge', debug: !!globalThis.ARENA_DEBUG || /[?&]arenadebug=1/.test(globalThis.location?.search || ''), ...snapOptions });
    server.start();
    const local = udpService(server, 'local');

    // The page's guest: to the page's own server, or to the room's first.
    let lastPeer = null;
    const proxy = {
        datagram(peer, bytes) {
            if (joined()) {
                lastPeer = peer;
                session.sendArena(1, snapFrame(peer.host, bytes));
                counters.up++;
                return;
            }
            local.datagram(peer, bytes);
        },
    };
    const counters = { up: 0, down: 0, served: 0, scoresIn: 0, scoresOut: 0 };
    const joined = () => session && session.state === 'open' && session.id && session.id !== 1;
    const hosting = () => session && session.state === 'open' && session.id === 1;

    // The other members, on the room's first page: one player of the server each.
    const members = new Map(); // member id -> deliver(bytes)

    // Game data between pages (KIND_GAME_DATA): what this page answers when
    // the room's first asks, and what the room's first does with the answers.
    const answers = new Map(); // what -> async () => [bytes, ...]
    const receivers = new Map(); // what -> (bytes, from) => void

    if (session) {
        session.onArena = (src, bytes) => {
            if (bytes.length && bytes[0] === KIND_SCORES) {
                // another player's scores: kept beside this page's own
                let kept = 0;
                for (const report of parseScoreFrame(bytes)) kept += arena.community.scores.add(report) ? 1 : 0;
                counters.scoresIn += kept;
                return;
            }
            if (bytes.length >= 2 && bytes[0] === KIND_GAME_DATA) {
                const what = bytes[1];
                const body = bytes.slice(2);
                if (!body.length && src === 1 && joined() && answers.has(what)) {
                    Promise.resolve(answers.get(what)()).then((list) => {
                        for (const item of list || []) session.sendArena(1, gameDataFrame(what, item));
                    }).catch((error) => log('game data ' + what + ' not answered: ' + error.message));
                } else if (body.length && hosting() && receivers.has(what)) {
                    receivers.get(what)(body, src);
                }
                return;
            }
            const frame = parseSnapFrame(bytes);
            if (!frame) return;
            if (hosting()) {
                let deliver = members.get(src);
                if (!deliver) {
                    deliver = server.attach(`member-${src}`, (answer) => session.sendArena(src, snapFrame(frame.host, answer)),
                        { address: nameAddress(frame.host) });
                    members.set(src, deliver);
                }
                counters.served++;
                deliver(frame.datagram);
            } else if (joined() && src === 1 && lastPeer) {
                counters.down++;
                lastPeer.reply(frame.datagram);
            }
        };
    }

    // The scores this page's player submitted, to the other pages of the room:
    // each as it is submitted, and all of them to a member new to this page.
    const told = new Set(); // member ids that have this page's scores
    const sendScores = (id, reports) => {
        for (const frame of scoreFrames(reports)) {
            if (session.sendArena(id, frame)) counters.scoresOut++;
        }
    };

    // Who is in the room changed: members that left, or all of them when this
    // page no longer hosts, leave the server; new members get this page's scores.
    const follow = () => {
        for (const id of [...members.keys()]) {
            if (!hosting() || !session.peers.has(id)) {
                server.detach(`member-${id}`);
                members.delete(id);
            }
        }
        if (!session) return;
        const open = session.state === 'open';
        for (const id of [...told]) {
            if (!open || !session.peers.has(id)) told.delete(id);
        }
        if (!open || !arena) return;
        for (const id of session.peers.keys()) {
            if (told.has(id)) continue;
            told.add(id);
            sendScores(id, arena.community.scores.own());
        }
    };

    arena = installArena(hub, { log, remote: proxy });
    arena.community.scores.onreport = (report) => {
        if (!session || session.state !== 'open') return;
        for (const id of session.peers.keys()) {
            if (told.has(id)) {
                sendScores(id, [report]);
            } else {
                // a member not told yet gets everything, this report included
                told.add(id);
                sendScores(id, arena.community.scores.own());
            }
        }
    };
    return {
        ...arena,
        snap: server,
        follow,
        // Game data between pages: answer(what, async () => [bytes]) on every
        // page; receive(what, (bytes, member) => ...) and ask(what) on the
        // room's first (ask returns false when this page is not it).
        answer(what, fn) { answers.set(what, fn); },
        receive(what, fn) { receivers.set(what, fn); },
        ask(what) {
            if (!hosting()) return false;
            for (const id of session.peers.keys()) {
                if (id !== 1) session.sendArena(id, gameDataFrame(what, new Uint8Array(0)));
            }
            return true;
        },
        stats: () => ({ ...arena.stats(), snap: server.stats(), relay: { ...counters, members: members.size } }),
        stop() {
            server.stop();
            arena.stop();
        },
    };
}
