// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The device chooser: what the page makes of the emulator's question when a
// game asks which device to connect to (net.js: readChoice, the Session's
// choice, choose and cancelChoice against a made-up /v1/net/choice), and the
// decisions of the list itself (chooser.js: the gamepad, the focus, the rows).
// The dialog's elements are a browser's, and are tried there by
// tools/web/nettest.mjs with three pages.

import assert from 'node:assert/strict';
import test from 'node:test';

import { GUARD_MS, firstStop, freshActions, heldKeyActs, moveFocus, padActions, rowsOf } from '../shell/chooser.js';
import { Input } from '../shell/input.js';
import { Session, readChoice, sameChoice } from '../shell/net.js';

const peers = () => new Map([[2, 'Bo'], [3, 'Cy']]);
const answer = (changes = {}) => ({
  asks: true,
  request: 7,
  devices: [
    { peer: 3, address: '00:11:22:33:44:03', name: 'Cy', listening: false },
    { peer: 2, address: '00:11:22:33:44:02', name: '101fd3f5Bo', listening: true },
  ],
  ...changes,
});

// The emulator's side of /v1/net/choice, as far as a Session can tell.
function emulator(first = answer()) {
  const emu = { state: first, calls: [], refuse: null };
  emu.request = async (method, target, body) => {
    emu.calls.push([method, target, body || null]);
    const reply = (status, value) => ({ status, ok: status >= 200 && status < 300, json: () => value });
    if (target !== '/v1/net/choice') return reply(404, {});
    if (method === 'GET' || method === 'PATCH') return reply(200, emu.state);
    if (emu.refuse) return reply(emu.refuse, { error: 'refused' });
    if (!body || body.request !== emu.state.request) return reply(409, { error: 'stale' });
    if (body.peer !== undefined && !emu.state.devices.some((device) => device.peer === body.peer)) return reply(404, { error: 'no_peer' });
    emu.answered = body;
    emu.state = { asks: true, request: 0, devices: [] };
    return reply(200, emu.state);
  };
  return emu;
}

function sessionIn(emu, members = peers()) {
  const session = new Session({}, () => null, emu ? emu.request : null);
  session.state = 'open';
  session.id = 1;
  session.peers = members;
  return session;
}

const settle = () => new Promise((resolve) => { setTimeout(resolve, 5); });

test('readChoice: the members by id, under their names in the room', () => {
  assert.deepEqual(readChoice(answer(), peers()), {
    request: 7,
    devices: [{ id: 2, name: 'Bo', listening: true }, { id: 3, name: 'Cy', listening: false }],
  });
});

test('readChoice: nothing waits', () => {
  assert.equal(readChoice(null, peers()), null);
  assert.equal(readChoice({}, peers()), null);
  assert.equal(readChoice(answer({ request: 0 }), peers()), null);
  assert.equal(readChoice(answer({ request: 'x' }), peers()), null);
  assert.equal(readChoice('text', peers()), null);
});

test('readChoice: a device the room does not know, a wrong id and a repeated one are left out', () => {
  const choice = readChoice(answer({ devices: [
    { peer: 9, name: 'Gone', listening: true },
    { peer: 0, name: 'Nobody' },
    { peer: 2, name: 'Bo', listening: 'yes' },
    { peer: 2, name: 'Bo again', listening: true },
    null,
  ] }), peers());
  assert.deepEqual(choice.devices, [{ id: 2, name: 'Bo', listening: false }]);
  assert.deepEqual(readChoice(answer({ devices: 'none' }), peers()).devices, []);
});

test('readChoice: a member without a name gets one, and control characters are not shown', () => {
  const choice = readChoice(answer(), new Map([[2, ''], [3, 'C\u0003y']]));
  assert.deepEqual(choice.devices.map((device) => device.name), ['Player 2', 'Cy']);
});

test('sameChoice: what would be shown the same way', () => {
  const one = readChoice(answer(), peers());
  assert.equal(sameChoice(one, readChoice(answer(), peers())), true);
  assert.equal(sameChoice(null, null), true);
  assert.equal(sameChoice(one, null), false);
  assert.equal(sameChoice(one, readChoice(answer({ request: 8 }), peers())), false);
  assert.equal(sameChoice(one, readChoice(answer(), new Map([[2, 'Bo']]))), false);
  assert.equal(sameChoice(one, readChoice(answer(), new Map([[2, 'Bob'], [3, 'Cy']]))), false);
  const quiet = answer();
  quiet.devices[1].listening = false;
  assert.equal(sameChoice(one, readChoice(quiet, peers())), false);
});

test('a Session with the control API tells the emulator that the page asks its player', async () => {
  const emu = emulator();
  sessionIn(emu);
  await settle();
  assert.deepEqual(emu.calls[0], ['PATCH', '/v1/net/choice', { ask: true }]);
});

test('a Session without the control API asks nothing and has no question', async () => {
  const session = sessionIn(null);
  assert.equal(await session.refreshChoice(), null);
  assert.equal(await session.choose(2), false);
  assert.equal(await session.cancelChoice(), false);
});

