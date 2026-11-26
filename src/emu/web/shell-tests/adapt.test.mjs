// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// How the page adapts to a slow device (shell/adapt.js): what it starts
// with, the steps it takes while a game runs, and that it leaves a fast
// device and a visitor's own choice alone.

import assert from 'node:assert/strict';
import test from 'node:test';

import { ADAPT, adaptFacts, adaptStart, adaptStep, adaptSummary, canvasMultiple, deviceFacts, loweredSize } from '../shell/adapt.js';
import { GAME_NEEDS } from '../shell/diag/environment.js';
import { SPEED_MODE, speedModeStart } from '../shell/speedmode.js';

const gpu = { webgl: { ok: true, renderer: 'ANGLE (Intel, Mesa Intel(R) UHD Graphics, OpenGL ES 3.2)', software: false }, cores: 16, memoryGB: 8, mobile: false };
const cpu = { webgl: { ok: true, renderer: 'ANGLE (Google, Vulkan 1.3.0 (SwiftShader Device), SwiftShader driver)', software: true }, cores: 4, memoryGB: 4, mobile: false };
const display = { filter: 'nearest', resolution: 'auto', enhance: 'off' };
const screen = { width: 176, height: 208 };
const allowed = { engine: 'xforge', speed: true, state: 'ready', answer: { active: true, scale: 0 } };

// What Diagnostics.collect() gives, as far as the decision reads it.
// `waitShare` is the picture section's: how long the game stood still for
// its picture, which counts with graphics-bound.
const collected = ({ pace = null, seconds = 30, fps = 20, codes = [], waitShare = codes.includes('graphics-bound') ? 0.4 : 0.02 } = {}) => ({
  findings: codes.map((code) => ({ code, level: 'warn' })),
  sections: [{ id: 'speed', data: { pace, seconds, fps: { average: fps } } }, { id: 'graphics', data: { waitShare } }],
});

// The looks app.js takes, one after the other, with the same facts.
function looks(state, facts, count) {
  const took = [];
  let now = state;
  for (let i = 0; i < count; i++) {
    const step = adaptStep(now, facts);
    now = step.state;
    took.push(step.took);
  }
  return { state: now, took };
}

test('what the page knows of the device before a game runs', () => {
  assert.deepEqual(deviceFacts(gpu, null), { software: false, score: null, slow: false, cores: 16, memoryGB: 8, mobile: false });
  assert.deepEqual(deviceFacts(cpu, { score: 0.9 }), { software: true, score: 0.9, slow: false, cores: 4, memoryGB: 4, mobile: false });
  // Slow is slower than the phone the games were written for, as the device test puts it.
  assert.equal(ADAPT.slowScore, GAME_NEEDS);
  assert.equal(deviceFacts(gpu, { score: ADAPT.slowScore - 0.01 }).slow, true);
  assert.equal(deviceFacts(gpu, { score: ADAPT.slowScore }).slow, false);
  // A test that did not run, or a browser that says nothing, is no slow device.
  assert.deepEqual(deviceFacts(null, { score: null }), { software: false, score: null, slow: false, cores: 0, memoryGB: 0, mobile: false });
  assert.equal(deviceFacts(gpu, { score: 'fast' }).slow, false);
  assert.equal(deviceFacts(gpu, { score: 0 }).slow, false);
});

test('a fast device starts as it always did, and nothing is ever taken from it', () => {
  const start = adaptStart(deviceFacts(gpu, { score: 1 }));
  assert.equal(start.canvas.on, false);
  assert.deepEqual(adaptSummary(start, null).steps, []);
  // The game keeps its own pace: looked at for five minutes, no step.
  const fast = adaptFacts({ adapt: start, enhance: allowed, support: gpu, collected: collected({ pace: 'game', codes: ['game-limited'] }), display, lowerable: true });
  const after = looks({ ...start, speed: speedModeStart() }, fast, 30);
  assert.deepEqual(after.took.filter(Boolean), []);
  assert.equal(after.state.canvas.on, false);
  assert.equal(after.state.speed.on, false);
  // Nothing measured yet, or a diagnostics that says nothing.
  const blank = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: null, display, lowerable: true });
  assert.deepEqual(looks(start, blank, 5).took.filter(Boolean), []);
});

