// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Input for the EKA2L1 web page: keyboard, on-screen touch controls and
// gamepads all feed one key state, so a key held by two sources at once is
// only released when both let go. Which host input presses which N-Gage key
// comes from a bindings table (see games.js) that can be replaced at any time.

import { KEYS } from './eka2l1-client.js';

const STICK_THRESHOLD = 0.5;
const PAD_POLL_MS = 8;
// While no gamepad is connected: a browser shows a pad only once one of its
// buttons is pressed, and not every one says so with an event, so the page
// still looks, only seldom (a quarter of a second to the first press).
const PAD_IDLE_POLL_MS = 250;

// Keeps a touch bound to the control it started on. Capture can be refused
// (the pointer may already be gone), which only costs the binding.
function capture(element, pointerId) {
  try { element.setPointerCapture(pointerId); } catch { /* not capturable */ }
}

// Is this gamepad input ("b3", "a0-", "a2+") active on the pad?
function padInputActive(pad, input) {
  if (input[0] === 'b') {
    const button = pad.buttons[Number(input.slice(1))];
    return Boolean(button && (button.pressed || button.value > 0.5));
  }
  const value = pad.axes[Number(input.slice(1, -1))] || 0;
  return input.endsWith('-') ? value < -STICK_THRESHOLD : value > STICK_THRESHOLD;
}

export class Input {
  // `send(scancode, down)` delivers a key transition to the emulator.
  constructor(send) {
    this.send = send;
    this.holders = new Map(); // scancode -> Set of source ids
    this.keyboard = new Map(); // KeyboardEvent.code -> [N-Gage key ids]
    this.gamepad = []; // [{ input, key }]
    this.padHeld = new Map(); // gamepad index -> Set of N-Gage key ids
    this.padCount = 0;
    this.onGamepadChange = null;
    this.capturing = null; // { kind, resolve } while a binding is being recorded
    // While set, a dialog of the page has the gamepads: each connected pad is
    // handed to padSink(pad, index) at every poll and presses nothing in the
    // game. What is still down when the dialog lets go was pressed for the
    // dialog: it presses nothing in the game either, until it is released.
    this.padSink = null;
    this.padSunk = new Set(); // gamepad indices the sink had at the last poll
    this.padSpent = new Map(); // gamepad index -> Set of inputs still down from the sink's time
    this.sent = 0;
  }

  // bindings: { keyboard: { ngageKey: [codes] }, gamepad: { ngageKey: [inputs] } }
  setBindings(bindings) {
    this.releaseAll();
    this.keyboard = new Map();
    for (const [key, codes] of Object.entries(bindings.keyboard || {})) {
      for (const code of codes) {
        if (!this.keyboard.has(code)) this.keyboard.set(code, []);
        this.keyboard.get(code).push(key);
      }
    }
    this.gamepad = [];
    for (const [key, inputs] of Object.entries(bindings.gamepad || {})) {
      for (const input of inputs) this.gamepad.push({ input, key });
    }
    this.padHeld = new Map();
    this.lockKeyboard();
  }

  // In fullscreen the browser keeps some keys for itself: Escape leaves
  // fullscreen, and others are its shortcuts. Where the Keyboard Lock API
  // exists (Chromium) the keys bound to the game are claimed from it, so they
  // reach the game; leaving fullscreen then takes a long press of Escape, or
  // the menu. Elsewhere (Firefox, Safari) Escape still leaves fullscreen. Call
  // again whenever the bindings or the fullscreen state change: each lock
  // replaces the one before.
  lockKeyboard() {
    const keyboard = navigator.keyboard;
    if (!keyboard || typeof keyboard.lock !== 'function') return;
    if (document.fullscreenElement && this.keyboard.size) {
      keyboard.lock([...this.keyboard.keys()]).catch(() => { /* not allowed here, e.g. in a frame */ });
    } else {
      keyboard.unlock();
    }
  }

  press(source, key) {
    const scancode = KEYS[key];
    if (scancode === undefined) return;
    let sources = this.holders.get(scancode);
    if (!sources) {
      sources = new Set();
      this.holders.set(scancode, sources);
    }
    const first = sources.size === 0;
    sources.add(source);
    if (first) {
      this.sent++;
      this.send(scancode, true);
    }
  }

  release(source, key) {
    const scancode = KEYS[key];
    const sources = this.holders.get(scancode);
    if (!sources || !sources.delete(source)) return;
    if (sources.size === 0) {
      this.sent++;
      this.send(scancode, false);
    }
  }

