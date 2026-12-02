// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// shell/arena/rankings.js: the rankings servlet's store. Requests are made up
// in the shapes the games send (the items and the texts were read from running
// games), and every answer is checked the way the phone's parser checks it:
// the number of header fields for the board and the operation, the same number
// of fields in every row.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { Rankings, parseRanking, TAKES_NO_ROWS, TIMES } from '../shell/arena/rankings.js';
import { scoreFrames, parseScoreFrame, KIND_SCORES } from '../shell/arena/room.js';
import { parseXml } from '../shell/arena/xml.js';

const item = ([name, value]) => '<item name="' + name + '" value="' + value + '"/>';

// items: [[name, value], ...] (a list, since a request may name `stat` twice)
function request(type, items, { name = 'Ann', gameClass = 7, filters = null } = {}) {
    const list = Array.isArray(items) ? items : Object.entries(items);
    return parseXml('<rankings EventType="' + type + '" source="jabber:' + name + '" name="' + name + '" response="no">' +
        '<request type="' + type + '"><gameinfo gameclassid="' + gameClass + '"/>' +
        (type === 'submit' ? '<playerlist> <player name="' + name + '"/> </playerlist>' : '') +
        '<itemlist>' + list.map(item).join('') +
        (filters ? '<item name="filters"> <itemlist>' + Object.entries(filters).map(item).join('') + '</itemlist></item>' : '') +
        '</itemlist></request></rankings>');
}

// An answer as the phone's parser splits it: status, message, header, rows.
function split(answer) {
    const lines = answer.split('\n');
    assert.equal(lines.pop(), '');
    const [status, message, header, ...rows] = lines.map((line) => line.split('|'));
    return { status: status[0], message: message[0], header, rows };
}

// What nafranking_v3.dll wants: header fields by board and operation, row fields.
const HEADER = {
    playerskills: { getplayer: 7, topn: 6, proximitylist: 6 },
    highscores: { getplayer: 6, topn: 7, proximitylist: 7 },
    hsfilter: { getplayer: 7, topn: 8, proximitylist: 8 },
};

function checkShape(answer, board, operation, rowFields = 4) {
    const parsed = split(answer);
    assert.equal(parsed.status, '0');
    assert.equal(parsed.message, 'OK');
    assert.equal(parsed.header.length, HEADER[board][operation], board + ' ' + operation + ' header');
    assert.equal(parsed.header[4], board);
    for (const row of parsed.rows) {
        assert.equal(row.length, rowFields);
    }
    return parsed;
}

test('a submit is confirmed with six fields and kept; the board then has the score', () => {
    const rankings = new Rankings();
    assert.equal(rankings.answer(request('submit', { HIGH_SCORE: 120, $version: 1, queryid: 77 })), '0\nOK\n1|77|0|0|submit|0\n');
    const top = checkShape(rankings.answer(request('topn', { board: 'highscores', stat: 'HIGH_SCORE', queryid: 8,
        offset: 0, limit: 10, periodicity: 'alltime', ordering: 'natural' })), 'highscores', 'topn');
    assert.deepEqual(top.header, ['1', '8', 'topn', 'HIGH_SCORE', 'highscores', '1', '0']);
    assert.deepEqual(top.rows, [['Ann', '1', '120', '0']]);
    assert.equal(rankings.stats().reports, 1);
});

