// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The game canvas reaches the graphics thread in one transfer.
//
// The emulator's main() runs in a worker (PROXY_TO_PTHREAD) and its graphics
// thread in another. The module's loader hands the page's canvas, as an
// OffscreenCanvas, to the first worker; that one hands it on to the graphics
// thread, which goes by way of the page again. So the canvas is transferred
// three times, and each transfer leaves an emptied OffscreenCanvas object
// behind: one in the first worker and two on the page.
//
// Firefox (seen in 159) cuts the page's <canvas> off from the picture as soon
// as one of those leftovers is garbage-collected, although the graphics thread
// goes on drawing: drawImage() and a screenshot of the element then give a
// transparent picture, and where the browser composites in software the
// element keeps showing the frame it had at that moment, which is none when
// the collection came before the game's first frame. The game runs, with its
// sound, behind a picture that stands still.
//
// So the page keeps the real OffscreenCanvas to itself until the graphics
// thread is started. The first worker is sent a stand-in that belongs to no
// element; when that comes back on its way to the graphics thread, the real
// one takes its place. The real canvas is then transferred once, and what that
// leaves behind on the page is kept for as long as the page lives.
//
// It works on the messages the loader posts to its workers: one that hands
// canvases over has `offscreenCanvases: { <id>: { offscreenCanvas } }` and
// names the same object in its transfer list. A loader that does this another
// way is left alone: nothing matches, and the canvas travels as it did.

// What a canvas left behind after its transfer is kept in. Never emptied.
const kept = [];

// Starts watching for the hand-over of the canvas with this element id, on
// every Worker of `scope`. Call it before the module is loaded. Returns an
// object that says how far the hand-over got (`state`: 'waiting', 'held' once
// the first worker has the stand-in, 'direct' once the graphics thread has the
// real canvas) and can stop watching (`stop()`); it stops by itself when the
// graphics thread has the canvas.
export function directCanvas(id, scope = globalThis) {
  const { Worker, OffscreenCanvas } = scope;
  const handoff = { state: 'waiting', stop() {} };
  if (typeof Worker !== 'function' || typeof OffscreenCanvas !== 'function' || !id) return handoff;

  const post = Worker.prototype.postMessage;
  let real = null;
  const watching = function postMessage(message, transfer) {
    const sent = message && typeof message === 'object' && message.offscreenCanvases;
    const info = sent && typeof sent === 'object' ? sent[id] : null;
    const at = info && Array.isArray(transfer) ? transfer.indexOf(info.offscreenCanvas) : -1;
    // Not a hand-over of this canvas, or one after the graphics thread has it
    // (which only gets here when someone wrapped postMessage after this did).
    if (at < 0 || handoff.state === 'direct' || !(info.offscreenCanvas instanceof OffscreenCanvas)) return post.call(this, message, transfer);

    const list = [...transfer];
    if (handoff.state === 'waiting') {
      // To the emulator's main thread, which only passes it on.
      real = info.offscreenCanvas;
      info.offscreenCanvas = new OffscreenCanvas(real.width, real.height);
      handoff.state = 'held';
    } else {
      // To the graphics thread.
      info.offscreenCanvas = real;
      kept.push(real);
      real = null;
      handoff.state = 'direct';
      handoff.stop();
    }
    list[at] = info.offscreenCanvas;
    return post.call(this, message, list);
  };
  handoff.stop = () => {
    if (Worker.prototype.postMessage === watching) Worker.prototype.postMessage = post;
  };
  Worker.prototype.postMessage = watching;
  return handoff;
}