test('software rendering starts with the smaller picture, and never gets the speed mode', () => {
  const start = adaptStart(deviceFacts(cpu, { score: 1 }));
  assert.deepEqual(start.canvas, { on: true, why: 'software', seen: 0 });
  const slow = adaptFacts({ adapt: start, enhance: allowed, support: cpu, collected: collected({ pace: 'device', codes: ['cpu-bound', 'graphics-bound'] }), display, lowerable: true });
  const after = looks({ ...start, speed: speedModeStart() }, slow, 10);
  assert.deepEqual(after.took.filter(Boolean), []);
  assert.equal(after.state.speed.on, false);
  assert.equal(after.state.speed.why, 'software');
  // A renderer whose name did not give it away, found out by the diagnostics: one look is enough.
  const late = adaptStart(deviceFacts(gpu, null));
  const found = adaptFacts({ adapt: late, enhance: null, support: gpu, collected: collected({ codes: ['software-rendering'] }), display, lowerable: true });
  const step = adaptStep(late, found);
  assert.equal(step.took, 'canvas');
  assert.deepEqual(step.state.canvas, { on: true, why: 'software', seen: 1 });
});

test('a slow device with a graphics card: the speed mode at the first look, the picture left alone', () => {
  const start = adaptStart(deviceFacts(gpu, { score: 0.2 }));
  assert.equal(start.canvas.on, false);
  // The device test's word counts as the finding it would be in the dialog.
  // It needs half a minute of play measured, so that the frames can be compared afterwards.
  const early = adaptFacts({ adapt: start, enhance: allowed, support: gpu, collected: collected({ pace: null, seconds: 5 }), display, lowerable: true });
  assert.equal(early.speed.codes.includes('device-slow'), true);
  assert.equal(adaptStep({ ...start, speed: speedModeStart() }, early).took, null);
  const facts = adaptFacts({ adapt: start, enhance: allowed, support: gpu, collected: collected({ pace: null, fps: 12 }), display, lowerable: true });
  const step = adaptStep({ ...start, speed: speedModeStart() }, facts);
  assert.equal(step.took, 'speed');
  assert.deepEqual(step.state.speed, { on: true, why: 'device-slow', seen: 1, fpsBefore: 12 });
  assert.equal(step.state.canvas.on, false);
  // The same when the diagnostics already see the game held back.
  const held = adaptFacts({ adapt: start, enhance: allowed, support: gpu, collected: collected({ pace: 'device', codes: ['cpu-bound'] }), display, lowerable: true });
  assert.deepEqual(adaptStep({ ...start, speed: speedModeStart() }, held).state.speed, { on: true, why: 'device-slow', seen: 1, fpsBefore: 20 });
  // A game that does not allow the speed mode has nothing to take.
  const plain = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: collected({ pace: 'device', codes: ['cpu-bound'] }), display, lowerable: true });
  assert.deepEqual(looks(start, plain, 10).took.filter(Boolean), []);
});

