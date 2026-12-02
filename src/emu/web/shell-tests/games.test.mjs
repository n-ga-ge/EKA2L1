// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The keys of each platform and the control profiles built from catalogue
// entries (shell/games.js): the N-Gage 2.0 phone's game keys A and B.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { NGAGE_KEYS, PHONE_KEYS, PHONE_PROFILE, STANDARD_PROFILE, keysFor, profileFromEntry, standardFor } from '../shell/games.js';
import { KEYS } from '../shell/eka2l1-client.js';

test('the phone has the N-Gage keys and the game keys A and B', () => {
  assert.deepEqual(keysFor('ngage'), NGAGE_KEYS);
  assert.deepEqual(keysFor('ngage2'), PHONE_KEYS);
  assert.deepEqual(PHONE_KEYS.slice(NGAGE_KEYS.length).map((key) => key.id), ['a', 'b']);
  assert.ok(!NGAGE_KEYS.some((key) => key.id === 'a' || key.id === 'b'));
});

test('every key of both platforms has a scan code; A and B are 0xE4 and 0xE5', () => {
  for (const { id } of PHONE_KEYS) assert.equal(typeof KEYS[id], 'number', id);
  assert.equal(KEYS.a, 0xe4);
  assert.equal(KEYS.b, 0xe5);
});

test('the phone layout binds A and B; the N-Gage one does not', () => {
  assert.equal(standardFor('ngage2'), PHONE_PROFILE);
  assert.deepEqual(PHONE_PROFILE.keyboard.a, ['KeyZ']);
  assert.deepEqual(PHONE_PROFILE.keyboard.b, ['KeyX']);
  assert.deepEqual(PHONE_PROFILE.gamepad.a, ['b3']);
  assert.deepEqual(PHONE_PROFILE.gamepad.b, ['b11']);
  assert.equal(STANDARD_PROFILE.keyboard.a, undefined);
  // No gamepad button presses two keys.
  for (const profile of [STANDARD_PROFILE, PHONE_PROFILE]) {
    const buttons = Object.values(profile.gamepad).flat();
    assert.equal(new Set(buttons).size, buttons.length, profile.id);
  }
});

test('an N-Gage 2.0 entry can describe A and B and keeps their standard inputs', () => {
  const profile = profileFromEntry({
    slug: 'some-game', title: 'Some Game', platform: 'ngage2',
    controls: { actions: { up: 'Roll forward', a: 'Jump', b: 'Change form' }, keyboard: { a: ['Space'] } },
  });
  assert.equal(profile.actions.a, 'Jump');
  assert.equal(profile.actions.b, 'Change form');
  assert.deepEqual(profile.keyboard.a, ['Space']);
  assert.deepEqual(profile.keyboard.b, ['KeyX']);
  assert.deepEqual(profile.gamepad.a, ['b3']);
});

test('an N-Gage entry cannot use A and B', () => {
  const profile = profileFromEntry({
    slug: 'old-game', title: 'Old Game',
    controls: { actions: { 5: 'Fire', a: 'Jump' }, keyboard: { a: ['KeyZ'] } },
  });
  assert.equal(profile.actions.a, undefined);
  assert.equal(profile.keyboard.a, undefined);
  assert.deepEqual(profile.gamepad[7], ['b3']);
});