test('each player keeps the best value; equal scores share a rank; natural is highest first', () => {
    const rankings = new Rankings();
    rankings.answer(request('submit', { SCORE: 50, queryid: 1 }));
    rankings.answer(request('submit', { SCORE: 90, queryid: 2 }));
    rankings.answer(request('submit', { SCORE: 70, queryid: 3 }));   // not better than 90
    rankings.answer(request('submit', { SCORE: 90, queryid: 4 }, { name: 'Bo' }));
    rankings.answer(request('submit', { SCORE: 10, queryid: 5 }, { name: 'Cy' }));
    const top = split(rankings.answer(request('topn', { board: 'highscores', stat: 'SCORE', queryid: 6, limit: 10 })));
    assert.deepEqual(top.rows, [['Ann', '1', '90', '0'], ['Bo', '1', '90', '0'], ['Cy', '3', '10', '0']]);
    // a lap time: anything but natural lists the lowest first
    const low = split(rankings.answer(request('topn', { board: 'highscores', stat: 'SCORE', queryid: 7, limit: 2, ordering: 'reverse' })));
    assert.deepEqual(low.rows, [['Cy', '1', '10', '0'], ['Ann', '2', '50', '0']]);
    // paging
    const second = split(rankings.answer(request('topn', { board: 'highscores', stat: 'SCORE', queryid: 8, offset: 2, limit: 2 })));
    assert.deepEqual(second.header.slice(5), ['1', '2']);
    assert.deepEqual(second.rows, [['Cy', '3', '10', '0']]);
    const beyond = split(rankings.answer(request('topn', { board: 'highscores', stat: 'SCORE', queryid: 9, offset: 3, limit: 2 })));
    assert.deepEqual(beyond.rows, []);
});

test('getplayer: a six-field header on highscores, seven on hsfilter, one row for each stat named', () => {
    const rankings = new Rankings();
    // Café Sudoku's two stats, in one request (PLAYCOUNT first)
    rankings.answer(request('submit', { PLAYCOUNT: 3, SCORE: 1234, queryid: 1 }, { gameClass: 15200 }));
    const card = checkShape(rankings.answer(request('getplayer', [['board', 'highscores'], ['queryid', '2'], ['name', 'Ann'],
        ['stat', 'PLAYCOUNT'], ['stat', 'SCORE']], { gameClass: 15200 })), 'highscores', 'getplayer');
    assert.deepEqual(card.header, ['1', '2', 'getplayer', 'PLAYCOUNT', 'highscores', '2']);
    assert.deepEqual(card.rows, [['Ann', '1', '3', '0'], ['Ann', '1', '1234', '0']]);
    // a player without a score: a row all the same, rank 0 and no score
    const fresh = checkShape(rankings.answer(request('getplayer', [['board', 'highscores'], ['queryid', '3'], ['name', 'Bo'],
        ['stat', 'PLAYCOUNT'], ['stat', 'SCORE']], { name: 'Bo', gameClass: 15200 })), 'highscores', 'getplayer');
    assert.deepEqual(fresh.rows, [['Bo', '0', '0', '0'], ['Bo', '0', '0', '0']]);
    const filtered = checkShape(rankings.answer(request('getplayer', { board: 'hsfilter', queryid: 4, name: 'Bo', stat: 'SONG_0' },
        { name: 'Bo', filters: { DIFFICULTY: 'Easy' } })), 'hsfilter', 'getplayer');
    assert.equal(filtered.rows.length, 1);
});

