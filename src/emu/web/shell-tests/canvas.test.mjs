// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The canvas's way to the graphics thread (shell/canvas.js): the page keeps
// the real OffscreenCanvas until the loader hands it to its second worker.

import assert from 'node:assert/strict';
import test from 'node:test';

import { directCanvas } from '../shell/canvas.js';

// A page with a Worker that records what it is sent, as the loader sends it:
// postMessage(message, transferList).
function page() {
  const posted = [];
  class OffscreenCanvas {
    constructor(width, height) { this.width = width; this.height = height; }
  }
  class Worker {
    postMessage(message, transfer) { posted.push({ worker: this, message, transfer }); }
  }
  return { Worker, OffscreenCanvas, posted };
}

// What the loader posts when it hands canvases to a worker.
const handing = (canvas, id = 'canvas') => ({ cmd: 2, offscreenCanvases: { [id]: { offscreenCanvas: canvas, canvasSharedPtr: 1234, id } } });

test('the first worker gets a stand-in, the second the real canvas, and then nothing is watched', () => {
  const scope = page();
  const original = scope.Worker.prototype.postMessage;
  const handoff = directCanvas('canvas', scope);
  assert.equal(handoff.state, 'waiting');
  assert.notEqual(scope.Worker.prototype.postMessage, original);

  const real = new scope.OffscreenCanvas(528, 624);
  const main = new scope.Worker();
  const list = [real];
  main.postMessage(handing(real), list);
  assert.equal(handoff.state, 'held');
  const first = scope.posted[0];
  const standIn = first.message.offscreenCanvases.canvas.offscreenCanvas;
  assert.notEqual(standIn, real, 'the real canvas stays on the page');
  assert.ok(standIn instanceof scope.OffscreenCanvas);
  assert.deepEqual([standIn.width, standIn.height], [528, 624]);
  assert.deepEqual(first.transfer, [standIn], 'what is transferred is what the message names');
  assert.deepEqual(list, [real], 'the caller\'s list is left as it was');
  assert.equal(first.message.offscreenCanvases.canvas.canvasSharedPtr, 1234);

  // The first worker starts the graphics thread: the stand-in comes back
  // through the page as a new object and is posted to the second worker.
  const returned = new scope.OffscreenCanvas(528, 624);
  const graphics = new scope.Worker();
  graphics.postMessage(handing(returned), [returned]);
  const second = scope.posted[1];
  assert.equal(second.worker, graphics);
  assert.equal(second.message.offscreenCanvases.canvas.offscreenCanvas, real);
  assert.deepEqual(second.transfer, [real]);
  assert.equal(handoff.state, 'direct');
  assert.equal(scope.Worker.prototype.postMessage, original, 'done: the page\'s Worker is as it was');
});

test('other messages and other canvases pass untouched', () => {
  const scope = page();
  const handoff = directCanvas('canvas', scope);
  const worker = new scope.Worker();
  const buffer = new ArrayBuffer(8);
  const other = new scope.OffscreenCanvas(10, 10);
  const messages = [
    ['a string', undefined],
    [{ cmd: 1, wasmMemory: {} }, undefined],
    [{ cmd: 2, offscreenCanvases: {} }, []],
    [handing(other, 'backdrop'), [other]],
    [{ data: buffer }, [buffer]],
    // Names the canvas but does not transfer it: not a hand-over.
    [handing(new scope.OffscreenCanvas(1, 1)), []],
    [handing(new scope.OffscreenCanvas(1, 1)), { transfer: [] }],
    // Not an OffscreenCanvas of this page.
    [handing({ width: 1, height: 1 }), undefined],
    [null, undefined],
  ];
  for (const [message, transfer] of messages) worker.postMessage(message, transfer);
  assert.equal(handoff.state, 'waiting');
  scope.posted.forEach((sent, index) => {
    assert.equal(sent.message, messages[index][0]);
    assert.equal(sent.transfer, messages[index][1]);
  });
  assert.equal(scope.posted[3].message.offscreenCanvases.backdrop.offscreenCanvas, other);
});

test('stop() ends the watching, and a page without workers or canvases is left alone', () => {
  const scope = page();
  const original = scope.Worker.prototype.postMessage;
  const handoff = directCanvas('canvas', scope);
  handoff.stop();
  assert.equal(scope.Worker.prototype.postMessage, original);
  const real = new scope.OffscreenCanvas(1, 1);
  new scope.Worker().postMessage(handing(real), [real]);
  assert.equal(scope.posted[0].message.offscreenCanvases.canvas.offscreenCanvas, real);

  for (const bare of [{}, { Worker: scope.Worker }, { OffscreenCanvas: scope.OffscreenCanvas }]) {
    const none = directCanvas('canvas', bare);
    assert.equal(none.state, 'waiting');
    none.stop();
  }
  assert.equal(directCanvas('', scope).state, 'waiting');
  assert.equal(scope.Worker.prototype.postMessage, original);
});

test('watching that someone else has wrapped since is not undone over their head', () => {
  const scope = page();
  const handoff = directCanvas('canvas', scope);
  const ours = scope.Worker.prototype.postMessage;
  const theirs = function postMessage(...args) { return ours.apply(this, args); };
  scope.Worker.prototype.postMessage = theirs;
  handoff.stop();
  assert.equal(scope.Worker.prototype.postMessage, theirs);
});

test('once the graphics thread has the canvas, a later hand-over is not touched', () => {
  const scope = page();
  const handoff = directCanvas('canvas', scope);
  const ours = scope.Worker.prototype.postMessage;
  // Someone wraps after us, so our function stays in the chain when we stop.
  scope.Worker.prototype.postMessage = function postMessage(...args) { return ours.apply(this, args); };
  const real = new scope.OffscreenCanvas(2, 2);
  const back = new scope.OffscreenCanvas(2, 2);
  new scope.Worker().postMessage(handing(real), [real]);
  new scope.Worker().postMessage(handing(back), [back]);
  assert.equal(handoff.state, 'direct');
  const later = new scope.OffscreenCanvas(3, 3);
  new scope.Worker().postMessage(handing(later), [later]);
  assert.equal(scope.posted[2].message.offscreenCanvases.canvas.offscreenCanvas, later);
  assert.deepEqual(scope.posted[2].transfer, [later]);
});
