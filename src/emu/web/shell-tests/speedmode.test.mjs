// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The speed mode's decision (shell/speedmode.js): when the page hands a
// game's 3D to the graphics card by itself, and what "3D resolution" offers.

import assert from 'node:assert/strict';
import test from 'node:test';

import { SPEED_MODE, enhanceScale, enhanceScales, speedModeFacts, speedModeStart, speedModeStep, speedModeWanted } from '../shell/speedmode.js';
import { LIMITS } from '../shell/diag/speed.js';

const gpu = { webgl: { ok: true, renderer: 'ANGLE (Intel, Mesa Intel(R) UHD Graphics, OpenGL ES 3.2)', software: false } };
const cpu = { webgl: { ok: true, renderer: 'ANGLE (Google, Vulkan 1.3.0 (SwiftShader Device), SwiftShader driver)', software: true } };
const allowed = { engine: 'xforge', beta: true, note: '', speed: true, state: 'ready' };

// What Diagnostics.collect() gives, as far as the decision reads it.
const collected = ({ pace = null, seconds = 30, codes = [] } = {}) => ({
  findings: codes.map((code) => ({ code, level: 'warn' })),
  sections: [{ id: 'session', data: {} }, { id: 'speed', data: { pace, seconds } }],
});

test('the facts come from the game, the browser and the diagnostics', () => {
  assert.deepEqual(speedModeFacts(allowed, gpu, collected({ pace: 'device' })), { allowed: true, software: false, pace: 'device', codes: [] });
  assert.deepEqual(speedModeFacts(allowed, cpu, collected({ pace: 'game', codes: ['cpu-bound'] })), { allowed: true, software: true, pace: 'game', codes: ['cpu-bound'] });
  // The pace counts once nearly the whole half minute was measured: a
  // loading screen is busy for ten seconds too, which is all the diagnostics
  // need for a finding.
  assert.ok(SPEED_MODE.measuredS > LIMITS.measured);
  assert.equal(speedModeFacts(allowed, gpu, collected({ pace: 'device', seconds: SPEED_MODE.measuredS - 1 })).pace, null);
  assert.equal(speedModeFacts(allowed, gpu, collected({ pace: 'device', seconds: SPEED_MODE.measuredS })).pace, 'device');
  // The diagnostics know software rendering too.
  assert.equal(speedModeFacts(allowed, gpu, collected({ codes: ['software-rendering'] })).software, true);
  // Not allowed: no profile, a game the catalogue does not allow it for, an
  // emulator that has not taken the profile or cannot draw.
  assert.equal(speedModeFacts(null, gpu, collected()).allowed, false);
  assert.equal(speedModeFacts({ ...allowed, speed: false }, gpu, collected()).allowed, false);
  for (const state of ['loading', 'failed', 'missing']) assert.equal(speedModeFacts({ ...allowed, state }, gpu, collected()).allowed, false);
  // ... one whose profile does not know this copy of the game, or whose layer cannot draw.
  assert.equal(speedModeFacts({ ...allowed, answer: { active: true, scale: 0 } }, gpu, collected()).allowed, true);
  assert.equal(speedModeFacts({ ...allowed, answer: { active: false, scale: 0 } }, gpu, collected()).allowed, false);
  assert.equal(speedModeFacts({ ...allowed, answer: { active: true, layerFailed: true } }, gpu, collected()).allowed, false);
  // The sections the answer is made from are the ones asked.
  assert.deepEqual(SPEED_MODE.sections, ['speed', 'graphics', 'environment']);
  // Nothing known yet.
  assert.deepEqual(speedModeFacts(allowed, null, null), { allowed: true, software: false, pace: null, codes: [] });
  assert.deepEqual(speedModeFacts(allowed, gpu, { findings: 'no', sections: [{ id: 'speed', data: null }] }), { allowed: true, software: false, pace: null, codes: [] });
});

