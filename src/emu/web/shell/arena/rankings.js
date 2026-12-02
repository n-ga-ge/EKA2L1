// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The N-Gage 2.0 service's rankings (POST /ngi/servlets/rankings on
// new.arena.n-gage.com), kept by the page: what a game submits is remembered
// for the life of the page, and its boards are answered from that. Nothing is
// invented: a board holds the scores the page's own player submitted and those
// the other pages of its multiplayer room submitted (room.js carries them),
// and the only row made up is the asking player's own, with no score, on a
// board nobody is on yet (most games do not survive a list without rows).
//
//   const rankings = new Rankings();
//   rankings.answer(parseXml(body))   the CSV text for one request
//   rankings.onreport = (report) => … a score this page's player submitted
//   rankings.own()                    those reports, to hand to another page
//   rankings.add(report)              a report from another page
//
// A request (ngage-arena's fixtures of the 5320's NAFRanking_V3):
//
//   <rankings EventType="submit" source="jabber:Ann" name="Ann" …>
//     <request type="submit"><gameinfo gameclassid="58600" MatchId=""/>
//       <playerlist><player name="Ann"/></playerlist>
//       <itemlist><item name="TOTAL_XP" value="12"/> … <item name="$version" value="1"/>
//         <item name="queryid" value="5"/></itemlist></request></rankings>
//
// and for a board `type` is topn, proximitylist or getplayer, with the items
// board, stat, offset and limit (topn), name, above and below (proximitylist),
// name (getplayer), periodicity, ordering, and for the board `hsfilter` an
// item `filters` that holds an itemlist of its own.
//
// A report is the items of one submit, numbers and texts (Guitar Hero says
// DIFFICULTY "Easy" and INSTRUMENT "Guitar" beside SONG_0 "0"). A board lists
// each player's best value of `stat` among the reports that have every
// filter's value (a report says which track, song or place it is about in
// items of its own; an item it lacks counts as 0); `ordering` natural is the
// board's own order: the highest first, or the lowest where the scores are
// times (TIMES); anything else is the other way round. Equal scores share a
// rank.
//
// The answer is CSV: "0", "OK", a header, then one line per row.
//
//   header   1|<query id>|<operation>|<stat>|<board>|<rows>|<offset>|<periodicity>
//            cut to the number of fields the phone's parser wants for the
//            board and the operation (HEADER_FIELDS); point boards (ngps,
//            ngpsglobal) have an empty stat and seven fields
//   row      <name>|<rank>|<score>|0
//            A getplayer may name several stats and gets one row for each, in
//            their order: Café Sudoku asks for PLAYCOUNT and SCORE and shows
//            the first row's score as "Games played", the second's as "Total
//            score" (seen with made-up rows in the running game).
//   skills   <name>|<rank>|<points>|<wins>|<losses>|<draws>   (playerskills)
//   submit   1|<query id>|0|0|submit|0
//   match    1|<query id>|getMatchID|<match id>   (operation getMatchID)
//
// What the phone's library takes (nafranking_v3.dll of the N-Gage runtime
// 1.40 on the 5320, read from the running game): the answer's lines are split
// at "|"; every line after the header must have as many fields as the first
// of them; the board is the header's fifth field and picks the parser, the
// operation the request was sent with picks its variant, and each variant
// wants one number of header fields and, when rows follow, one number of
// fields in a row, else the game is told the request failed (Café Sudoku's
// "Failed!" on a getplayer answered with a seven-field header). An answer
// without rows is a result without rows, not an error. The parsers are at
// code offsets 0x7068 (playerskills), 0x73f2 (highscores) and 0x7774
// (hsfilter), three each for getplayer, topn and proximitylist; a submit's
// (0x6c8a) wants six fields, and getMatchID's (0x6d3a) four, of which the
// last is the id (a seven-field answer gave the game an error and no id).
//
//                  getplayer        topn             proximitylist
//   playerskills   7, rows of 6     6, rows of 7     6, rows of 7
//   highscores     6, rows of 4     7, rows of 4     7, rows of 4
//   hsfilter       7, rows of 4     8, rows of 4     8, rows of 4