test('while it runs: the picture first when the picture is in the way, one step at a time, each once', () => {
  const start = { ...adaptStart(deviceFacts(gpu, { score: 0.8 })), speed: speedModeStart() };
  const both = adaptFacts({ adapt: start, enhance: allowed, support: gpu, collected: collected({ pace: 'device', codes: ['cpu-bound', 'graphics-bound'] }), display: { ...display, filter: 'fsr_sharp' }, lowerable: true });
  // It takes several looks in a row, as the speed mode does.
  let step = adaptStep(start, both);
  for (let i = 1; i < SPEED_MODE.checks; i++) {
    assert.equal(step.took, null);
    assert.deepEqual(step.state.canvas, { on: false, why: 'graphics', seen: i });
    // The speed mode waits its turn: nothing was counted for it.
    assert.equal(step.state.speed.seen, 0);
    step = adaptStep(step.state, both);
  }
  assert.equal(step.took, 'canvas');
  assert.deepEqual(step.state.canvas, { on: true, why: 'graphics', seen: SPEED_MODE.checks });
  // Then the diagnostics' half minute has to pass before anything else is
  // decided: what they measured is from before the step.
  const rest = looks(step.state, both, ADAPT.restChecks);
  assert.deepEqual(rest.took, Array(ADAPT.restChecks).fill(null));
  assert.equal(rest.state.speed.seen, 0);
  // Still held back, by the processor now: the speed mode follows.
  const still = adaptFacts({ adapt: rest.state, enhance: allowed, support: gpu, collected: collected({ pace: 'device', codes: ['cpu-bound'] }), display: { ...display, filter: 'fsr_sharp' }, lowerable: true });
  const next = looks(rest.state, still, SPEED_MODE.checks);
  assert.deepEqual(next.took.filter(Boolean), ['speed']);
  assert.equal(next.state.speed.on, true);
  // Both are kept for the session: a device that keeps up now gets nothing back, and nothing more.
  const fine = adaptFacts({ adapt: next.state, enhance: allowed, support: gpu, collected: collected({ pace: 'game', codes: ['game-limited'] }), display, lowerable: true });
  const later = looks(next.state, fine, 20);
  assert.deepEqual(later.took.filter(Boolean), []);
  assert.equal(later.state.canvas.on, true);
  assert.equal(later.state.speed.on, true);
  const worse = looks(next.state, both, 20);
  assert.deepEqual(worse.took.filter(Boolean), []);
});

test('a speed mode that made the game slower is switched off again, once and for good', () => {
  const start = { ...adaptStart(deviceFacts(gpu, { score: 0.2 })), speed: speedModeStart() };
  const at = (fps) => adaptFacts({ adapt: start, enhance: allowed, support: gpu, collected: collected({ pace: 'device', codes: ['cpu-bound'], fps }), display, lowerable: true });
  const on = adaptStep(start, at(30));
  assert.equal(on.took, 'speed');
  // Half a minute of rest, then the frames are counted again.
  const rested = looks(on.state, at(24), ADAPT.restChecks);
  assert.deepEqual(rested.took, Array(ADAPT.restChecks).fill(null));
  assert.equal(rested.state.speed.on, true);
  // 24 is less than nine tenths of 30: off, and never on again.
  const undone = adaptStep(rested.state, at(24));
  assert.equal(undone.took, 'speed-undone');
  assert.deepEqual(undone.state.speed, { on: false, why: 'no-gain', seen: 0, undone: true, fpsBefore: 30, fpsAfter: 24 });
  assert.deepEqual(looks(undone.state, at(5), 20).took.filter(Boolean), []);
  // A mode that kept the frames (or gained some) stays, and is not looked at again.
  const kept = adaptStep(rested.state, at(28));
  assert.equal(kept.took, null);
  assert.deepEqual(kept.state.speed, { on: true, why: 'device-slow', seen: 1, fpsBefore: 30, checked: true, fpsAfter: 28 });
  assert.deepEqual(looks(kept.state, at(10), 20).took.filter(Boolean), []);
  assert.equal(looks(kept.state, at(10), 20).state.speed.on, true);
  // A stretch too short to count leaves the check for the next look.
  const short = adaptFacts({ adapt: start, enhance: allowed, support: gpu, collected: collected({ pace: 'device', codes: ['cpu-bound'], fps: 5, seconds: 10 }), display, lowerable: true });
  assert.equal(adaptStep(rested.state, short).state.speed.checked, undefined);
});

