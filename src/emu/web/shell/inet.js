// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The page's side of the guest's TCP and UDP sockets. A browser opens no
// sockets for the emulator: whatever the guest connects to is answered here,
// by a service registered for the name and the port it asked for, or refused.
// Nothing leaves the page unless a service sends it somewhere.
//
// The emulator (services/internet/protocols/web, web/src/inet.cpp):
//
//   Module.eka2l1OnInet(op, id, host, port, bytes)
//     'open'      a TCP socket connects to host:port; answered with _accept
//     'data'      bytes the guest sent on the connection
//     'end'       the guest will send no more on it
//     'close'     the socket is gone (TCP or UDP)
//     'datagram'  a UDP datagram the guest sent to host:port
//   _eka2l1_web_inet_accept(id, ok)
//   _eka2l1_web_inet_data(id, ptr, len)                 at most 65536 bytes a call
//   _eka2l1_web_inet_end(id)
//   _eka2l1_web_inet_datagram(id, hostPtr, port, ptr, len)
//
// `host` is the name the guest looked up, in lower case, or an address as text
// (a guest that used one). The emulator gives each name an address of its own
// in 10.0.0.0/8 and remembers it, so the name is what arrives here.
//
// Services:
//
//   hub.register(proto, host, port, service)          exact host ('tcp' or 'udp')
//   hub.registerSuffix(proto, suffix, port, service)  any host ending in suffix
//
// A TCP service gets service.accept(conn) for each connection:
//
//   conn = { host, port, write(bytes), end(), onread: null, onend: null }
//
// write() hands bytes to the guest, end() closes our side (the guest reads the
// end of the stream); the service sets onread(bytes) for what the guest sends
// and onend() for the guest closing. A UDP service gets
// service.datagram(peer, bytes) for each datagram, where peer.reply(bytes)
// answers that guest socket from the host and port the datagram went to.

export const MAX_CHUNK = 65536;
const MAX_HOST = 253;
const MAX_SEEN = 64;

// A name as the hub matches it: trimmed, without a final dot, lower case.
export function cleanHost(name) {
  return String(name == null ? '' : name).trim().replace(/\.$/, '').toLowerCase().slice(0, MAX_HOST);
}

function cleanProto(proto) {
  const value = String(proto).toLowerCase();
  if (value !== 'tcp' && value !== 'udp') throw new TypeError(`inet: protocol ${proto} is neither tcp nor udp`);
  return value;
}

function cleanPort(port) {
  const value = Number(port);
  if (!Number.isInteger(value) || value < 0 || value > 65535) throw new RangeError(`inet: ${port} is not a port`);
  return value;
}

function toBytes(data) {
  if (data instanceof Uint8Array) return data;
  if (typeof data === 'string') return new TextEncoder().encode(data);
  if (data instanceof ArrayBuffer) return new Uint8Array(data);
  if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  throw new TypeError('inet: bytes must be a Uint8Array, an ArrayBuffer or a string');
}

// The emulator's exports, as the hub calls them. Each copies before it returns.
export function emulatorCalls(module) {
  let scratch = 0;
  const buffer = (bytes) => {
    if (!scratch) scratch = module._malloc(MAX_CHUNK);
    if (!scratch) throw new Error('inet: no memory for a copy');
    // The memory is shared and grows: a view for this one copy.
    new Uint8Array(module.wasmMemory.buffer, scratch, bytes.length).set(bytes);
    return scratch;
  };
  const withHost = (host, fn) => {
    const size = module.lengthBytesUTF8(host) + 1;
    const pointer = module._malloc(size);
    module.stringToUTF8(host, pointer, size);
    try {
      fn(pointer);
    } finally {
      module._free(pointer);
    }
  };
  return {
    accept: (id, ok) => module._eka2l1_web_inet_accept(id, ok ? 1 : 0),
    data: (id, bytes) => module._eka2l1_web_inet_data(id, buffer(bytes), bytes.length),
    end: (id) => module._eka2l1_web_inet_end(id),
    datagram: (id, host, port, bytes) => withHost(host, (pointer) => {
      // The host's copy is made first: the data's view must be the last thing
      // made before the call, since _malloc can grow the memory.
      module._eka2l1_web_inet_datagram(id, pointer, port, buffer(bytes), bytes.length);
    }),
  };
}

// Whether the build has the guest's sockets over the page.
export function hasInet(module) {
  return Boolean(module) && typeof module._eka2l1_web_inet_accept === 'function';
}