import { child } from './xml.js';

const MAX_REPORTS = 4096;       // kept in all; the oldest of other pages go first
const MAX_ITEMS = 64;           // items of one report
const MAX_NAME = 64;
const MAX_ROWS = 100;           // rows of one answer
const MAX_STATS = 16;           // stats one getplayer may name
const POINT_BOARDS = new Set(['ngps', 'ngpsglobal']);
const HEADER_FIELDS = {
    playerskills: { getplayer: 7, topn: 6, proximitylist: 6 },
    highscores: { getplayer: 6, topn: 7, proximitylist: 7 },
    hsfilter: { getplayer: 7, topn: 8, proximitylist: 8 },
};

// Game classes whose game shows a top list without rows as what it is, so
// that nothing has to be put into it:
//   4130   AMF Bowling Pinbusters! (High Scores: "Empty")
//   32685  Powerboat Challenge ("You need to upload a highscore in order to
//          play 'Shadow Racing'")
// Every other game gets the asking player's own row, with no score, on a
// board nobody is on yet. Six of the eight games seen asking for a top list
// do not survive an empty one: Tomb Raider: Underworld, Guitar Hero World
// Tour, Asphalt 4 and Real Football 2009 end with USER-EXEC 3, Ducati Moto
// reads address 0xC0000, Prince of Persia waits for ever. So a game not seen
// yet is given the row.
export const TAKES_NO_ROWS = new Set([4130, 32685]);

// Game classes whose scores are times, so that the lowest is the best. A
// request says `ordering` natural, which is the board's own order, and the
// service knew that order for each game's boards; here it is highest first
// except for these:
//   4120   Ducati Moto (a lap's time in milliseconds; 300000 before a lap was ridden)
//   32685  Powerboat Challenge (CHALLENGE_TIMES)
export const TIMES = new Set([4120, 32685]);

const clean = (value, limit = MAX_NAME) => String(value ?? '').replace(/[|\r\n]/g, ' ').trim().slice(0, limit);

function integer(value) {
    const text = String(value ?? '').trim();
    return /^-?\d{1,15}$/.test(text) ? Number(text) : null;
}

// One request, taken apart: { operation, gameClass, asker, player, query,
// params, stats, filters }. `asker` is the account the request is sent for,
// `player` the one a submit is about (the same, in what the games send),
// `stats` every `stat` item in its order (a getplayer may name several).
export function parseRanking(root) {
    const request = child(root, 'request');
    const operation = request?.attrs.type || root.attrs.EventType || '';
    const params = {};
    const filters = {};
    const stats = [];
    for (const item of child(request, 'itemlist')?.children || []) {
        const name = item.attrs.name;
        if (!name) {
            continue;
        }
        if (name === 'filters') {
            for (const entry of child(item, 'itemlist')?.children || []) {
                if (entry.attrs.name && entry.attrs.value !== undefined) {
                    filters[entry.attrs.name] = entry.attrs.value;
                }
            }
        } else if (item.attrs.value !== undefined) {
            if (name === 'stat' && stats.length < MAX_STATS) {
                stats.push(item.attrs.value);
            }
            params[name] = item.attrs.value;
        }
    }
    if (stats.length) {
        params.stat = stats[0];
    }
    const source = /^jabber:(.+)$/i.exec(root.attrs.source || '');
    const asker = clean(root.attrs.name || (source ? source[1] : ''));
    const listed = child(child(request, 'playerlist'), 'player')?.attrs.name;
    return {
        operation,
        gameClass: integer(child(request, 'gameinfo')?.attrs.gameclassid) || 0,
        asker,
        player: clean(listed || asker),
        query: params.queryid || '0',
        params,
        stats,
        filters,
    };
}

