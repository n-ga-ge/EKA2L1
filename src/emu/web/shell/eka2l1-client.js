// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Page-side client for the EKA2L1 web build. Wraps the wasm module's control
// bridge (see src/emu/web/src/main.cpp) in promises; the endpoints are the ones
// documented in src/emu/control/README.md.

/* global createEka2l1 */

import { directCanvas } from './canvas.js';

// Symbian scan codes the emulator expects (same table as GET /v1/keys, which
// has no a and b: there those names are the letter keys).
//
// a and b are the N-Gage 2.0 game keys A and B: the primary and secondary
// action keys the N-Gage application's capabilities give the 5320 when a game
// turns the screen to landscape (repository 0x20001079, orientation_270), and
// the keys such a game's own key settings call "A" and "B".
export const KEYS = {
  up: 0x10, down: 0x11, left: 0x0e, right: 0x0f, ok: 0xa7,
  lsk: 0xa4, rsk: 0xa5, clear: 0x01, call: 0xb4, end: 0xb5, edit: 0x12,
  star: 0x2a, hash: 0x7f, applications: 0x94,
  0: 0x30, 1: 0x31, 2: 0x32, 3: 0x33, 4: 0x34, 5: 0x35, 6: 0x36, 7: 0x37, 8: 0x38, 9: 0x39,
  a: 0xe4, b: 0xe5,
};

// How many of the emulator's last log lines are kept for a diagnostics report.
const LOG_KEEP = 100;

// How much of a file goes to the emulator in one request.
const PIECE_BYTES = 4 * 1024 * 1024;

// The module's memory, made here so the page picks its ceiling (the build links
// with IMPORTED_MEMORY). INITIAL is the build's INITIAL_MEMORY. 1 GB is the
// default because some mobile browsers reserve a shared memory's whole maximum
// up front and refuse larger ones; an N-Gage 2.0 phone needs up to 2 GB, the
// most the module accepts.
const WASM_PAGE = 64 * 1024;
const INITIAL_MEMORY = 160 * 1024 * 1024;
const DEFAULT_MEMORY_MB = 1024;
const MAX_MEMORY_MB = 2048;
// How old the heap's handed-out figure may be when stats() gives it (below).
const HEAP_USED_MAX_AGE_MS = 30000;

function makeMemory(megabytes) {
  const wanted = Math.min(Math.max(megabytes || DEFAULT_MEMORY_MB, DEFAULT_MEMORY_MB), MAX_MEMORY_MB);
  for (const mb of wanted > DEFAULT_MEMORY_MB ? [wanted, DEFAULT_MEMORY_MB] : [wanted]) {
    try {
      const memory = new WebAssembly.Memory({ initial: INITIAL_MEMORY / WASM_PAGE, maximum: mb * 1024 * 1024 / WASM_PAGE, shared: true });
      return { memory, mb };
    } catch (error) {
      console.warn(`a ${mb} MB memory was refused:`, error);
    }
  }
  return { memory: undefined, mb: 0 }; // the module makes its own, of the build's maximum
}

// Where this module was loaded from. The wasm, its data file and the audio
// worklet sit beside it, which need not be where the page is: a site can keep
// each build of the player in a folder of its own, so that a browser never
// mixes files of two builds.
const HERE = new URL('./', import.meta.url).href;

export class Eka2l1 {
  constructor() {
    this.module = null;
    this.heapUsedMB = NaN; // see stats()
    this.heapUsedAt = NaN;
    this.nextId = 1;
    this.pending = new Map();
    this.listeners = new Set();
    this.audio = null;
    this.audioError = null;
    this.audioStarting = null;
    // How the canvas got to the graphics thread (canvas.js), once started.
    this.canvasHandoff = null;
    // Whether this build takes a file in pieces (see uploadFrom).
    this.pieces = false;
    // The emulator's last log lines for a report: the last LOG_KEEP different
    // ones by text, each with when it last came and how often, and how many
    // lines there were in all. They still go to the console (or to onLog).
    this.logKept = new Map();
    this.logLines = 0;
    // { t, message } once the wasm module has aborted.
    this.aborted = null;
    // { t, message } once one of the emulator's threads has broken off (a
    // trap in its code, or the one an abort ends in): the first time.
    this.broken = null;
  }

