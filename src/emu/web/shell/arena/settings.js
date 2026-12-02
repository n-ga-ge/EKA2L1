// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A game's own N-Gage 2.0 settings: the file C:\private\<game UID>\Arena\game.rsc
// that the game installs (game.r01 and on are the same in other languages).
// The N-Gage 2.0 Play Now looks in the lobby list of the game's class for the
// lobby this file names and gives up without it, so the page's SNAP server
// opens a lobby of that name (snap.js nameLobbies).
//
//   parseGameSettings(bytes) -> { gameClass, lobby, minPlayers, maxPlayers, values }
//
// The file is a list of records, each beginning with the word 0x12345678
// (little-endian) and ending where the next begins. Byte 4 is the kind (1 a
// number, 2 a text, 0 a list of choices for the game's settings screen, 3 a
// link), bytes 6..7 the key. A number is the little-endian word at byte 17; a
// text is at byte 23, with its length twice at bytes 21 and 22, and a "/"
// after it. Read from Snakes Subsonic's file; the keys as PhantomLink's
// ARENA.md names them for the original N-Gage's game.rsc (0x2007 the game
// class, 0x200d and 0x200e the most and fewest players), and 0x200A the lobby:
// with a lobby of that name Snakes Subsonic enters it at once.
//
// Dance Fabulous ships the file's source beside it (game.rss, the framework's
// sample with the game's class put in), which names the keys: 0x2007
// EParamGameClassId, 0x2000 EParamUserDataSize, 0x200d EParamMaxPlayers,
// 0x200e EParamMinPlayers, 0x200a EParamLobbyToJoin, 0x200b EParamRoomToJoin
// (a room the game enters by itself in that lobby), 0x2023
// EParamCreateRoomToJoin (it makes that room when it is not there), 0x201b
// EParamReturnContextOnLobbyEntry, 0x2022 EParamRatedLobbies, 0x201f
// EParamLaunchModeWithHost, 0x202c EParamBypassCommunity.

const MAGIC = 0x12345678;
export const KEY_GAME_CLASS = 0x2007;
export const KEY_LOBBY = 0x200a;
export const KEY_ROOM = 0x200b;
export const KEY_MAX_PLAYERS = 0x200d;
export const KEY_MIN_PLAYERS = 0x200e;

export function parseGameSettings(bytes) {
    const data = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes || []);
    const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
    const starts = [];
    for (let i = 0; i + 4 <= data.length; i++) {
        if (view.getUint32(i, true) === MAGIC) {
            starts.push(i);
        }
    }
    const values = new Map();
    starts.forEach((start, n) => {
        const end = n + 1 < starts.length ? starts[n + 1] : data.length;
        if (end - start < 21) {
            return;
        }
        const kind = data[start + 4];
        const key = data[start + 6] | (data[start + 7] << 8);
        if (!key || values.has(key)) {
            return;
        }
        if (kind === 1) {
            values.set(key, view.getUint32(start + 17, true));
        } else if (kind === 2 && end - start >= 23) {
            const length = data[start + 21];
            if (length && data[start + 22] === length && start + 23 + length <= end) {
                values.set(key, String.fromCharCode(...data.subarray(start + 23, start + 23 + length)));
            }
        }
    });
    const text = (key) => (typeof values.get(key) === 'string' ? values.get(key) : '');
    const number = (key) => (typeof values.get(key) === 'number' ? values.get(key) : 0);
    return {
        gameClass: number(KEY_GAME_CLASS),
        lobby: text(KEY_LOBBY),
        room: text(KEY_ROOM),
        minPlayers: number(KEY_MIN_PLAYERS),
        maxPlayers: number(KEY_MAX_PLAYERS),
        values,
    };
}

// Lobbies a game needs by name that its settings do not give, by game class.
// Pro Series Golf plays the course its lobby is named after: an online round
// opens E:\private\2000AFBA\<lobby>_drm.xml, so a lobby called anything else
// gives it no course and the first hole crashes. The names are its courses
// (its Courses.xml, without Trial).
export const KNOWN_LOBBIES = new Map([
    [20309, ['Isola', 'Veridian', 'Bighorn', 'Pinehurst', 'Liverpool', 'Doonbeg']],
]);

// The lobbies to open for a game: the one its settings name, else the known
// ones of its class.
export function lobbiesFor(found) {
    if (!found || !found.gameClass) {
        return [];
    }
    return found.lobby ? [found.lobby] : (KNOWN_LOBBIES.get(found.gameClass) || []);
}

// Where the file may be for a game's UID (a number or "0x..." text): most
// games have it on drive C, some only on the card (Dance Fabulous, AMF Bowling
// Pinbusters!: E:\private\<uid>\Arena\game.rsc).
export function gameSettingsPaths(uid) {
    const folder = '/private/' + (Number(uid) >>> 0).toString(16).toUpperCase().padStart(8, '0') + '/Arena/game.rsc';
    return ['C:' + folder, 'E:' + folder];
}

export function gameSettingsPath(uid) {
    return gameSettingsPaths(uid)[0];
}
