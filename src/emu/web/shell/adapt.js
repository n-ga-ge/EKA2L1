// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The page adapts to a slow device: what it starts with, and the steps it
// takes while a game runs.
//
// Two things about a device decide how well a game runs, and the page can do
// something about each:
//
//   canvas  the picture. The game draws 176×208 pixels (240×320 on an N-Gage
//           2.0 phone) and the page enlarges that to the screen, by default
//           on a canvas with one pixel for each pixel of the screen. On a
//           graphics card that costs nothing worth naming. Where the browser
//           draws on the processor (software rendering) every canvas pixel is
//           processor time taken from the game, and so it is on a graphics
//           card too weak for the filter the visitor chose. The step: the
//           canvas gets a small whole multiple of the game's size and the
//           browser enlarges it the rest of the way (canvasMultiple() says
//           how small, and what that costs in sharpness).
//   speed   the game's own drawing of its 3D, the heaviest work it gives the
//           emulated phone. The step is the speed mode (speedmode.js): the
//           graphics card draws the 3D at the game's own size. Only for a
//           game the catalogue allows it for, and never on software
//           rendering.
//
// What the measurements behind this say (the site's docs/diagnostics.md,
// "What the page costs on a slow device"): nothing else the page does costs
// a game frames. The filter and the size of the canvas cost nothing on a
// graphics card while the emulated processor is the limit, so a slow
// processor alone changes neither; the page's own thread works a few
// milliseconds a second.
//
// The decision has two sources. Before a game runs: what the browser says of
// itself (support.js: the renderer's name) and a short run of the device
// test (diag/environment.js: quickTest) while the page loads. While it runs:
// what the diagnostics measure (who sets the pace, whether the picture is in
// the way). app.js keeps one watcher for all of it (watchDevice), which asks
// adaptStep() every few seconds and acts on the answer.
//
// The rules, which the tests hold it to (shell-tests/adapt.test.mjs):
//   - only defaults move. The canvas is lowered only while "Resolution" is
//     "Match the display", the speed mode comes on only while "3D
//     resolution" is "Automatic"; what the visitor chose in the Display
//     dialog stays, and the dialog offers a choice that undoes each step;
//   - one step at a time, the cheaper one first: the picture (which with
//     sharp pixels loses nothing) before the speed mode. After a step the
//     diagnostics' half minute has to pass before the next is considered;
//   - a step is taken once and kept for the session. Nothing is stepped back
//     up while a game is played: with the step taken the device may well
//     keep up, which is the point;
//   - on a device that keeps up, nothing happens at all.
//
// Nothing here touches the document: facts in, steps out.

import { SPEED_MODE, speedModeFacts, speedModeStep } from './speedmode.js';

export const ADAPT = {
  // The device test's score below which the device counts as slow before a
  // game has run: slower at the emulator's kind of work than the phone the
  // games were written for (diag/environment.js: GAME_NEEDS).
  slowScore: 0.4,
  // How long the device test runs while the page loads, in milliseconds.
  quickMs: 500,
  // Looks skipped after a step: at one every ten seconds, the half minute the
  // diagnostics measure over.
  restChecks: 3,
  // The share of the time the game must stand still for its picture before
  // the picture counts as what holds it back, on a graphics card (the
  // picture section's WAIT_WARN). Its graphics thread busy a third of the
  // time is no such sign by itself: it has a core of its own (seen with the
  // emulation slowed eight times, where the game waited 1% of the time).
  pictureWaits: 0.25,
  // The speed mode is kept when the game draws at least this share of the
  // frames a second it drew before it: half a minute after the page switched
  // it on, the frames are counted again, and a mode that made the game
  // slower is switched off for good. With the recompiler a game's own
  // drawing is cheap, and Firefox's WebGL draws the 3D slowly enough that
  // the mode can cost more than it saves (Stunt Car Extreme slowed four
  // times: 21 to 28 frames a second with it, 27 to 33 without; in Chrome 48
  // to 53 with it, 36 without).
  keepShare: 0.9,
  // The canvas of the `canvas` step, in multiples of the game's picture, by
  // the filter that enlarges it. See canvasMultiple().
  canvas: { nearest: 1, linear: 2, other: 3 },
};