  keepLog(line) {
    this.logLines++;
    const text = String(line);
    // A line that came before moves to the end with its count: a game that
    // logs the same few lines every frame must not push everything else out.
    const before = this.logKept.get(text);
    this.logKept.delete(text);
    this.logKept.set(text, { t: performance.now(), line: text, times: before ? before.times + 1 : 1 });
    if (this.logKept.size > LOG_KEEP) this.logKept.delete(this.logKept.keys().next().value);
  }

  // The kept log lines, the one that came last at the end: [{ t, line, times }]
  // with t from performance.now().
  get logTail() {
    return [...this.logKept.values()];
  }

  // Loads the wasm module and resolves once the emulator core is up.
  // `persist: false` keeps everything in memory (nothing survives a reload);
  // 'read' brings back what was kept and keeps nothing (another tab stores
  // the saves: app.js).
  // memoryMB: the heap's ceiling, 1024 (the default) to 2048. A browser that
  // refuses a larger one gets 1024; `memoryMB` on the instance says what it got.
  async start({ canvas, baseUrl = HERE, onLog = null, persist = true, memoryMB = DEFAULT_MEMORY_MB } = {}) {
    let ready;
    let failed;
    const whenReady = new Promise((resolve, reject) => { ready = resolve; failed = reject; });
    // An abort while the module is still being set up fails start() below by
    // another way; this one must then not count as a failure nobody handled.
    whenReady.catch(() => {});

    const { memory: wasmMemory, mb } = makeMemory(memoryMB);
    this.memoryMB = mb;
    // The canvas goes to the graphics thread in one transfer (canvas.js).
    // `canvasHandoff.state` is 'direct' once it has. The watching ends by
    // itself then; a start that fails ends it here, and so does a new start.
    if (this.canvasHandoff) this.canvasHandoff.stop();
    this.canvasHandoff = canvas ? directCanvas(canvas.id) : null;
    const loaded = createEka2l1({
      canvas,
      ...(wasmMemory ? { wasmMemory } : {}),
      arguments: persist === 'read' ? ['--persist-read'] : persist ? [] : ['--no-persist'],
      locateFile: (name) => baseUrl + name,
      print: (line) => { this.keepLog(line); if (onLog) onLog(line); else console.log(line); },
      printErr: (line) => {
        this.keepLog(line);
        if (onLog) onLog(line); else console.warn(line);
        // What the loader prints when one of its workers (the emulator's
        // threads) dies: "worker sent an error! <file>:<line>: <message>".
        if (!this.broken && String(line).startsWith('worker sent an error!')) {
          this.broken = { t: performance.now(), message: String(line).replace(/^worker sent an error!\s*\S+:\s*/, '') };
          for (const listener of this.listeners) listener('broken');
        }
      },
      // The module gave up (out of memory, a failed assertion, abort() in the
      // emulator's code, on any of its threads). Listeners hear "aborted";
      // while the emulator is still starting, start() fails with it.
      onAbort: (what) => {
        if (this.aborted) return;
        this.aborted = { t: performance.now(), message: String(what) };
        failed(new Error(`The emulator stopped: ${this.aborted.message}`));
        for (const listener of this.listeners) listener('aborted');
      },
      eka2l1OnResponse: (id, status, type, body) => {
        const waiter = this.pending.get(id);
        if (waiter) {
          this.pending.delete(id);
          waiter({ status, type, body });
        }
      },
      eka2l1OnEvent: (name) => {
        if (name === 'ready') ready();
        // "boot:<step>" events mark the emulator's start-up for performance
        // tools. A build that sends them also accepts a file in pieces.
        if (name.startsWith('boot:')) this.pieces = true;
        if (name.startsWith('boot:') || name === 'ready') performance.mark(`eka2l1:${name}`);
        for (const listener of this.listeners) listener(name);
      },
    });

    try {
      this.module = await loaded;
      await whenReady;
    } catch (error) {
      // Nothing will hand the canvas over any more.
      if (this.canvasHandoff) this.canvasHandoff.stop();
      throw error;
    }
    return this;
  }