function chunks(bytes, size = MAX_CHUNK) {
  const out = [];
  for (let at = 0; at < bytes.length; at += size) out.push(bytes.subarray(at, Math.min(bytes.length, at + size)));
  return out;
}

export class InetHub {
  // `module` is the emulator's (null for a hub that is attached later);
  // `calls` replaces its exports, for tests.
  constructor(module = null, calls = null) {
    this.exact = new Map(); // `${proto} ${host} ${port}` -> service
    this.suffixes = []; // { proto, suffix, port, service }, longest suffix first
    this.conns = new Map(); // id -> TCP connection state
    this.peers = new Map(); // `${id} ${host} ${port}` -> UDP peer
    this.udpSockets = new Set();
    this.seen = new Map(); // `${proto} ${host}:${port}` -> { proto, host, port, served, times }
    this.totals = {
      opened: 0, refused: 0, closed: 0,
      bytesFromGuest: 0, bytesToGuest: 0,
      datagramsFromGuest: 0, datagramsToGuest: 0, unanswered: 0,
      errors: 0,
    };
    this.calls = calls;
    this.module = null;
    // Called with { op, proto, host, port, id, served } for each open and each
    // first datagram to a place: a page may log what a game tries.
    this.onattempt = null;
    if (module) this.attach(module, calls);
  }

  attach(module, calls = null) {
    this.module = module;
    this.calls = calls || emulatorCalls(module);
    module.eka2l1OnInet = (op, id, host, port, bytes) => this.fromEmulator(op, id, host, port, bytes);
  }

  register(proto, host, port, service) {
    const key = `${cleanProto(proto)} ${cleanHost(host)} ${cleanPort(port)}`;
    if (!service) this.exact.delete(key);
    else this.exact.set(key, service);
  }

  registerSuffix(proto, suffix, port, service) {
    const entry = { proto: cleanProto(proto), suffix: cleanHost(suffix), port: cleanPort(port), service };
    this.suffixes = this.suffixes.filter((item) => !(item.proto === entry.proto && item.suffix === entry.suffix && item.port === entry.port));
    if (service) this.suffixes.push(entry);
    this.suffixes.sort((a, b) => b.suffix.length - a.suffix.length);
  }

  // The service for a place, or null. An exact registration comes first, then
  // the longest suffix.
  find(proto, host, port) {
    const name = cleanHost(host);
    const exact = this.exact.get(`${proto} ${name} ${port}`);
    if (exact) return exact;
    for (const item of this.suffixes) {
      if (item.proto === proto && item.port === port && item.suffix && name.endsWith(item.suffix)) return item.service;
    }
    return null;
  }

  stats() {
    const connections = [];
    for (const [id, conn] of this.conns) {
      connections.push({ id, host: conn.host, port: conn.port, fromGuest: conn.fromGuest, toGuest: conn.toGuest, guestEnded: conn.guestEnded, ended: conn.ended });
    }
    return {
      open: this.conns.size,
      udpSockets: this.udpSockets.size,
      ...this.totals,
      connections,
      seen: [...this.seen.values()].map((item) => ({ ...item })),
    };
  }

  note(proto, host, port, served) {
    const key = `${proto} ${host}:${port}`;
    const known = this.seen.get(key);
    if (known) {
      known.times++;
      return false;
    }
    if (this.seen.size >= MAX_SEEN) this.seen.delete(this.seen.keys().next().value);
    this.seen.set(key, { proto, host, port, served, times: 1 });
    return true;
  }

  attempt(info) {
    if (!this.onattempt) return;
    try {
      this.onattempt(info);
    } catch (error) {
      console.error('inet:', error);
    }
  }

  safely(what, fn) {
    try {
      fn();
    } catch (error) {
      this.totals.errors++;
      console.error(`inet: a service failed in ${what}:`, error);
    }
  }

  fromEmulator(op, id, host, port, bytes) {
    switch (op) {
      case 'open': return this.open(id, cleanHost(host), port);
      case 'data': return this.data(id, bytes);
      case 'end': return this.guestEnd(id);
      case 'close': return this.close(id);
      case 'datagram': return this.datagram(id, cleanHost(host), port, bytes);
      default: return undefined;
    }
  }