// The scaling filters that cost next to nothing on a graphics card: the
// emulator's own enlarging, and one blend per pixel.
const PLAIN_FILTERS = ['nearest', 'linear', 'sharp_bilinear'];

const own = (value, key) => (value !== null && typeof value === 'object' && Object.hasOwn(value, key) ? value[key] : undefined);

// What the page knows of the device before a game runs:
//   support  page.support (support.js), or null
//   quick    the device test run while the page loaded ({ score }: its speed
//            as a share of the reference computer's), or null while it has
//            not finished or where it could not run
export function deviceFacts(support, quick) {
  const score = own(quick, 'score');
  const known = Number.isFinite(score) && score > 0;
  return {
    software: own(own(support, 'webgl'), 'software') === true,
    score: known ? score : null,
    slow: known && score < ADAPT.slowScore,
    cores: own(support, 'cores') || 0,
    memoryGB: own(support, 'memoryGB') || 0,
    mobile: own(support, 'mobile') === true,
  };
}

// The session's state, as the page starts with it: `device` (deviceFacts),
// `canvas` ({ on, why, seen }: the picture step, and the looks in a row that
// asked for it) and `rest` (looks still to skip after a step). The speed
// mode's state belongs to the game (page.enhance.auto in app.js) and is
// handed to adaptStep() as `speed`.
//
// On software rendering the picture step is on from the start: the cost is
// certain there, and is paid from the first frame.
export function adaptStart(device) {
  const software = own(device, 'software') === true;
  return { device: device || null, canvas: { on: software, why: software ? 'software' : null, seen: 0 }, rest: 0 };
}

// How many times the game's own size the lowered canvas has, or null when it
// is not to be lowered at all.
//
//   Sharp pixels: 1. The browser enlarges the canvas without blending
//     (image-rendering: pixelated), and sharp pixels enlarged twice are sharp
//     pixels enlarged once: the picture on the screen is the same.
//   Smooth: 2. Blended once by the emulator and once by the browser; a
//     little softer than blended once.
//   Every shader (the pixel-art scalers, FSR, the screen looks): 3. The
//     shader does its work at three times the size, about a fifth of the
//     pixels of a full window, and the browser blends the result up: edges
//     it drew are a little softer, and a look made for the screen's own
//     pixels (scanlines, the LCD grid) is coarser.
//
// `layer` is the size the game's 3D is drawn at by the visitor's choice of
// "3D resolution" (0: by the game; 1: the speed mode; a number; 'auto': the
// size of the canvas). A canvas smaller than that would throw the choice
// away, and one that follows the display is not lowered.
export function canvasMultiple(filter, layer = 0) {
  if (layer === 'auto') return null;
  const base = filter === 'nearest' ? ADAPT.canvas.nearest : filter === 'linear' ? ADAPT.canvas.linear : ADAPT.canvas.other;
  return Math.max(base, Number.isFinite(layer) ? Math.ceil(layer) : 0);
}

// The canvas the picture step asks for, { width, height, multiple }, or null
// when the canvas stays as the visitor's settings make it: the step is off,
// "Resolution" is not "Match the display", or the picture is no larger than
// the step would make it.
//   on          whether the step is taken (adapt.canvas.on)
//   resolution  settings.display.resolution
//   filter      the scaling filter's id
//   screen      the game's picture, { width, height }
//   scale       how many times the picture fits the space it is shown in,
//               counted in the screen's own pixels
//   layer       as in canvasMultiple()
export function loweredSize({ on, resolution, filter, screen, scale, layer = 0 }) {
  if (!on || resolution !== 'auto') return null;
  const multiple = canvasMultiple(filter, layer);
  if (multiple === null || !(scale > multiple)) return null;
  return { width: screen.width * multiple, height: screen.height * multiple, multiple };
}