  onEvent(listener) {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  // Sends one control API request. `body` may be an object (sent as JSON), a
  // string, an ArrayBuffer or a typed array. Resolves to { status, type, body }
  // with helpers json() and text().
  request(method, target, body = null) {
    const m = this.module;
    let bytes = null;
    if (body instanceof Uint8Array) bytes = body;
    else if (body instanceof ArrayBuffer) bytes = new Uint8Array(body);
    else if (typeof body === 'string') bytes = new TextEncoder().encode(body);
    else if (body !== null && body !== undefined) bytes = new TextEncoder().encode(JSON.stringify(body));

    const cstr = (text) => {
      const size = m.lengthBytesUTF8(text) + 1;
      const ptr = m._malloc(size);
      m.stringToUTF8(text, ptr, size);
      return ptr;
    };

    const id = this.nextId++;
    const methodPtr = cstr(method);
    const targetPtr = cstr(target);
    let bodyPtr = 0;
    if (bytes && bytes.length) {
      bodyPtr = m._malloc(bytes.length);
      new Uint8Array(m.wasmMemory.buffer, bodyPtr, bytes.length).set(bytes);
    }

    const result = new Promise((resolve) => {
      this.pending.set(id, (res) => {
        res.text = () => new TextDecoder().decode(res.body);
        res.json = () => JSON.parse(res.text());
        res.ok = res.status >= 200 && res.status < 300;
        resolve(res);
      });
    });

    // The bridge copies everything before returning.
    m._eka2l1_web_request(id, methodPtr, targetPtr, bodyPtr, bytes ? bytes.length : 0);
    m._free(methodPtr);
    m._free(targetPtr);
    if (bodyPtr) m._free(bodyPtr);

    return result;
  }

  // Like request(), but throws on a non-2xx status and returns parsed JSON.
  async call(method, target, body = null) {
    const res = await this.request(method, target, body);
    if (!res.ok) {
      throw new Error(`${method} ${target} failed (${res.status}): ${res.text()}`);
    }
    return res.type.startsWith('application/json') ? res.json() : res;
  }

  // Stores bytes in the emulator's filesystem and returns the path to hand to
  // install requests.
  async upload(name, bytes) {
    const stored = await this.call('PUT', `/v1/files?path=${encodeURIComponent('docs:/uploads/' + name)}`, bytes);
    return stored.hostPath;
  }

  // Like upload(), for a file that is not in memory: `source` is
  // { bytes, open() } where open() resolves to a stream of the file and
  // `bytes` is its size when known (0 otherwise). The stream goes to the
  // emulator a few megabytes at a time, so neither the page nor the emulator
  // ever holds a second copy of the whole file. `onProgress(sent)` is called
  // after each piece.
  async uploadFrom(name, source, onProgress = null) {
    const stream = await source.open();

    if (!this.pieces) {
      // A build from before piecewise uploads: hand the file over whole.
      return this.upload(name, new Uint8Array(await new Response(stream).arrayBuffer()));
    }

    const target = `/v1/files?path=${encodeURIComponent('docs:/uploads/' + name)}`;
    const piece = new Uint8Array(PIECE_BYTES);
    let filled = 0;
    let offset = 0;
    let hostPath = null;

    const flush = async () => {
      // The size, sent with the first piece, lets the emulator allocate the
      // file once instead of growing it.
      const size = offset === 0 && source.bytes ? `&size=${source.bytes}` : '';
      const stored = await this.call('PUT', `${target}&offset=${offset}${size}`, piece.subarray(0, filled));
      hostPath = stored.hostPath;
      offset += filled;
      filled = 0;
      if (onProgress) onProgress(offset);
    };

    const reader = stream.getReader();
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      for (let at = 0; at < value.length;) {
        const take = Math.min(PIECE_BYTES - filled, value.length - at);
        piece.set(value.subarray(at, at + take), filled);
        filled += take;
        at += take;
        if (filled === PIECE_BYTES) await flush();
      }
    }
    if (filled || offset === 0) await flush();
    performance.mark(`eka2l1:uploaded:${name}`);
    return hostPath;
  }

  // A key transition for the guest. The call only queues it: the emulator
  // hands it to the game on a thread of its own, in the order of the calls,
  // so this never waits (GET /v1/web/input says how long a key takes).
  key(scancode, down) {
    this.module._eka2l1_web_key(scancode, down ? 1 : 0);
  }