test('a look in between that says otherwise starts the count again', () => {
  const start = adaptStart(deviceFacts(gpu, null));
  const bound = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: collected({ pace: 'device', codes: ['graphics-bound'] }), display, lowerable: true });
  const free = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: collected({ pace: 'device', codes: [] }), display, lowerable: true });
  let state = adaptStep(start, bound).state;
  assert.equal(state.canvas.seen, 1);
  state = adaptStep(state, free).state;
  assert.equal(state.canvas.seen, 0);
  assert.equal(state.canvas.on, false);
  // A game that keeps its own pace gains nothing from a cheaper picture,
  // however much the picture costs: Shadowkey draws 20 frames a second and no more.
  for (const said of [collected({ pace: 'game', codes: ['graphics-bound'] }), collected({ pace: null, codes: ['graphics-bound', 'game-limited'] })]) {
    const capped = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: said, display, lowerable: true });
    assert.deepEqual(looks(start, capped, 10).took.filter(Boolean), []);
  }
  // Who sets the pace is not always clear while the game waits for its picture: that counts.
  const unclear = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: collected({ pace: null, codes: ['graphics-bound'] }), display, lowerable: true });
  assert.deepEqual(looks(start, unclear, 10).took.filter(Boolean), ['canvas']);
  // The graphics card draws the game's 3D (the speed mode) and the filter is
  // a plain one: the graphics thread's time is the 3D, and a smaller canvas
  // would change nothing. With a shader chosen the canvas is what costs.
  const bound3d = (filter, layer) => adaptFacts({ adapt: start, enhance: null, support: gpu, collected: collected({ pace: 'device', codes: ['graphics-bound'] }),
    display: { ...display, filter, layer }, lowerable: true });
  assert.equal(bound3d('nearest', 1).canvasCosts, false);
  assert.deepEqual(looks(start, bound3d('nearest', 1), 10).took.filter(Boolean), []);
  assert.deepEqual(looks(start, bound3d('sharp_bilinear', 2), 10).took.filter(Boolean), []);
  assert.deepEqual(looks(start, bound3d('fsr_sharp', 1), 10).took.filter(Boolean), ['canvas']);
  assert.deepEqual(looks(start, bound3d('nearest', 0), 10).took.filter(Boolean), ['canvas']);
  // The graphics thread busy, the game hardly waiting for it: it has a core
  // of its own, and a smaller canvas would gain nothing (the emulation
  // slowed eight times on the reference laptop: busy 31%, waiting 1%).
  const busyOnly = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: collected({ pace: 'device', codes: ['graphics-bound'], waitShare: 0.01 }), display, lowerable: true });
  assert.equal(busyOnly.waits, false);
  assert.deepEqual(looks(start, busyOnly, 10).took.filter(Boolean), []);
  const noPicture = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: { findings: [{ code: 'graphics-bound' }], sections: [{ id: 'speed', data: { pace: 'device', seconds: 30 } }] }, display, lowerable: true });
  assert.deepEqual(looks(start, noPicture, 10).took.filter(Boolean), []);
  // A stretch too short to count is no look at all.
  const short = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: collected({ pace: 'device', seconds: SPEED_MODE.measuredS - 1, codes: ['graphics-bound'] }), display, lowerable: true });
  assert.equal(short.measured, false);
  assert.equal(adaptStep(adaptStep(start, short).state, short).took, null);
});

test('the visitor\'s own choice is never overridden', () => {
  const start = { ...adaptStart(deviceFacts(gpu, null)), speed: speedModeStart() };
  const said = collected({ pace: 'device', codes: ['cpu-bound', 'graphics-bound'] });
  // A resolution chosen by hand, or "always in full": the picture stays.
  for (const resolution of ['full', 'fit', '1', '4']) {
    const facts = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: said, display: { ...display, resolution }, lowerable: true });
    assert.equal(facts.canvasOpen, false, resolution);
    assert.deepEqual(looks(start, facts, 10).took.filter(Boolean), [], resolution);
  }
  // Nothing to gain: the picture is as small as the step would make it.
  const small = adaptFacts({ adapt: start, enhance: null, support: gpu, collected: said, display, lowerable: false });
  assert.equal(small.canvasOpen, false);
  // "3D resolution" chosen by hand: no speed mode by itself, the picture step still.
  for (const enhance of ['never', 'speed', '2', 'auto']) {
    const facts = adaptFacts({ adapt: start, enhance: allowed, support: gpu, collected: said, display: { ...display, enhance }, lowerable: true });
    assert.equal(facts.speedOpen, false, enhance);
    const after = looks(start, facts, 10);
    assert.deepEqual(after.took.filter(Boolean), ['canvas'], enhance);
    assert.equal(after.state.speed.on, false, enhance);
  }
  // On software rendering the same holds from the start: the step is on,
  // and whether it changes the picture is the visitor's choice (loweredSize).
  assert.equal(loweredSize({ on: true, resolution: 'full', filter: 'nearest', screen, scale: 6.6 }), null);
  assert.equal(loweredSize({ on: true, resolution: '4', filter: 'nearest', screen, scale: 6.6 }), null);
});

