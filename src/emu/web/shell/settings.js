// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Page settings, kept in localStorage: display options, control bindings the
// user changed, the last URLs loaded and the multiplayer name. Everything degrades to defaults when
// storage is unavailable (private windows).

const STORAGE_KEY = 'eka2l1.settings.v1';

const DEFAULTS = {
  display: {
    // 'nearest', 'linear', or the name of an upscale shader.
    filter: 'nearest',
    // 'auto' matches the size the picture is shown at, and is what the page
    // may lower by itself on a slow device (adapt.js; nothing the page chose
    // by itself is ever stored here); 'full' is the same, never lowered;
    // 'fit' the largest whole multiple; a number is that many times the
    // guest's own resolution.
    resolution: 'auto',
    // What fills the space beside the picture on a wide screen: 'none',
    // 'stretch' or 'ambient' (beta).
    fill: 'none',
    // For a game with an enhancement profile: the size its 3D is drawn at
    // (speedmode.js has the list). 'off' leaves it to the game, and for a
    // game that allows the speed mode lets the page switch that on by itself
    // on a device too slow for the game; 'never' leaves it to the game
    // whatever happens; 'speed' is the speed mode: the game's own size, drawn
    // by the graphics card. A number is that many times the guest's own
    // resolution, 'auto' the size the picture is shown at (beta).
    enhance: 'off',
    // How textures are sampled there: 'nearest' or 'linear'.
    enhanceFilter: 'nearest',
    // How the game's flat picture (menus, text, logos, what it draws over
    // its 3D) is enlarged with it: 'scaler', 'smooth' or 'sharp'.
    enhanceFlat: 'scaler',
  },
  // 'auto' picks the running game's profile when there is one.
  profile: 'auto',
  // profile id -> { keyboard: {...}, gamepad: {...} }: full replacements of
  // the profile's tables, written the first time the user edits a binding.
  bindings: {},
  urls: { fw: '', game: '' },
  // The name the other players of a multiplayer room see.
  multiplayer: { name: 'Player' },
  // Whether the performance overlay (diag/hud.js) is shown over the game.
  overlay: false,
};

function load() {
  try {
    const stored = JSON.parse(localStorage.getItem(STORAGE_KEY) || '{}');
    return {
      ...DEFAULTS,
      ...stored,
      display: { ...DEFAULTS.display, ...(stored.display || {}) },
      urls: { ...DEFAULTS.urls, ...(stored.urls || {}) },
      multiplayer: { ...DEFAULTS.multiplayer, ...(stored.multiplayer || {}) },
      bindings: stored.bindings || {},
    };
  } catch {
    return structuredClone(DEFAULTS);
  }
}

export const settings = load();

export function saveSettings() {
  try {
    localStorage.setItem(STORAGE_KEY, JSON.stringify(settings));
  } catch { /* storage disabled */ }
}