  open(id, host, port) {
    const service = this.find('tcp', host, port);
    if (this.note('tcp', host, port, Boolean(service))) {
      this.attempt({ op: 'open', proto: 'tcp', host, port, id, served: Boolean(service) });
    }
    if (!service || typeof service.accept !== 'function') {
      this.totals.refused++;
      this.calls.accept(id, false);
      return;
    }

    this.totals.opened++;
    const hub = this;
    const state = { id, host, port, fromGuest: 0, toGuest: 0, guestEnded: false, ended: false, gone: false, early: [], onread: null, onend: null };
    const conn = {
      host,
      port,
      write(data) {
        if (state.gone || state.ended) return false;
        const bytes = toBytes(data);
        for (const piece of chunks(bytes)) hub.calls.data(id, piece);
        state.toGuest += bytes.length;
        hub.totals.bytesToGuest += bytes.length;
        return true;
      },
      end() {
        if (state.gone || state.ended) return;
        state.ended = true;
        hub.calls.end(id);
      },
      get onread() { return state.onread; },
      set onread(fn) {
        state.onread = fn;
        // What came before the service listened is handed over now.
        if (fn && state.early.length) {
          const early = state.early;
          state.early = [];
          for (const bytes of early) hub.safely('onread', () => fn(bytes));
        }
      },
      get onend() { return state.onend; },
      set onend(fn) { state.onend = fn; },
    };
    state.conn = conn;
    this.conns.set(id, state);
    // Accepted before the service runs: what it writes at once follows the
    // acceptance in the emulator's queue.
    this.calls.accept(id, true);
    this.safely('accept', () => service.accept(conn));
  }

  data(id, bytes) {
    const state = this.conns.get(id);
    if (!state || !bytes) return;
    state.fromGuest += bytes.length;
    this.totals.bytesFromGuest += bytes.length;
    if (state.onread) this.safely('onread', () => state.onread(bytes));
    else state.early.push(bytes);
  }

  guestEnd(id) {
    const state = this.conns.get(id);
    if (!state || state.guestEnded) return;
    state.guestEnded = true;
    if (state.onend) this.safely('onend', () => state.onend());
  }

  close(id) {
    const state = this.conns.get(id);
    if (state) {
      this.conns.delete(id);
      this.totals.closed++;
      state.gone = true;
      if (!state.guestEnded) {
        state.guestEnded = true;
        if (state.onend) this.safely('onend', () => state.onend());
      }
      return;
    }
    if (this.udpSockets.delete(id)) {
      for (const [key, peer] of this.peers) {
        if (peer.id === id) {
          peer.gone = true;
          this.peers.delete(key);
        }
      }
    }
  }

  datagram(id, host, port, bytes) {
    this.udpSockets.add(id);
    this.totals.datagramsFromGuest++;
    const service = this.find('udp', host, port);
    if (this.note('udp', host, port, Boolean(service))) {
      this.attempt({ op: 'datagram', proto: 'udp', host, port, id, served: Boolean(service) });
    }
    if (!service || typeof service.datagram !== 'function') {
      this.totals.unanswered++;
      return;
    }

    const key = `${id} ${host} ${port}`;
    let peer = this.peers.get(key);
    if (!peer) {
      const hub = this;
      peer = {
        id,
        host,
        port,
        gone: false,
        reply(data) {
          if (peer.gone) return false;
          const reply = toBytes(data);
          if (reply.length > MAX_CHUNK) throw new RangeError('inet: a datagram is at most 65536 bytes');
          hub.calls.datagram(id, host, port, reply);
          hub.totals.datagramsToGuest++;
          return true;
        },
      };
      this.peers.set(key, peer);
    }
    this.safely('datagram', () => service.datagram(peer, bytes || new Uint8Array(0)));
  }
}

// The address the emulator gives a name (services/.../web/hub.cpp,
// hub::address_of): FNV-1a of the name in lower case, in 10.0.0.0/8, never
// 10.0.x.x nor a .0 or .255. This is its first choice; the emulator takes
// another only when two names of one session collide, which a page cannot
// know of. A service that tells the guest an address to send to (the SNAP
// server's login answer) gives it this one, so the guest comes back to the
// same name.
export function nameAddress(host) {
  let hash = 2166136261;
  for (const byte of new TextEncoder().encode(String(host).trim().toLowerCase())) {
    hash = Math.imul(hash ^ byte, 16777619) >>> 0;
  }
  for (;;) {
    const address = (0x0a000000 | (hash & 0x00ffffff)) >>> 0;
    const second = (address >>> 16) & 0xff;
    const last = address & 0xff;
    if (second !== 0 && last !== 0 && last !== 255) return address;
    hash = (Math.imul(hash, 31) + 7) >>> 0;
  }
}
