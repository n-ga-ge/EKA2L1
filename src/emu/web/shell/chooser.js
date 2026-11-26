// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The device chooser: the page's stand-in for the phone's list of Bluetooth
// devices. A game may ask the phone which device to connect to; with more
// than one other player in the room the emulator puts that to the page
// (net.js: Session.choice), and this dialog lets the player pick one or
// cancel. The game's request waits meanwhile, the game itself goes on.
//
// It is a modal dialog, so the page's keyboard and touch controls are out of
// the game's reach while it is open, as the keys were on a phone whose list
// was in front. It is worked by keyboard (Tab or the arrow keys, Enter or
// Space, Escape to cancel), by touch or mouse, and by a gamepad (up and down
// on the pad or the left stick, the lower face button to choose, the right
// one to cancel): the page's Input hands it the gamepads while it is open.
//
// The decisions are plain functions (padActions, freshActions, moveFocus,
// rowsOf, firstStop, heldKeyActs), tested without a browser in shell-tests/chooser.test.mjs.

// A list that opens under a finger or a key that was meant for the game must
// not take that press for a choice.
export const GUARD_MS = 400;

const STICK = 0.5;
const pressed = (pad, index) => Boolean(pad && pad.buttons && pad.buttons[index] && (pad.buttons[index].pressed || pad.buttons[index].value > 0.5));

// What a gamepad asks of the list now, by the standard layout: buttons 12 and
// 13 are up and down, 0 is the lower face button, 1 the right one.
export function padActions(pad) {
  const actions = new Set();
  if (!pad) return actions;
  const tilt = (pad.axes && pad.axes[1]) || 0;
  if (pressed(pad, 12) || tilt < -STICK) actions.add('up');
  if (pressed(pad, 13) || tilt > STICK) actions.add('down');
  if (pressed(pad, 0)) actions.add('choose');
  if (pressed(pad, 1)) actions.add('cancel');
  return actions;
}

// The actions that began since the last look, in the order they are done.
// `held` is null at the first look: what is down then was pressed for the
// game, before the list was there.
export function freshActions(active, held) {
  if (!held) return [];
  return ['cancel', 'choose', 'up', 'down'].filter((action) => active.has(action) && !held.has(action));
}

// The keys that answer the list: held down, their repeats answer nothing.
export const heldKeyActs = (key) => key === 'Enter' || key === ' ' || key === 'Escape';

// The row the focus goes to from `index` (-1: nowhere yet) among `count`.
export function moveFocus(index, count, step) {
  if (count < 1) return -1;
  if (index < 0) return step > 0 ? 0 : count - 1;
  return (index + step + count) % count;
}

// The rows of the list for a question (Session.choice): one per device, with
// what is said beside its name.
export function rowsOf(choice) {
  if (!choice) return [];
  return choice.devices.map((device) => ({ id: device.id, name: device.name, note: device.listening ? 'waiting for players' : '' }));
}

// The row the list opens on: the first member whose game waits for players,
// which is most likely the one that is wanted; else the first.
export function firstStop(choice) {
  if (!choice) return 0;
  const waiting = choice.devices.findIndex((device) => device.listening);
  return waiting < 0 ? 0 : waiting;
}