test('hsfilter: texts and numbers of a report are its filters; a report without the item counts as 0', () => {
    const rankings = new Rankings();
    // Guitar Hero: the score of a song, with the difficulty and the instrument as texts
    rankings.answer(request('submit', { SONG_0: 4100, DIFFICULTY: 'Easy', INSTRUMENT: 'Guitar', queryid: 1 }));
    rankings.answer(request('submit', { SONG_0: 9000, DIFFICULTY: 'Medium Difficulty', INSTRUMENT: 'Guitar', queryid: 1 }));
    rankings.answer(request('submit', { SONG_0: 500, DIFFICULTY: 'Easy', INSTRUMENT: 'Guitar', queryid: 1 }, { name: 'Bo' }));
    const ask = (filters, name = 'Ann') => checkShape(rankings.answer(request('topn', { board: 'hsfilter', stat: 'SONG_0', queryid: 2,
        offset: 0, limit: 10, periodicity: 'alltime', ordering: 'natural' }, { name, filters })), 'hsfilter', 'topn');
    const easy = ask({ DIFFICULTY: 'Easy', INSTRUMENT: 'Guitar' });
    assert.deepEqual(easy.header, ['1', '2', 'topn', 'SONG_0', 'hsfilter', '2', '0', 'alltime']);
    assert.deepEqual(easy.rows, [['Ann', '1', '4100', '0'], ['Bo', '2', '500', '0']]);
    assert.deepEqual(ask({ DIFFICULTY: 'Medium Difficulty', INSTRUMENT: 'Guitar' }).rows, [['Ann', '1', '9000', '0']]);
    // numbers (Hooked On's places and fish): 0 selects the reports that say 0 or nothing
    rankings.answer(request('submit', { TOTAL_XP: 12, LOCATION_ID: 378939982, FISH_ID: 0, queryid: 3 }, { gameClass: 58600 }));
    rankings.answer(request('submit', { TOTAL_XP: 30, LOCATION_ID: 5, queryid: 4 }, { gameClass: 58600 }));
    const place = (filters) => split(rankings.answer(request('proximitylist', { board: 'hsfilter', stat: 'TOTAL_XP', queryid: 5, name: 'Ann',
        above: 1, below: 1 }, { gameClass: 58600, filters }))).rows;
    assert.deepEqual(place({ LOCATION_ID: 378939982, FISH_ID: 0 }), [['Ann', '1', '12', '0']]);
    assert.deepEqual(place({ LOCATION_ID: 5, FISH_ID: 0 }), [['Ann', '1', '30', '0']]);
});

test('proximitylist: the rows around the player, the header as the parser wants it', () => {
    const rankings = new Rankings();
    ['Ann', 'Bo', 'Cy', 'Di', 'Ed'].forEach((name, i) => rankings.answer(request('submit', { S: 100 - i * 10, queryid: i }, { name })));
    const near = checkShape(rankings.answer(request('proximitylist', { board: 'highscores', stat: 'S', queryid: 9, name: 'Cy', above: 1, below: 1 },
        { name: 'Cy' })), 'highscores', 'proximitylist');
    assert.deepEqual(near.rows.map((row) => row[0]), ['Bo', 'Cy', 'Di']);
    assert.deepEqual(near.rows.map((row) => row[1]), ['2', '3', '4']);
    const alone = split(rankings.answer(request('proximitylist', { board: 'highscores', stat: 'S', queryid: 9, name: 'Cy', above: 0, below: 0 },
        { name: 'Cy' })));
    assert.deepEqual(alone.rows, [['Cy', '3', '80', '0']]);
});

test('a board nobody is on: the asking player\'s own row without a score, never another player\'s', () => {
    const rankings = new Rankings();
    // Gameloft's games ask for the top before anything was submitted
    const top = checkShape(rankings.answer(request('topn', { board: 'highscores', stat: 'SCORE', queryid: 1, offset: 0, limit: 10 },
        { gameClass: 30001 })), 'highscores', 'topn');
    assert.deepEqual(top.rows, [['Ann', '1', '0', '0']]);
    assert.equal(top.header[5], '1');
    // the row is not kept: another player still finds the board empty of others
    const other = split(rankings.answer(request('topn', { board: 'highscores', stat: 'SCORE', queryid: 2, limit: 10 }, { name: 'Bo', gameClass: 30001 })));
    assert.deepEqual(other.rows, [['Bo', '1', '0', '0']]);
    assert.equal(rankings.stats().reports, 0);
    // a list around a player who is not on a board that others are on
    rankings.answer(request('submit', { SCORE: 5, queryid: 3 }, { name: 'Cy', gameClass: 30001 }));
    const near = split(rankings.answer(request('proximitylist', { board: 'highscores', stat: 'SCORE', queryid: 4, name: 'Ann', above: 2, below: 2 },
        { gameClass: 30001 })));
    assert.deepEqual(near.rows, [['Ann', '2', '0', '0']]);
    // and the top list then has the real row only
    const real = split(rankings.answer(request('topn', { board: 'highscores', stat: 'SCORE', queryid: 5, limit: 10 }, { gameClass: 30001 })));
    assert.deepEqual(real.rows, [['Cy', '1', '5', '0']]);
    // games that show an empty list as one get it empty
    for (const gameClass of TAKES_NO_ROWS) {
        const empty = split(rankings.answer(request('topn', { board: 'hsfilter', stat: 'T', queryid: 6, limit: 3 }, { gameClass, filters: { TRACK: 1 } })));
        assert.deepEqual(empty.rows, []);
        assert.equal(empty.header[5], '0');
    }
});