export class Rankings {
    constructor({ now = () => Date.now(), log = () => {} } = {}) {
        this.now = now;
        this.log = log;
        this.reports = [];       // { gameClass, name, values: { ITEM: number }, at, own }
        this.onreport = null;    // (report) => void, for each report of this page's player
        this.trace = [];         // the last requests, for the diagnostics
        this.counters = { submits: 0, reads: 0, matches: 0, fromOthers: 0 };
        this.lastMatch = 0;
    }

    stats() {
        return { ...this.counters, reports: this.reports.length, last: this.trace.slice(-20) };
    }

    // A new match's id: the clock's seconds and a count within the second.
    matchId() {
        this.lastMatch = Math.max(this.lastMatch + 1, (Math.floor(this.now() / 1000) % 10000000) * 100);
        return this.lastMatch;
    }

    // --- the store ----------------------------------------------------------------

    // Keeps one report; null when it holds no score or is one it has already.
    keep(report) {
        const name = clean(report.name);
        const gameClass = integer(report.gameClass);
        if (!name || gameClass === null || !report.values || typeof report.values !== 'object') {
            return null;
        }
        const values = {};
        let scores = 0;
        for (const [key, value] of Object.entries(report.values).slice(0, MAX_ITEMS)) {
            if (key.startsWith('$') || key === 'queryid' || key.length > MAX_NAME) {
                continue;
            }
            const number = integer(value);
            values[key] = number !== null ? number : clean(value);
            scores += number !== null ? 1 : 0;
        }
        if (!scores) {
            return null;
        }
        const kept = { gameClass, name, values, at: Number(report.at) || this.now(), own: !!report.own };
        const same = (a) => a.gameClass === gameClass && a.name.toLowerCase() === name.toLowerCase() &&
            Object.keys(a.values).length === Object.keys(values).length &&
            Object.entries(values).every(([k, v]) => a.values[k] === v);
        const known = this.reports.find(same);
        if (known) {
            known.own = known.own || kept.own;
            return null;
        }
        this.reports.push(kept);
        if (this.reports.length > MAX_REPORTS) {
            // another page's oldest report goes first, then this page's
            const at = this.reports.findIndex((r) => !r.own);
            this.reports.splice(at < 0 ? 0 : at, 1);
        }
        return kept;
    }

    // A report another page of the room sent (room.js).
    add(report) {
        const kept = this.keep({ ...report, own: false });
        if (kept) {
            this.counters.fromOthers++;
        }
        return !!kept;
    }

    // What this page's own player submitted, as plain data for another page.
    own() {
        return this.reports.filter((r) => r.own).map(({ gameClass, name, values, at }) => ({ gameClass, name, values, at }));
    }

    // The players of one board, best first: [{ name, score, rank }].
    board(gameClass, stat, filters = {}, ordering = 'natural') {
        const highest = (!ordering || ordering === 'natural') !== TIMES.has(gameClass);
        const wanted = Object.entries(filters).map(([key, value]) => [key, integer(value) ?? clean(value).toLowerCase()]);
        const fits = (report) => wanted.every(([key, value]) => {
            const have = report.values[key] ?? 0;
            return (typeof have === 'string' ? have.toLowerCase() : have) === (value === '' ? 0 : value);
        });
        const best = new Map();   // lower-case name -> { name, score, at }
        for (const report of this.reports) {
            const score = report.values[stat];
            if (report.gameClass !== gameClass || typeof score !== 'number' || !fits(report)) {
                continue;
            }
            const key = report.name.toLowerCase();
            const have = best.get(key);
            if (!have) {
                best.set(key, { name: report.name, score, at: report.at });
            } else {
                have.score = (highest ? score > have.score : score < have.score) ? score : have.score;
                have.at = Math.min(have.at, report.at);
            }
        }
        const rows = [...best.values()].sort((a, b) => (highest ? b.score - a.score : a.score - b.score) ||
            a.at - b.at || a.name.localeCompare(b.name));
        let rank = 0;
        rows.forEach((row, i) => {
            if (!i || row.score !== rows[i - 1].score) {
                rank = i + 1;
            }
            row.rank = rank;
        });
        return rows;
    }

