// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A game's N-Gage 2.0 settings file (arena/settings.js), made up here in the
// layout of the games' game.rsc, and the lobby the SNAP server opens for it.

import test from 'node:test';
import assert from 'node:assert/strict';
import { parseGameSettings, gameSettingsPath, gameSettingsPaths, lobbiesFor } from '../shell/arena/settings.js';
import { SnapServer } from '../shell/arena/snap.js';

function record(kind, key, tail) {
    const out = new Uint8Array(60);
    new DataView(out.buffer).setUint32(0, 0x12345678, true);
    out[4] = kind;
    out[6] = key & 0xff;
    out[7] = key >> 8;
    out[13] = 1;
    out.set(tail, 17);
    return out;
}

const number = (key, value) => record(1, key, [value & 0xff, (value >> 8) & 0xff, (value >> 16) & 0xff, value >>> 24]);
const text = (key, value) => record(2, key, [0, 0, 0, 0, value.length, value.length, ...[...value].map((c) => c.charCodeAt(0)), 0x2f]);

function file(...records) {
    const head = new Uint8Array(0x35);
    const parts = [head, ...records];
    const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
    let at = 0;
    for (const p of parts) {
        out.set(p, at);
        at += p.length;
    }
    return out;
}

test('game.rsc: the game class, the lobby and the players', () => {
    const found = parseGameSettings(file(number(0x2007, 0xe48e), number(0x2000, 6), text(0x200a, 'Bo Lobby'),
        record(0, 0, [5, 5, 0x41]), number(0x200d, 4), number(0x200e, 2)));
    assert.equal(found.gameClass, 0xe48e);
    assert.equal(found.lobby, 'Bo Lobby');
    assert.equal(found.maxPlayers, 4);
    assert.equal(found.minPlayers, 2);
    assert.equal(found.values.get(0x2000), 6);
});

test('game.rsc: nothing usable gives nothing', () => {
    assert.deepEqual(parseGameSettings(new Uint8Array(10)).lobby, '');
    assert.equal(parseGameSettings(file(text(0x200a, ''))).lobby, '');
    assert.equal(gameSettingsPath(0x2000afbd), 'C:/private/2000AFBD/Arena/game.rsc');
    assert.equal(gameSettingsPath('0x2000afbd'), 'C:/private/2000AFBD/Arena/game.rsc');
    // drive C first, then the card (Dance Fabulous has the file only there)
    assert.deepEqual(gameSettingsPaths('0x2000afc7'), ['C:/private/2000AFC7/Arena/game.rsc', 'E:/private/2000AFC7/Arena/game.rsc']);
});

test('the SNAP server opens the named lobby, before or after the class has lobbies', () => {
    const before = new SnapServer({ log: () => {} });
    before.nameLobbies(77, ['Ann Lobby']);
    assert.deepEqual(before.lobbiesOf(77).map((l) => l.name), ['Ann Lobby']);

    const after = new SnapServer({ log: () => {} });
    after.lobbiesOf(77);
    after.nameLobbies(77, ['Ann Lobby']);
    assert.deepEqual(after.lobbiesOf(77).map((l) => l.name).sort(), ['Ann Lobby', 'Lobby']);
    assert.deepEqual(after.lobbiesOf(78).map((l) => l.name), ['Lobby']);
});

test('the lobbies of a game: its own, else the known ones of its class (Pro Series Golf: its courses)', () => {
    assert.deepEqual(lobbiesFor({ gameClass: 58510, lobby: 'Multiplayer' }), ['Multiplayer']);
    assert.deepEqual(lobbiesFor({ gameClass: 20309, lobby: '' }).slice(0, 2), ['Isola', 'Veridian']);
    assert.deepEqual(lobbiesFor({ gameClass: 33810, lobby: '' }), []);
    assert.deepEqual(lobbiesFor(null), []);
});