  // Writes the phone's memory (the saves) to persistent storage now. Resolves once a
  // storage pass that began after this call has finished: true when it stored
  // everything written before the call, false when the storage refused some
  // of it (it is full, for instance; the emulator tries again every few
  // seconds) and at once when persistence is off.
  save() {
    return new Promise((resolve) => {
      const ticket = this.module._eka2l1_web_save();
      if (!ticket) { resolve(false); return; }
      const done = (stored) => { off(); clearTimeout(timer); resolve(stored); };
      const off = this.onEvent((name) => {
        if (name.startsWith('saved:') && Number(name.slice(6)) >= ticket) done(true);
        else if (name.startsWith('save-failed:') && Number(name.slice(12)) >= ticket) done(false);
      });
      const timer = setTimeout(() => done(false), 60000);
    });
  }

  frames() {
    return this.module._eka2l1_web_frames();
  }

  // When the graphics thread presented the newest frame, on the page's clock
  // (performance.now()), or null before the first frame. Read it after
  // frames(): the time is stored before the frame is counted.
  frameTime() {
    const at = this.module._eka2l1_web_frame_time ? this.module._eka2l1_web_frame_time() : 0;
    return at > 0 ? at - performance.timeOrigin : null;
  }

  // Counters for performance readouts: frames presented, time the graphics
  // thread spent drawing, and the size of the wasm heap.
  //
  // How much of the heap is handed out is not asked for every time. The
  // allocator walks its whole heap for the answer with its lock held (1 ms
  // with an N-Gage game, 3.4 ms with an N-Gage 2.0 phone's gigabyte, on a
  // fast laptop), and every thread of the emulator that allocates or frees
  // meanwhile waits for it. The diagnostics call this once a second: they
  // get a figure at most `usedMaxAgeMs` old.
  stats(usedMaxAgeMs = HEAP_USED_MAX_AGE_MS) {
    const now = performance.now();
    if (!(now - this.heapUsedAt < usedMaxAgeMs)) {
      this.heapUsedMB = this.module._eka2l1_web_heap_used() / 1048576;
      this.heapUsedAt = now;
    }
    return {
      frames: this.module._eka2l1_web_frames(),
      graphicsBusyMs: this.module._eka2l1_web_graphics_busy_us() / 1000,
      heapMB: this.module.wasmMemory.buffer.byteLength / 1048576,
      heapUsedMB: this.heapUsedMB,
    };
  }

  pause() { return this.call('POST', '/v1/emulator/pause'); }
  resume() { return this.call('POST', '/v1/emulator/resume'); }

  // Mute silences the output and leaves it running: the worklet goes on
  // reading the ring, so the emulator's mixer goes on pulling the game's
  // streams at the pace of the sound card. A suspended context stops that
  // pull, and a game that waits for its sound (a song's position, a buffer
  // to fill, a clip that ends) would stand still while muted. Pausing the
  // game is what suspends the context (app.js).
  setMuted(muted) {
    this.muted = Boolean(muted);
    if (this.gain) this.gain.gain.value = this.muted ? 0 : 1;
  }

  // Starts audio output. Must run inside a user gesture (click or key press),
  // otherwise the browser keeps the AudioContext suspended.
  async enableAudio(baseUrl = HERE) {
    if (this.audio) {
      await this.audio.resume();
      return;
    }

    // A click and a key press close together must not start two outputs
    // that play from the one ring.
    if (!this.audioStarting) {
      this.audioStarting = this.startAudio(baseUrl).finally(() => { this.audioStarting = null; });
    }
    await this.audioStarting;
  }

  async startAudio(baseUrl) {
    const ring = this.module._eka2l1_web_audio_ring();
    if (!ring) return;

    let context = null;
    try {
      context = new AudioContext({ latencyHint: 'interactive' });
      this.module._eka2l1_web_audio_set_rate(context.sampleRate);
      await context.audioWorklet.addModule(baseUrl + 'audio-worklet.js');


      const node = new AudioWorkletNode(context, 'eka2l1-ring', {
        numberOfInputs: 0,
        numberOfOutputs: 1,
        outputChannelCount: [2],
        processorOptions: { memory: this.module.wasmMemory, ring },
      });
      const gain = new GainNode(context, { gain: this.muted ? 0 : 1 });
      node.connect(gain).connect(context.destination);
      this.gain = gain;
    } catch (error) {
      // Why sound could not be started, for the diagnostics (diag/audio.js).
      this.audioError = String(error && error.message ? error.message : error);
      if (context) context.close().catch(() => {});
      throw error;
    }

    this.audioError = null;
    this.audio = context;
    await context.resume();
  }
}