test('the question reaches whoever shows it, once per change', async () => {
  const emu = emulator();
  const session = sessionIn(emu);
  const shown = [];
  session.onChoice = (choice) => shown.push(choice);
  await session.refreshChoice();
  await session.refreshChoice();
  assert.equal(shown.length, 1);
  assert.deepEqual(shown[0].devices.map((device) => device.id), [2, 3]);

  // A member leaves: the relay says so, and the list follows.
  emu.state = answer({ devices: [answer().devices[1]] });
  session.onLeave(3);
  await settle();
  assert.equal(shown.length, 2);
  assert.deepEqual(shown[1].devices.map((device) => device.id), [2]);
});

test('choose: the emulator gets the request and the member, and the question is gone', async () => {
  const emu = emulator();
  const session = sessionIn(emu);
  const shown = [];
  session.onChoice = (choice) => shown.push(choice);
  await session.refreshChoice();
  assert.equal(await session.choose(3), true);
  assert.deepEqual(emu.answered, { request: 7, peer: 3 });
  assert.equal(session.choice, null);
  assert.equal(shown.at(-1), null);
  // Nothing waits: a second answer goes nowhere.
  assert.equal(await session.choose(2), false);
});

test('cancelChoice: the emulator is told to cancel', async () => {
  const emu = emulator();
  const session = sessionIn(emu);
  session.onChoice = () => {};
  await session.refreshChoice();
  assert.equal(await session.cancelChoice(), true);
  assert.deepEqual(emu.answered, { request: 7, cancel: true });
  assert.equal(session.choice, null);
});

test('an answer the emulator refuses leaves the question as the emulator has it now', async () => {
  const emu = emulator();
  const session = sessionIn(emu);
  const shown = [];
  session.onChoice = (choice) => shown.push(choice);
  await session.refreshChoice();

  // The member left the emulator's list a moment before the answer.
  emu.state = answer({ devices: [answer().devices[1]] });
  assert.equal(await session.choose(3), false);
  assert.equal(emu.answered, undefined);
  assert.deepEqual(session.choice.devices.map((device) => device.id), [2]);

  // The game gave up meanwhile: another request, or none.
  emu.state = { asks: true, request: 0, devices: [] };
  assert.equal(await session.choose(2), false);
  assert.equal(session.choice, null);
  assert.equal(shown.at(-1), null);
});

test('a page that shows no list answers with the lowest id, as before there was a chooser', async () => {
  const emu = emulator();
  const session = sessionIn(emu);
  await session.refreshChoice();
  await settle();
  assert.deepEqual(emu.answered, { request: 7, peer: 2 });
  assert.equal(session.choice, null);
});

test('a late reading does not bring back a question that was answered', async () => {
  const emu = emulator();
  const session = sessionIn(emu);
  session.onChoice = () => {};
  await session.refreshChoice();
  // A reading that is on its way when the answer goes out, and comes back after it.
  const real = emu.request;
  let release;
  emu.request = (method, target, body) => (method === 'GET'
    ? new Promise((resolve) => { release = () => resolve({ status: 200, ok: true, json: () => answer() }); })
    : real(method, target, body));
  session.request = emu.request;
  const late = session.refreshChoice();
  assert.equal(await session.choose(2), true);
  release();
  await late;
  assert.equal(session.choice, null);
});

// --- the list ---

const pad = (buttons = [], tilt = 0) => ({
  buttons: Array.from({ length: 17 }, (unused, index) => ({ pressed: buttons.includes(index), value: buttons.includes(index) ? 1 : 0 })),
  axes: [0, tilt, 0, 0],
});

test('padActions: up and down by the pad or the left stick, the lower button chooses, the right one cancels', () => {
  assert.deepEqual([...padActions(null)], []);
  assert.deepEqual([...padActions(pad())], []);
  assert.deepEqual([...padActions(pad([12]))], ['up']);
  assert.deepEqual([...padActions(pad([13]))], ['down']);
  assert.deepEqual([...padActions(pad([], -0.9))], ['up']);
  assert.deepEqual([...padActions(pad([], 0.9))], ['down']);
  assert.deepEqual([...padActions(pad([], 0.3))], []);
  assert.deepEqual([...padActions(pad([0]))], ['choose']);
  assert.deepEqual([...padActions(pad([1]))], ['cancel']);
  // A pad that reports a trigger's travel and no press.
  assert.deepEqual([...padActions({ buttons: [{ pressed: false, value: 0.8 }], axes: [] })], ['choose']);
  assert.deepEqual([...padActions({})], []);
});

test('freshActions: only what began since the last look, and nothing at the first', () => {
  const held = padActions(pad([0]));
  // The button that was down for the game when the list came up chooses nothing.
  assert.deepEqual(freshActions(held, null), []);
  assert.deepEqual(freshActions(held, held), []);
  assert.deepEqual(freshActions(padActions(pad([0, 13])), held), ['down']);
  assert.deepEqual(freshActions(padActions(pad([0])), new Set()), ['choose']);
  // Cancel before anything else in the same look.
  assert.deepEqual(freshActions(padActions(pad([0, 1, 12])), new Set()), ['cancel', 'choose', 'up']);
});