test('boards of times: natural is the lowest first', () => {
    const rankings = new Rankings();
    assert.ok(TIMES.has(4120));
    // Ducati Moto: a lap's time in milliseconds, 300000 before a lap was ridden
    rankings.answer(request('submit', { LL_1: 300000, LL_2: 300000, queryid: 1 }, { gameClass: 4120 }));
    rankings.answer(request('submit', { LL_1: 91500, LL_2: 300000, queryid: 2 }, { gameClass: 4120 }));
    rankings.answer(request('submit', { LL_1: 88000, queryid: 3 }, { name: 'Bo', gameClass: 4120 }));
    const top = split(rankings.answer(request('topn', { board: 'highscores', stat: 'LL_1', queryid: 4, offset: 0, limit: 1,
        periodicity: 'alltime', ordering: 'natural' }, { gameClass: 4120 })));
    assert.deepEqual(top.rows, [['Bo', '1', '88000', '0']]);
    const all = split(rankings.answer(request('topn', { board: 'highscores', stat: 'LL_1', queryid: 5, limit: 10 }, { gameClass: 4120 })));
    assert.deepEqual(all.rows, [['Bo', '1', '88000', '0'], ['Ann', '2', '91500', '0']]);
});

test('getMatchID: one line of four fields, the id last, a new one each time', () => {
    const rankings = new Rankings({ now: () => 1796000000000 });
    const first = split(rankings.answer(request('getMatchID', { format: 'csv', $version: 1, queryid: 4 })));
    assert.equal(first.header.length, 4);
    assert.equal(first.header[1], '4');
    assert.match(first.header[3], /^\d+$/);
    const second = split(rankings.answer(request('getMatchID', { queryid: 5 })));
    assert.notEqual(second.header[3], first.header[3]);
    assert.equal(rankings.stats().matches, 2);
});

test('the skills and point boards answer as before', () => {
    const rankings = new Rankings();
    // the player's own skills: Play Now waits for this row (the header says 0 rows, as it always did)
    assert.equal(rankings.answer(request('getplayer', { $version: 1, queryid: 12, board: 'playerskills', name: 'Ann', skilltype: 'arena', format: 'csv' })),
        '0\nOK\n1|12|getplayer||playerskills|0|0\nAnn|0|0|0|0|0\n');
    assert.equal(split(rankings.answer(request('topn', { queryid: 13, board: 'playerskills', offset: 0, limit: 5 }))).header.length, 6);
    assert.equal(rankings.answer(request('topn', { $version: 1, queryid: 8, board: 'ngpsglobal', stat: '', offset: 0, limit: 10 })),
        '0\nOK\n1|8|topn||ngpsglobal|0|0\n');
    assert.equal(rankings.answer(request('proximitylist', { queryid: 9, board: 'ngps', name: 'Ann', above: 2, below: 2 })),
        '0\nOK\n1|9|proximitylist||ngps|0|0\n');
});

test('parseRanking: the items, every stat, the filters, the game class and the player', () => {
    const parsed = parseRanking(request('topn', [['board', 'hsfilter'], ['stat', 'A'], ['stat', 'B'], ['queryid', '3']],
        { name: 'Bo', gameClass: 49227, filters: { DIFFICULTY: 'Easy' } }));
    assert.equal(parsed.operation, 'topn');
    assert.equal(parsed.gameClass, 49227);
    assert.equal(parsed.asker, 'Bo');
    assert.deepEqual(parsed.stats, ['A', 'B']);
    assert.equal(parsed.params.stat, 'A');
    assert.deepEqual(parsed.filters, { DIFFICULTY: 'Easy' });
    assert.equal(parsed.query, '3');
});

