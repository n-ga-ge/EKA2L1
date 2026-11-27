// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The speed mode: a game's 3D drawn by the graphics card at the game's own
// resolution, so that the emulated phone need not draw it.
//
// A 3D game for the N-Gage draws its picture itself, pixel by pixel, and that
// drawing is the hottest code it has: on a device too slow for the game it is
// what the device cannot keep up with. For a game with an enhancement profile
// (the fork's src/emu/enhance) the emulator can catch the triangles and draw
// them with the graphics card, and make the game skip its own drawing. At a
// larger size that is the "3D resolution" setting; at the game's own size it
// only saves the work, and the picture stays what it was.
//
// This module decides when the page switches that on by itself. It decides
// nothing else and touches nothing. It is one of the two steps the page
// takes for a slow device: adapt.js asks it, in its turn, with what the
// diagnostics know, and app.js acts on the answer (lookAtDevice,
// applyEnhance).
//
// It is on by itself only when all of this holds:
//   - the catalogue allows it for the game ("enhance": { "speed": true }:
//     someone saw the picture right that way and measured the gain);
//   - the visitor left "3D resolution" on its default;
//   - the picture is drawn by a graphics card. On software rendering the
//     triangles would be drawn by the same processor that is too slow;
//   - the device sets the game's pace: the diagnostics' speed section says so
//     for a stretch long enough to count, or has the finding `cpu-bound`, or
//     the device test found `device-slow` (the visitor's own run of it, or
//     the short one of the page's start: adapt.js);
//   - the emulator knows this copy of the game and its layer can draw.
// Once on it stays on for the session: with the mode on the device may well
// keep up, which is the point, and is no reason to switch it off again.

// How often app.js asks, how many times in a row the answer must be yes, how
// long a stretch of play the speed section must have measured for its word on
// the pace to count, and the diagnostics' sections the answer is made from.
// The diagnostics measure over the last half minute. A loading screen keeps
// the processor busy too, and the diagnostics make findings from ten seconds
// on: so the pace only counts once nearly the whole half minute was measured,
// and twice, ten seconds apart. That is 35 seconds or more in which the
// device set the pace.
export const SPEED_MODE = { checkMs: 10000, checks: 2, measuredS: 25, sections: ['speed', 'graphics', 'environment'] };

const own = (value, key) => (value !== null && typeof value === 'object' && Object.hasOwn(value, key) ? value[key] : undefined);

// What the decision is made from, out of what the page knows:
//   enhance    page.enhance (app.js): the running game's enhancement, or null
//   support    page.support (support.js): what the browser can do
//   collected  what the diagnostics found (Diagnostics.collect()), or null
// Resolves to { allowed, software, pace, codes }.
export function speedModeFacts(enhance, support, collected) {
  const findings = own(collected, 'findings');
  const codes = Array.isArray(findings) ? findings.map((finding) => own(finding, 'code')).filter((code) => typeof code === 'string') : [];
  const sections = own(collected, 'sections');
  const speed = Array.isArray(sections) ? sections.find((section) => own(section, 'id') === 'speed') : null;
  const data = own(speed, 'data');
  const pace = own(data, 'seconds') >= SPEED_MODE.measuredS ? own(data, 'pace') : null;
  const answer = own(enhance, 'answer');
  return {
    // The emulator must have taken the profile, know this copy of the game
    // (`active`, once the game's code is loaded) and be able to draw.
    allowed: own(enhance, 'speed') === true && own(enhance, 'state') === 'ready'
      && own(answer, 'active') !== false && own(answer, 'layerFailed') !== true,
    software: own(own(support, 'webgl'), 'software') === true || codes.includes('software-rendering'),
    pace: pace === 'device' || pace === 'game' ? pace : null,
    codes,
  };
}

// Should the speed mode be on without the visitor having asked for it?
// { on, why }, where `why` is one of
//   'not-allowed'  the game is not one the catalogue allows it for
//   'software'     no graphics card draws the picture
//   'pace'         on: the device sets the game's pace
//   'device-slow'  on: the device test found the device slow
//   'fast-enough'  neither
export function speedModeWanted({ allowed = false, software = false, pace = null, codes = [] } = {}) {
  if (!allowed) return { on: false, why: 'not-allowed' };
  if (software) return { on: false, why: 'software' };
  // The device test's word first: it needs no second look (speedModeStep),
  // whatever the pace says beside it.
  if (codes.includes('device-slow')) return { on: true, why: 'device-slow' };
  if (pace === 'device' || codes.includes('cpu-bound')) return { on: true, why: 'pace' };
  return { on: false, why: 'fast-enough' };
}

// The decision over time. `state` is the answer so far, { on, why, seen }
// (start with speedModeStart()); the result is the next one. It switches on
// after SPEED_MODE.checks answers in a row that say so, and then stays on.
export function speedModeStep(state, facts) {
  if (state && state.on) return state;
  const now = speedModeWanted(facts);
  if (!now.on) return { on: false, why: now.why, seen: 0 };
  const seen = ((state && state.seen) || 0) + 1;
  // What the device test found does not change from one look to the next.
  const enough = now.why === 'device-slow' ? 1 : SPEED_MODE.checks;
  return { on: seen >= enough, why: now.why, seen };
}

export const speedModeStart = () => ({ on: false, why: 'fast-enough', seen: 0 });

// What "3D resolution" offers and what each choice asks of the emulator.
// `scale` is what PATCH /v1/enhance takes (0: off; 1: the speed mode).
//   off     the default: off, and for a game that allows the speed mode the
//           page may switch that on by itself ("Automatic")
//   never   off, whatever the device does
//   speed   the speed mode, chosen by the visitor
//   2, 3, 4, auto   the 3D drawn larger
// A game that does not allow the speed mode is offered neither `never` nor
// `speed`; a visitor who chose one of them for another game gets `off` there.
export function enhanceScales(allowsSpeed) {
  const larger = [
    ...[2, 3, 4].map((n) => ({ id: String(n), scale: n, label: `${n}×` })),
    { id: 'auto', scale: 'auto', label: 'Match the display' },
  ];
  if (!allowsSpeed) return [{ id: 'off', scale: 0, label: 'Off' }, ...larger];
  return [
    { id: 'off', scale: 0, label: 'Automatic' },
    { id: 'never', scale: 0, label: 'Off' },
    { id: 'speed', scale: 1, label: 'Game\'s own size, by the graphics card (faster)' },
    ...larger,
  ];
}

// The scale to ask the emulator for: the visitor's choice (an item of
// enhanceScales), or the speed mode when the choice is the default and the
// page switched it on by itself (`auto`: a speedModeStep state, or null).
export function enhanceScale(choice, auto) {
  if (choice.id === 'off' && auto && auto.on) return 1;
  return choice.scale;
}