test('moveFocus: through the devices and Cancel, around the ends', () => {
  assert.equal(moveFocus(0, 3, 1), 1);
  assert.equal(moveFocus(2, 3, 1), 0);
  assert.equal(moveFocus(0, 3, -1), 2);
  assert.equal(moveFocus(-1, 3, 1), 0);
  assert.equal(moveFocus(-1, 3, -1), 2);
  assert.equal(moveFocus(0, 1, 1), 0);
  assert.equal(moveFocus(0, 0, 1), -1);
});

test('rowsOf: a member whose game waits for a connection is marked', () => {
  assert.deepEqual(rowsOf(null), []);
  assert.deepEqual(rowsOf(readChoice(answer(), peers())), [
    { id: 2, name: 'Bo', note: 'waiting for players' },
    { id: 3, name: 'Cy', note: '' },
  ]);
  assert.ok(GUARD_MS >= 250 && GUARD_MS <= 1000);
});

test('firstStop: the list opens on the first member that waits for players', () => {
  assert.equal(firstStop(null), 0);
  assert.equal(firstStop(readChoice(answer(), peers())), 0);
  // Bo (2) does not wait, Cy (3) does.
  const later = answer();
  later.devices[0].listening = true;
  later.devices[1].listening = false;
  assert.equal(firstStop(readChoice(later, peers())), 1);
  const nobody = answer();
  nobody.devices[1].listening = false;
  assert.equal(firstStop(readChoice(nobody, peers())), 0);
});

test('heldKeyActs: the keys whose repeats must answer nothing', () => {
  for (const key of ['Enter', ' ', 'Escape']) assert.equal(heldKeyActs(key), true);
  for (const key of ['ArrowDown', 'ArrowUp', 'Tab', 'a']) assert.equal(heldKeyActs(key), false);
});

// The page's Input with a made-up gamepad: returns { input, sent, poll, set }.
function inputWithPad() {
  const sent = [];
  const input = new Input((scancode, down) => sent.push([scancode, down]));
  input.setBindings({ keyboard: {}, gamepad: { ok: ['b0'], down: ['b13'] } });
  let state = pad();
  // The page's poll is a timer that sets itself again at another pace once a
  // pad is there (input.js): the timers stay made up until restore(), and
  // poll() runs whatever was last set.
  let poll = null;
  const real = {
    setInterval: globalThis.setInterval, setTimeout: globalThis.setTimeout, clearInterval: globalThis.clearInterval,
    window: globalThis.window, navigator: Object.getOwnPropertyDescriptor(globalThis, 'navigator'),
  };
  globalThis.setInterval = (fn) => { poll = fn; return 1; };
  globalThis.setTimeout = (fn) => { poll = fn; return 1; };
  globalThis.clearInterval = () => {};
  globalThis.window = { addEventListener() {} };
  Object.defineProperty(globalThis, 'navigator', { configurable: true, value: { getGamepads: () => [{ ...state, connected: true }] } });
  input.attachGamepads();
  const restore = () => {
    globalThis.setInterval = real.setInterval;
    globalThis.setTimeout = real.setTimeout;
    globalThis.clearInterval = real.clearInterval;
    globalThis.window = real.window;
    if (real.navigator) Object.defineProperty(globalThis, 'navigator', real.navigator);
    else delete globalThis.navigator;
  };
  return { input, sent, poll: () => poll(), set: (buttons) => { state = pad(buttons); }, restore };
}

test('while a dialog has the gamepads they press nothing in the game, and what answered it does not either', () => {
  const { input, sent, poll, set, restore } = inputWithPad();
  try {
    // In the game: the lower button is OK.
    set([0]);
    poll();
    assert.equal(sent.length, 1);
    assert.equal(sent[0][1], true);

    // The list comes up: the held button is let go in the game, and the pad goes to the list.
    const seen = [];
    input.padSink = (state, index) => seen.push([index, state.buttons[0].pressed, state.buttons[13].pressed]);
    poll();
    assert.deepEqual(sent.map(([, down]) => down), [true, false]);
    set([13]);
    poll();
    set([0]);
    poll();
    assert.deepEqual(seen.slice(-2), [[0, false, true], [0, true, false]]);
    assert.equal(sent.length, 2);

    // The button chose a device and is still down when the list goes: no OK in the game.
    input.padSink = null;
    poll();
    poll();
    assert.equal(sent.length, 2);
    // Another key pressed meanwhile is the game's.
    set([0, 13]);
    poll();
    assert.equal(sent.length, 3);
    // Released and pressed again, the button is the game's OK once more.
    set([]);
    poll();
    set([0]);
    poll();
    assert.deepEqual(sent.slice(3).map(([, down]) => down), [false, true]);
  } finally {
    restore();
  }
});