  // Sends a press for every key held now. The page drops presses while the
  // game is paused or starting again, but the key stays held here: once the
  // game runs, a direction held all along must be down for it too.
  resendHeld() {
    for (const [scancode, sources] of this.holders) {
      if (sources.size) this.send(scancode, true);
    }
  }

  releaseAll() {
    for (const [scancode, sources] of this.holders) {
      if (sources.size) this.send(scancode, false);
      sources.clear();
    }
    this.padHeld = new Map();
  }

  // Resolves with the next keyboard code ('keyboard') or gamepad input
  // ('gamepad') the user produces, or null if cancelled with Escape or by
  // calling cancelCapture(). Nothing reaches the emulator meanwhile.
  captureNext(kind) {
    this.cancelCapture();
    this.releaseAll();
    return new Promise((resolve) => { this.capturing = { kind, resolve, baseline: null }; });
  }

  cancelCapture() {
    if (this.capturing) {
      const { resolve } = this.capturing;
      this.capturing = null;
      resolve(null);
    }
  }

  // --- keyboard -----------------------------------------------------------

  attachKeyboard(target = window) {
    const onKey = (down) => (event) => {
      if (this.capturing) {
        if (!down) return;
        event.preventDefault();
        event.stopPropagation();
        const capturing = this.capturing;
        if (event.code === 'Escape' || capturing.kind === 'keyboard') {
          this.capturing = null;
          capturing.resolve(event.code === 'Escape' && capturing.kind !== 'keyboard' ? null : event.code);
        }
        return;
      }

      const keys = this.keyboard.get(event.code);
      if (!keys) return;
      // A key coming up is always let go, whatever has the focus now: a key
      // held when a dialog opened (the Multiplayer dialog opens by itself
      // when a room ends) or a modifier went down would stay down for the
      // game otherwise. Letting go of a key the game was not given does
      // nothing.
      if (!down) {
        for (const key of keys) this.release('keyboard:' + event.code, key);
        return;
      }
      if (event.ctrlKey || event.metaKey || event.altKey) return;
      const element = event.target;
      if (element instanceof HTMLInputElement || element instanceof HTMLTextAreaElement || element instanceof HTMLSelectElement) return;
      if (document.querySelector('dialog[open]')) return; // typing in a dialog is not for the game
      // The setup screen's buttons (Play, Load) take Enter and Space themselves:
      // no game runs while it is shown.
      if (element instanceof Element && element.closest('#setup')) return;
      event.preventDefault();
      for (const key of keys) this.press('keyboard:' + event.code, key);
    };

    target.addEventListener('keydown', onKey(true), true);
    target.addEventListener('keyup', onKey(false), true);
    document.addEventListener('fullscreenchange', () => this.lockKeyboard());
    // Keys released while the page is not focused never produce a keyup.
    window.addEventListener('blur', () => {
      for (const [code, keys] of this.keyboard) {
        for (const key of keys) this.release('keyboard:' + code, key);
      }
    });
  }

  // --- touch --------------------------------------------------------------

  // Buttons: any element with data-key="<N-Gage key id>".
  attachButtons(root) {
    for (const element of root.querySelectorAll('[data-key]')) {
      const key = element.dataset.key;
      if (KEYS[key] === undefined) continue;
      const source = 'touch:' + key;

      const down = (event) => {
        event.preventDefault();
        capture(element, event.pointerId);
        element.classList.add('held');
        this.press(source, key);
      };
      const up = (event) => {
        event.preventDefault();
        element.classList.remove('held');
        this.release(source, key);
      };

      element.addEventListener('pointerdown', down);
      element.addEventListener('pointerup', up);
      element.addEventListener('pointercancel', up);
      element.addEventListener('lostpointercapture', up);
      element.addEventListener('contextmenu', (event) => event.preventDefault());
    }
  }