    // --- the servlet ---------------------------------------------------------------

    // The CSV text that answers one request (the parsed <rankings> element).
    answer(root) {
        const request = parseRanking(root);
        const { operation, gameClass, asker, params, stats, filters, query } = request;
        const board = params.board || '';
        this.trace.push({ at: this.now(), operation, gameClass, asker, board, stat: params.stat || '', params, filters });
        if (this.trace.length > 64) {
            this.trace.shift();
        }
        if (operation === 'submit') {
            this.counters.submits++;
            const kept = this.keep({ gameClass, name: request.player, values: params, at: this.now(), own: true });
            if (kept && this.onreport) {
                try {
                    this.onreport({ gameClass, name: kept.name, values: kept.values, at: kept.at });
                } catch (error) {
                    this.log('rankings: a report was not passed on: ' + error.message);
                }
            }
            return '0\nOK\n1|' + query + '|0|0|submit|0\n';
        }
        if (operation.toLowerCase() === 'getmatchid') {
            // one line of four fields, the match's id the last (the parser at
            // 0x6d3a); an id is a number no other page of a room gives
            this.counters.matches++;
            return '0\nOK\n1|' + query + '|getMatchID|' + this.matchId() + '\n';
        }
        this.counters.reads++;
        const offset = Math.max(0, integer(params.offset) || 0);
        let stat = params.stat || '';
        let rows = [];
        let line = (row) => [row.name, row.rank, row.score, 0].join('|');
        const name = clean(params.name || asker);
        if (POINT_BOARDS.has(board)) {
            // N-Gage points: none are given here, so nobody is on these boards
            stat = '';
        } else if (board === 'playerskills') {
            // The player's own skills (PhantomLink's playerskills rows). Without
            // the row the N-Gage 2.0 Play Now (Snakes Subsonic's Filtered Mode)
            // waits for the profile until its countdown runs out.
            if (operation === 'getplayer' && name) {
                rows = [{ name }];
                line = (row) => [row.name, 0, 0, 0, 0, 0].join('|');
            }
        } else {
            const all = this.board(gameClass, stat, filters, params.ordering);
            const at = (list) => list.findIndex((row) => row.name.toLowerCase() === name.toLowerCase());
            const mine = at(all);
            if (operation === 'getplayer') {
                // the player's own row, one for each stat the request names;
                // without a score, rank 0 and no score
                rows = !name ? [] : (stats.length ? stats : [stat]).map((one, i) => {
                    const list = i ? this.board(gameClass, one, filters, params.ordering) : all;
                    return list[at(list)] || { name, rank: 0, score: 0 };
                });
            } else if (operation === 'proximitylist') {
                if (mine >= 0) {
                    const above = Math.max(0, integer(params.above) || 0);
                    const below = Math.max(0, integer(params.below) || 0);
                    rows = all.slice(Math.max(0, mine - above), mine + below + 1);
                }
            } else {
                const limit = Math.min(MAX_ROWS, Math.max(1, integer(params.limit) || 10));
                rows = all.slice(offset, offset + limit);
            }
            if (!rows.length && operation !== 'getplayer' && name && mine < 0 && !offset && !TAKES_NO_ROWS.has(gameClass) &&
                (operation === 'proximitylist' || !all.length)) {
                // nobody is on the board (or, for a list around the player,
                // the player is not): the player's own row, without a score
                rows = [{ name, rank: all.length + 1, score: 0 }];
            }
        }
        rows = rows.slice(0, MAX_ROWS);
        // (the skills answer has said 0 rows since Play Now first took it: kept)
        const header = ['1', query, operation, stat, board, board === 'playerskills' ? 0 : rows.length, offset,
            params.periodicity || 'alltime'].slice(0, HEADER_FIELDS[board]?.[operation] || 7);
        return '0\nOK\n' + header.join('|') + '\n' + rows.map((row) => line(row) + '\n').join('');
    }
}