test('what is kept: numbers and short texts, no bookkeeping items, no report without a score, no repeats', () => {
    const rankings = new Rankings();
    rankings.answer(request('submit', { A: 5, MODE: 'x|y\nz', $version: 1, queryid: 9, '$ps_points': 3 }));
    assert.deepEqual(rankings.own().map((r) => r.values), [{ A: 5, MODE: 'x y z' }]);
    rankings.answer(request('submit', { A: 5, MODE: 'x|y\nz', queryid: 10 }));          // the same again
    rankings.answer(request('submit', { MODE: 'only text', queryid: 11 }));               // no score in it
    assert.equal(rankings.stats().reports, 1);
    assert.equal(rankings.stats().submits, 3);
    // a name with the separator in it cannot break a row
    rankings.answer(request('submit', { A: 6, queryid: 12 }, { name: 'B|o' }));
    const rows = split(rankings.answer(request('topn', { board: 'highscores', stat: 'A', queryid: 13, limit: 10 }))).rows;
    assert.deepEqual(rows, [['B o', '1', '6', '0'], ['Ann', '2', '5', '0']]);
});

test('scores of another page: added beside the page\'s own, passed on only when the page\'s own', () => {
    const page = new Rankings();
    const passed = [];
    page.onreport = (report) => passed.push(report);
    page.answer(request('submit', { SCORE: 40, queryid: 1 }));
    assert.equal(passed.length, 1);
    assert.deepEqual(passed[0].values, { SCORE: 40 });
    assert.equal(page.add({ gameClass: 7, name: 'Bo', values: { SCORE: 55 }, at: 5 }), true);
    assert.equal(page.add({ gameClass: 7, name: 'Bo', values: { SCORE: 55 }, at: 9 }), false);   // known
    assert.equal(page.add({ gameClass: 7, name: '', values: { SCORE: 1 } }), false);
    assert.equal(page.add({ gameClass: 'x', name: 'Cy', values: { SCORE: 1 } }), false);
    assert.equal(page.add({ gameClass: 7, name: 'Cy', values: null }), false);
    assert.equal(passed.length, 1);
    assert.deepEqual(page.own().map((r) => r.name), ['Ann']);
    const rows = split(page.answer(request('topn', { board: 'highscores', stat: 'SCORE', queryid: 2, limit: 10 }))).rows;
    assert.deepEqual(rows, [['Bo', '1', '55', '0'], ['Ann', '2', '40', '0']]);
    assert.equal(page.stats().fromOthers, 1);
});

test('room frames: reports travel as JSON in frames under the relay\'s limit', () => {
    const reports = [];
    for (let i = 0; i < 400; i++) {
        reports.push({ gameClass: 7, name: 'Ann', values: { SCORE: i, TRACK: 'a track with a long name ' + i }, at: i });
    }
    const frames = scoreFrames(reports);
    assert.ok(frames.length > 1);
    const back = [];
    for (const frame of frames) {
        assert.equal(frame[0], KIND_SCORES);
        assert.ok(frame.length < 20000);
        back.push(...parseScoreFrame(frame));
    }
    assert.deepEqual(back, reports);
    assert.deepEqual(scoreFrames([]), []);
    assert.deepEqual(parseScoreFrame(Uint8Array.from([KIND_SCORES, 0x7b, 0x7d])), []);       // not a list
    assert.deepEqual(parseScoreFrame(Uint8Array.from([KIND_SCORES, 0x5b, 0x31, 0x2c])), []); // cut off
    assert.deepEqual(parseScoreFrame(Uint8Array.from([1, 0x5b, 0x5d])), []);                 // another kind
});