test('on by itself only for an allowed game, on a graphics card, when the device sets the pace', () => {
  assert.deepEqual(speedModeWanted({ allowed: true, pace: 'device' }), { on: true, why: 'pace' });
  assert.deepEqual(speedModeWanted({ allowed: true, pace: null, codes: ['cpu-bound'] }), { on: true, why: 'pace' });
  assert.deepEqual(speedModeWanted({ allowed: true, pace: 'game', codes: ['device-slow'] }), { on: true, why: 'device-slow' });
  // A slow device is held back too: the test's word still needs no second look.
  assert.deepEqual(speedModeWanted({ allowed: true, pace: 'device', codes: ['cpu-bound', 'device-slow'] }), { on: true, why: 'device-slow' });
  assert.deepEqual(speedModeWanted({ allowed: true, pace: 'game' }), { on: false, why: 'fast-enough' });
  assert.deepEqual(speedModeWanted({ allowed: true, pace: null, codes: ['audio-underruns'] }), { on: false, why: 'fast-enough' });
  // Never on software rendering, however slow the device is.
  assert.deepEqual(speedModeWanted({ allowed: true, software: true, pace: 'device', codes: ['cpu-bound', 'device-slow'] }), { on: false, why: 'software' });
  assert.deepEqual(speedModeWanted({ allowed: false, pace: 'device', codes: ['cpu-bound'] }), { on: false, why: 'not-allowed' });
  assert.deepEqual(speedModeWanted(), { on: false, why: 'not-allowed' });
});

test('it takes several answers in a row, and then it stays on', () => {
  const slow = { allowed: true, software: false, pace: 'device', codes: [] };
  const fast = { ...slow, pace: 'game' };
  let state = speedModeStart();
  assert.equal(state.on, false);
  for (let i = 1; i < SPEED_MODE.checks; i++) {
    state = speedModeStep(state, slow);
    assert.deepEqual(state, { on: false, why: 'pace', seen: i });
  }
  // A look in between that says otherwise starts the count again.
  assert.deepEqual(speedModeStep(state, fast), { on: false, why: 'fast-enough', seen: 0 });
  state = speedModeStep(state, slow);
  assert.deepEqual(state, { on: true, why: 'pace', seen: SPEED_MODE.checks });
  // With the mode on the device keeps up: no reason to switch it off again.
  assert.equal(speedModeStep(state, fast), state);
  assert.equal(speedModeStep(state, { ...slow, software: true }), state);

  // What the device test found does not need a second look.
  assert.deepEqual(speedModeStep(speedModeStart(), { ...fast, codes: ['device-slow'] }), { on: true, why: 'device-slow', seen: 1 });
  // Software rendering never gets there.
  state = speedModeStart();
  for (let i = 0; i < 5; i++) state = speedModeStep(state, { ...slow, software: true });
  assert.deepEqual(state, { on: false, why: 'software', seen: 0 });
});

test('what "3D resolution" offers, and what a choice asks for', () => {
  const plain = enhanceScales(false);
  assert.deepEqual(plain.map((item) => item.id), ['off', '2', '3', '4', 'auto']);
  assert.equal(plain[0].label, 'Off');
  const withSpeed = enhanceScales(true);
  assert.deepEqual(withSpeed.map((item) => item.id), ['off', 'never', 'speed', '2', '3', '4', 'auto']);
  assert.deepEqual(withSpeed.map((item) => item.scale), [0, 0, 1, 2, 3, 4, 'auto']);
  assert.equal(withSpeed[0].label, 'Automatic');
  assert.equal(withSpeed[1].label, 'Off');

  const on = { on: true, why: 'pace', seen: 2 };
  const by = (id) => withSpeed.find((item) => item.id === id);
  // The default follows the page's own decision; every other choice is the visitor's.
  assert.equal(enhanceScale(by('off'), speedModeStart()), 0);
  assert.equal(enhanceScale(by('off'), on), 1);
  assert.equal(enhanceScale(by('off'), null), 0);
  assert.equal(enhanceScale(by('never'), on), 0);
  assert.equal(enhanceScale(by('speed'), speedModeStart()), 1);
  assert.equal(enhanceScale(by('4'), on), 4);
  assert.equal(enhanceScale(by('auto'), on), 'auto');
});