test('how far the picture is lowered, by the filter that enlarges it', () => {
  // Sharp pixels enlarged by the browser are the same picture: the game's own size does.
  assert.equal(canvasMultiple('nearest', 0), 1);
  assert.equal(canvasMultiple('linear', 0), ADAPT.canvas.linear);
  assert.equal(canvasMultiple('xbrz_freescale', 0), ADAPT.canvas.other);
  assert.equal(canvasMultiple('fsr_sharp', 0), ADAPT.canvas.other);
  assert.ok(ADAPT.canvas.linear > 1 && ADAPT.canvas.other >= ADAPT.canvas.linear);
  // The game's 3D drawn larger by the visitor's choice needs a canvas that shows it.
  assert.equal(canvasMultiple('nearest', 1), 1);
  assert.equal(canvasMultiple('nearest', 4), 4);
  assert.equal(canvasMultiple('linear', 3), 3);
  assert.equal(canvasMultiple('nearest', 'auto'), null);

  assert.deepEqual(loweredSize({ on: true, resolution: 'auto', filter: 'nearest', screen, scale: 6.63 }), { width: 176, height: 208, multiple: 1 });
  assert.deepEqual(loweredSize({ on: true, resolution: 'auto', filter: 'fsr', screen, scale: 6.63 }), { width: 176 * ADAPT.canvas.other, height: 208 * ADAPT.canvas.other, multiple: ADAPT.canvas.other });
  assert.deepEqual(loweredSize({ on: true, resolution: 'auto', filter: 'nearest', screen: { width: 240, height: 320 }, scale: 2.5 }), { width: 240, height: 320, multiple: 1 });
  // Not lowered: the step is off, the picture is no larger than the step
  // would make it, or the 3D follows the display.
  assert.equal(loweredSize({ on: false, resolution: 'auto', filter: 'nearest', screen, scale: 6.63 }), null);
  assert.equal(loweredSize({ on: true, resolution: 'auto', filter: 'nearest', screen, scale: 1 }), null);
  assert.equal(loweredSize({ on: true, resolution: 'auto', filter: 'nearest', screen, scale: 0.8 }), null);
  assert.equal(loweredSize({ on: true, resolution: 'auto', filter: 'fsr', screen, scale: ADAPT.canvas.other }), null);
  assert.equal(loweredSize({ on: true, resolution: 'auto', filter: 'nearest', screen, scale: 6.63, layer: 'auto' }), null);
  assert.deepEqual(loweredSize({ on: true, resolution: 'auto', filter: 'nearest', screen, scale: 6.63, layer: 2 }), { width: 352, height: 416, multiple: 2 });
});

test('what was done is said, for the dialog and the report', () => {
  const start = adaptStart(deviceFacts(cpu, { score: 0.3 }));
  assert.deepEqual(adaptSummary(start, null), { device: { software: true, score: 0.3, slow: true }, steps: [{ id: 'canvas', why: 'software' }] });
  const on = { on: true, why: 'pace', seen: 2 };
  assert.deepEqual(adaptSummary({ ...adaptStart(deviceFacts(gpu, null)), canvas: { on: true, why: 'graphics', seen: 2 } }, { auto: on }).steps,
    [{ id: 'canvas', why: 'graphics' }, { id: 'speed', why: 'pace' }]);
  assert.deepEqual(adaptSummary(adaptStart(deviceFacts(gpu, null)), { auto: speedModeStart() }).steps, []);
  // A step taken and then undone by the visitor's choice is not a step in effect.
  assert.deepEqual(adaptSummary(start, null, { canvasInEffect: false }).steps, []);
  assert.deepEqual(adaptSummary(start, { auto: on }, { speedInEffect: false }).steps, [{ id: 'canvas', why: 'software' }]);
  assert.deepEqual(adaptSummary(start, { auto: on }, { canvasInEffect: false, speedInEffect: false }).steps, []);
  assert.deepEqual(adaptSummary(null, null), { device: null, steps: [] });
});