// The dialog. `nodes` are its elements: { dialog, list, empty, cancel }.
// `actions.choose(id)` and `actions.cancel()` take the player's answer, and
// `actions.opened()` is called when the list comes up (the page lets go of
// the game's keys then).
export class DeviceChooser {
  constructor(nodes, actions) {
    this.nodes = nodes;
    this.actions = actions;
    this.choice = null;
    this.openedAt = 0;
    this.closing = false; // closed by show(null), not by the player
    this.padHeld = new Map(); // gamepad index -> the actions active at the last look

    nodes.list.addEventListener('click', (event) => {
      const button = event.target.closest('button[data-peer]');
      if (!button || !this.ready()) return;
      // One answer: the list stays, greyed, until the emulator has it.
      for (const other of nodes.list.querySelectorAll('button')) other.disabled = true;
      this.actions.choose(Number(button.dataset.peer));
    });
    nodes.cancel.addEventListener('click', (event) => {
      if (!this.ready()) event.preventDefault();
    });
    nodes.dialog.addEventListener('keydown', (event) => {
      // A key that repeats is a key held down, and one held since before the
      // list came up was meant for the game (Enter is the game's OK): it
      // chooses nothing and cancels nothing, however long it is held.
      if (event.repeat && heldKeyActs(event.key)) {
        event.preventDefault();
        event.stopPropagation();
        return;
      }
      const step = event.key === 'ArrowDown' ? 1 : event.key === 'ArrowUp' ? -1 : 0;
      if (!step) return;
      event.preventDefault();
      this.step(step);
    }, true);
    // Escape, the Cancel button, or the gamepad's.
    nodes.dialog.addEventListener('close', () => {
      const byPlayer = !this.closing;
      this.closing = false;
      this.choice = null;
      this.padHeld = new Map();
      if (byPlayer) this.actions.cancel();
    });
    // Escape inside the guard time is as much a stray key as any other.
    nodes.dialog.addEventListener('cancel', (event) => {
      if (!this.ready()) event.preventDefault();
    });
  }

  get open() { return this.nodes.dialog.open; }

  ready() {
    return performance.now() - this.openedAt >= GUARD_MS;
  }

  // Shows the question, or with null takes the list away.
  show(choice) {
    const { dialog, list, empty } = this.nodes;
    if (!choice) {
      if (dialog.open) {
        this.closing = true;
        dialog.close();
      }
      this.choice = null;
      return;
    }

    const focused = document.activeElement && document.activeElement.dataset ? document.activeElement.dataset.peer : undefined;
    this.choice = choice;
    const rows = rowsOf(choice);
    list.replaceChildren(...rows.map((row) => {
      const button = document.createElement('button');
      button.type = 'button';
      button.dataset.peer = String(row.id);
      const name = document.createElement('span');
      name.textContent = row.name;
      button.append(name);
      if (row.note) {
        const note = document.createElement('small');
        note.textContent = row.note;
        button.append(note);
      }
      const item = document.createElement('li');
      item.append(button);
      return item;
    }));
    empty.hidden = rows.length > 0;

    if (!dialog.open) {
      this.openedAt = performance.now();
      this.padHeld = new Map();
      dialog.showModal();
      if (this.actions.opened) this.actions.opened();
      this.focus(firstStop(choice));
      return;
    }
    // The list changed under the player: the focus stays on the same member.
    const again = focused === undefined ? null : list.querySelector(`button[data-peer="${focused}"]`);
    if (again) again.focus();
    else if (!dialog.contains(document.activeElement) || document.activeElement === document.body) this.focus(firstStop(choice));
  }

  // The things the focus moves between: the devices, then Cancel.
  stops() {
    return [...this.nodes.list.querySelectorAll('button:not(:disabled)'), this.nodes.cancel];
  }

  focus(index) {
    const stops = this.stops();
    if (stops[index]) stops[index].focus();
  }

  step(step) {
    const stops = this.stops();
    this.focus(moveFocus(stops.indexOf(document.activeElement), stops.length, step));
  }

  // One gamepad, as the page's Input polls it while the list is open.
  pad(pad, index) {
    if (!this.open) return;
    const active = padActions(pad);
    const fresh = freshActions(active, this.padHeld.get(index) || null);
    this.padHeld.set(index, active);
    for (const action of fresh) {
      if (action === 'up') this.step(-1);
      else if (action === 'down') this.step(1);
      else if (!this.ready()) continue;
      else if (action === 'cancel') this.nodes.dialog.close();
      else if (action === 'choose') {
        const stops = this.stops();
        const at = stops.indexOf(document.activeElement);
        if (at >= 0) stops[at].click();
      }
      if (!this.open) return;
    }
  }
}