// What one look is decided from:
//   adapt      the session's state (adaptStart, adaptStep)
//   enhance    page.enhance: the running game's enhancement, or null
//   support    page.support
//   collected  what the diagnostics found (the speed, graphics and
//              environment sections), or null
//   display    { resolution, enhance, filter, layer }: settings.display's
//              resolution, the choice of "3D resolution" as the dialog shows
//              it for this game, the scaling filter's id, and the size the
//              game's 3D is drawn at now by the graphics card (0: it is not;
//              1: the speed mode; a number)
//   lowerable  whether the picture step would make the canvas smaller now
// Resolves to { measured, fps, software, pace, codes, waits, canvasOpen,
// canvasCosts, speedOpen, speed }.
export function adaptFacts({ adapt, enhance, support, collected, display, lowerable }) {
  const device = own(adapt, 'device');
  const plain = PLAIN_FILTERS.includes(own(display, 'filter') || 'nearest');
  const speed = speedModeFacts(enhance, support, collected);
  const sections = own(collected, 'sections');
  const section = Array.isArray(sections) ? sections.find((entry) => own(entry, 'id') === 'speed') : null;
  const picture = Array.isArray(sections) ? sections.find((entry) => own(entry, 'id') === 'graphics') : null;
  const waitShare = own(own(picture, 'data'), 'waitShare');
  return {
    // Long enough a stretch of play for the diagnostics' word on the picture
    // to count (as for the pace: speedmode.js).
    measured: own(own(section, 'data'), 'seconds') >= SPEED_MODE.measuredS,
    // Frames a second the game showed over that stretch.
    fps: Number.isFinite(own(own(own(section, 'data'), 'fps'), 'average')) ? own(own(own(section, 'data'), 'fps'), 'average') : null,
    software: speed.software,
    pace: speed.pace,
    codes: speed.codes,
    // Whether the game stood still for its picture long enough to count.
    waits: Number.isFinite(waitShare) && waitShare >= ADAPT.pictureWaits,
    // A step is open while the setting it moves is on its default.
    canvasOpen: own(display, 'resolution') === 'auto' && lowerable === true && own(own(adapt, 'canvas'), 'on') !== true,
    // Whether the canvas can be what the graphics thread's time goes to.
    // Not while the graphics card draws the game's 3D and the filter is a
    // plain one: the time is then the 3D's, which a smaller canvas does not
    // change (seen with the speed mode on in Firefox, slowed four times).
    canvasCosts: !(plain && own(display, 'layer') >= 1),
    speedOpen: own(enhance, 'speed') === true && own(display, 'enhance') === 'off',
    // What the device test found while the page loaded counts as the finding
    // it would be had the visitor run it from the dialog.
    speed: own(device, 'slow') === true && !speed.codes.includes('device-slow') ? { ...speed, codes: [...speed.codes, 'device-slow'] } : speed,
  };
}

// Should the picture step be taken? { on, why }: 'software' when the
// diagnostics found software rendering that the renderer's name did not give
// away, 'graphics' when they found that the picture holds the game back
// (`graphics-bound`, at under 25 frames a second, and the game standing
// still for its picture a quarter of the time or more: a graphics thread
// that is merely busy has a core of its own on a device with a graphics
// card). Not while the game keeps a pace of its own: a game at
// its cap of 20 frames a second gains nothing from a cheaper picture, however
// much the picture costs. And not while the time is the game's 3D drawn by
// the graphics card (adaptFacts: canvasCosts).
function canvasWanted(facts) {
  if (!facts.canvasOpen) return { on: false, why: null };
  if (facts.software) return { on: true, why: 'software' };
  const ownPace = facts.pace === 'game' || facts.codes.includes('game-limited');
  if (facts.measured && facts.codes.includes('graphics-bound') && facts.waits && !ownPace && facts.canvasCosts !== false) return { on: true, why: 'graphics' };
  return { on: false, why: null };
}