  // Direction pad: one element; the touch position relative to its centre
  // picks up to two directions, so diagonals and sliding between them work.
  attachDpad(element) {
    const directions = ['up', 'down', 'left', 'right'];
    let active = null;

    const update = (event) => {
      const box = element.getBoundingClientRect();
      const x = (event.clientX - box.left) / box.width - 0.5;
      const y = (event.clientY - box.top) / box.height - 0.5;
      const dead = 0.12;
      const want = new Set();

      if (Math.hypot(x, y) > dead) {
        // Eight sectors: within 67.5 degrees of an axis counts for that axis.
        const angle = Math.atan2(y, x);
        const near = (target) => Math.abs(Math.atan2(Math.sin(angle - target), Math.cos(angle - target))) < (3 * Math.PI) / 8;
        if (near(0)) want.add('right');
        if (near(Math.PI)) want.add('left');
        if (near(-Math.PI / 2)) want.add('up');
        if (near(Math.PI / 2)) want.add('down');
      }

      for (const name of directions) {
        if (want.has(name)) this.press('dpad', name);
        else this.release('dpad', name);
        element.classList.toggle('held-' + name, want.has(name));
      }
    };

    const end = (event) => {
      if (active !== event.pointerId) return;
      active = null;
      for (const name of directions) {
        this.release('dpad', name);
        element.classList.remove('held-' + name);
      }
    };

    element.addEventListener('pointerdown', (event) => {
      event.preventDefault();
      active = event.pointerId;
      capture(element, event.pointerId);
      update(event);
    });
    element.addEventListener('pointermove', (event) => {
      if (active === event.pointerId) update(event);
    });
    element.addEventListener('pointerup', end);
    element.addEventListener('pointercancel', end);
    element.addEventListener('lostpointercapture', end);
    element.addEventListener('contextmenu', (event) => event.preventDefault());
  }

  // --- gamepads -----------------------------------------------------------

  attachGamepads() {
    if (typeof navigator.getGamepads !== 'function') return;

    const allInputs = [];
    for (let button = 0; button < 17; button++) allInputs.push('b' + button);
    for (let axis = 0; axis < 4; axis++) allInputs.push(`a${axis}-`, `a${axis}+`);

    const poll = () => {
      const pads = navigator.getGamepads();
      let connected = 0;

      for (let index = 0; index < pads.length; index++) {
        const pad = pads[index];
        const live = Boolean(pad && pad.connected);
        if (live) connected++;

        if (this.capturing) {
          // Record the first input that becomes active after capture began.
          if (live && this.capturing.kind === 'gamepad') {
            const active = allInputs.filter((input) => padInputActive(pad, input));
            const capturing = this.capturing;
            if (capturing.baseline === null) {
              capturing.baseline = new Set(active);
            } else {
              const fresh = active.find((input) => !capturing.baseline.has(input));
              capturing.baseline = new Set(active);
              if (fresh) {
                this.capturing = null;
                capturing.resolve(fresh);
              }
            }
          }
          continue;
        }

        const source = 'gamepad:' + index;
        const want = new Set();
        if (this.padSink) {
          if (live) {
            this.padSink(pad, index);
            this.padSunk.add(index);
          }
        } else if (live) {
          if (this.padSunk.delete(index)) {
            this.padSpent.set(index, new Set(this.gamepad.map(({ input }) => input).filter((input) => padInputActive(pad, input))));
          }
          const spent = this.padSpent.get(index);
          for (const { input, key } of this.gamepad) {
            const active = padInputActive(pad, input);
            if (spent && spent.has(input)) {
              if (!active) spent.delete(input);
              continue;
            }
            if (active) want.add(key);
          }
          if (spent && !spent.size) this.padSpent.delete(index);
        }

        const held = this.padHeld.get(index) || new Set();
        for (const key of want) if (!held.has(key)) this.press(source, key);
        for (const key of held) if (!want.has(key)) this.release(source, key);
        this.padHeld.set(index, want);
      }

      if (connected !== this.padCount) {
        this.padCount = connected;
        if (this.onGamepadChange) this.onGamepadChange(connected);
      }
    };

    // A timer rather than requestAnimationFrame: input must keep flowing at a
    // steady rate regardless of how often the page repaints. Fast only while
    // a pad is connected: getGamepads() 125 times a second for every visit
    // without one costs for nothing.
    let every = 0;
    let timer = null;
    const run = () => {
      poll();
      const want = this.padCount > 0 ? PAD_POLL_MS : PAD_IDLE_POLL_MS;
      if (want !== every) {
        clearInterval(timer);
        every = want;
        timer = setInterval(run, want);
      }
    };
    // The first look comes after the caller has set onGamepadChange (app.js
    // sets it once this returns), so a pad already there is reported.
    setTimeout(run, 0);
    window.addEventListener('gamepadconnected', run);
    window.addEventListener('gamepaddisconnected', run);
  }
}