// One look. `state` is the session's state with the running game's speed
// mode state as `speed` (null for a game without one); the result is
// { state, took }: the next state, and what this look did ('canvas',
// 'speed', 'speed-undone' or null). app.js then makes it happen.
//
// The speed mode's state carries, once the page switched it on, `fpsBefore`
// (the frames a second before), and after the check `checked` and
// `fpsAfter`; a mode switched off again by the check has `undone`, and is
// never switched on again in the session.
export function adaptStep(state, facts) {
  const canvas = state.canvas || { on: false, why: null, seen: 0 };
  const speed = state.speed || null;
  if (state.rest > 0) return { state: { ...state, canvas, rest: state.rest - 1 }, took: null };

  // Half a minute after the speed mode came on by itself: did it help?
  if (speed && speed.on && speed.fpsBefore > 0 && !speed.checked && facts.measured && Number.isFinite(facts.fps)) {
    if (facts.fps < ADAPT.keepShare * speed.fpsBefore) {
      return { state: { ...state, canvas, speed: { on: false, why: 'no-gain', seen: 0, undone: true, fpsBefore: speed.fpsBefore, fpsAfter: facts.fps }, rest: 0 }, took: 'speed-undone' };
    }
    return { state: { ...state, canvas, speed: { ...speed, checked: true, fpsAfter: facts.fps } }, took: null };
  }

  // The picture first: it is the cheaper step, and while it is being
  // counted the speed mode waits. A step that is taken is never taken again.
  const want = canvas.on ? { on: false, why: null } : canvasWanted(facts);
  if (want.on) {
    const seen = canvas.seen + 1;
    // Software rendering does not change from one look to the next.
    const on = seen >= (want.why === 'software' ? 1 : SPEED_MODE.checks);
    return {
      state: { ...state, canvas: { on, why: want.why, seen }, speed: speed && !speed.on ? { ...speed, seen: 0 } : speed, rest: on ? ADAPT.restChecks : 0 },
      took: on ? 'canvas' : null,
    };
  }
  const idle = canvas.on ? canvas : { on: false, why: null, seen: 0 };

  // The speed mode: only while "3D resolution" is on its default, not again
  // after it was undone, and from a stretch of play long enough to compare
  // the frames with afterwards.
  if (!speed || speed.on || speed.undone || !facts.speedOpen || !facts.measured || !(facts.fps > 0)) return { state: { ...state, canvas: idle, rest: 0 }, took: null };
  const next = speedModeStep(speed, facts.speed);
  if (!next.on) return { state: { ...state, canvas: idle, speed: next, rest: 0 }, took: null };
  return { state: { ...state, canvas: idle, speed: { ...next, fpsBefore: facts.fps }, rest: ADAPT.restChecks }, took: 'speed' };
}

// What was done, for the dialog and the report: { device, steps }, where
// `steps` lists the steps in effect as { id, why }, in the order above. A
// step that is taken and changes nothing now is not one in effect:
// `canvasInEffect: false` when the visitor chose a resolution or the picture
// is small anyway, `speedInEffect: false` when the visitor chose something
// else than "Automatic" as "3D resolution".
export function adaptSummary(adapt, enhance, { canvasInEffect = true, speedInEffect = true } = {}) {
  const device = own(adapt, 'device');
  const canvas = own(adapt, 'canvas');
  const auto = own(enhance, 'auto');
  const steps = [];
  if (own(canvas, 'on') === true && canvasInEffect) steps.push({ id: 'canvas', why: canvas.why });
  if (own(auto, 'on') === true && speedInEffect) steps.push({ id: 'speed', why: auto.why });
  return { device: device ? { software: device.software, score: device.score, slow: device.slow } : null, steps };
}
