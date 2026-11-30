// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The page's side of the guest's TCP and UDP (shell/inet.js): which service a
// place reaches, what a connection hands each way, and what the emulator's
// exports are called with. The emulator is a recorder here; in a browser the
// hub was tried with a game through the arcade repository's tools/web/explore.mjs.

import assert from 'node:assert/strict';
import test from 'node:test';

import { InetHub, MAX_CHUNK, cleanHost, emulatorCalls, hasInet } from '../shell/inet.js';

const text = (bytes) => new TextDecoder().decode(bytes);
const bytes = (value) => new TextEncoder().encode(value);

function recorder() {
  const log = [];
  return {
    log,
    accept: (id, ok) => log.push(['accept', id, ok]),
    data: (id, data) => log.push(['data', id, text(data)]),
    end: (id) => log.push(['end', id]),
    datagram: (id, host, port, data) => log.push(['datagram', id, host, port, text(data)]),
  };
}

function hub() {
  const calls = recorder();
  const module = {};
  const made = new InetHub(module, calls);
  return { hub: made, calls, module };
}

test('names are matched trimmed, without a final dot, in lower case', () => {
  assert.equal(cleanHost('  New.Arena.N-Gage.com. '), 'new.arena.n-gage.com');
  assert.equal(cleanHost(null), '');
});

test('a connection nobody serves is refused', () => {
  const { hub: h, calls, module } = hub();
  module.eka2l1OnInet('open', 7, 'nowhere.example', 80, null);
  assert.deepEqual(calls.log, [['accept', 7, false]]);
  assert.equal(h.stats().refused, 1);
  assert.deepEqual(h.stats().seen, [{ proto: 'tcp', host: 'nowhere.example', port: 80, served: false, times: 1 }]);
});

test('a TCP service reads, writes and ends', () => {
  const { hub: h, calls, module } = hub();
  const read = [];
  let ended = 0;
  h.register('tcp', 'New.Arena.N-Gage.com', 80, {
    accept(conn) {
      assert.equal(conn.host, 'new.arena.n-gage.com');
      assert.equal(conn.port, 80);
      conn.onread = (data) => {
        read.push(text(data));
        conn.write('HTTP/1.1 500 Internal Server Error\r\n\r\n');
        conn.end();
      };
      conn.onend = () => { ended++; };
    },
  });

  module.eka2l1OnInet('open', 3, 'new.arena.n-gage.com', 80, null);
  module.eka2l1OnInet('data', 3, '', 0, bytes('POST / HTTP/1.1\r\n\r\n'));
  module.eka2l1OnInet('end', 3, '', 0, null);
  module.eka2l1OnInet('close', 3, '', 0, null);

  assert.deepEqual(read, ['POST / HTTP/1.1\r\n\r\n']);
  assert.equal(ended, 1, 'the guest ending and closing is one onend');
  assert.deepEqual(calls.log, [
    ['accept', 3, true],
    ['data', 3, 'HTTP/1.1 500 Internal Server Error\r\n\r\n'],
    ['end', 3],
  ]);
  const stats = h.stats();
  assert.equal(stats.open, 0);
  assert.equal(stats.bytesFromGuest, 19);
  assert.equal(stats.bytesToGuest, 38);
});

test('the acceptance goes to the emulator before what the service writes at once', () => {
  const { hub: h, calls, module } = hub();
  h.register('tcp', 'imps.arena.n-gage.com', 5222, { accept(conn) { conn.write('<stream>'); } });
  module.eka2l1OnInet('open', 1, 'imps.arena.n-gage.com', 5222, null);
  assert.deepEqual(calls.log, [['accept', 1, true], ['data', 1, '<stream>']]);
});

test('bytes that come before the service listens wait for it', () => {
  const { hub: h, module } = hub();
  let saved = null;
  h.register('tcp', 'a.example', 1, { accept(conn) { saved = conn; } });
  module.eka2l1OnInet('open', 1, 'a.example', 1, null);
  module.eka2l1OnInet('data', 1, '', 0, bytes('one'));
  module.eka2l1OnInet('data', 1, '', 0, bytes('two'));
  const read = [];
  saved.onread = (data) => read.push(text(data));
  assert.deepEqual(read, ['one', 'two']);
});

test('nothing is written to a connection the guest closed, or after end()', () => {
  const { hub: h, calls, module } = hub();
  let saved = null;
  h.register('tcp', 'a.example', 1, { accept(conn) { saved = conn; } });
  module.eka2l1OnInet('open', 1, 'a.example', 1, null);
  saved.end();
  assert.equal(saved.write('late'), false);
  saved.end();
  module.eka2l1OnInet('open', 2, 'a.example', 1, null);
  module.eka2l1OnInet('close', 2, '', 0, null);
  assert.equal(saved.write('x'), false);
  assert.deepEqual(calls.log, [['accept', 1, true], ['end', 1], ['accept', 2, true]]);
});

test('a long write reaches the emulator in pieces of at most 65536 bytes', () => {
  const sizes = [];
  const calls = { ...recorder(), data: (id, data) => sizes.push(data.length) };
  const module = {};
  const h = new InetHub(module, calls);
  h.register('tcp', 'a.example', 1, { accept(conn) { conn.write(new Uint8Array(MAX_CHUNK * 2 + 5)); } });
  module.eka2l1OnInet('open', 1, 'a.example', 1, null);
  assert.deepEqual(sizes, [MAX_CHUNK, MAX_CHUNK, 5]);
});

test('an exact name comes before a suffix, and the longest suffix before a shorter one', () => {
  const { hub: h } = hub();
  const exact = { name: 'exact' };
  const long = { name: 'long' };
  const short = { name: 'short' };
  h.registerSuffix('udp', '.arena.n-gage.com', 9090, short);
  h.registerSuffix('udp', '.mhp.arena.n-gage.com', 9090, long);
  h.register('udp', 'snap.worms.arena.n-gage.com', 9090, exact);
  assert.equal(h.find('udp', 'snap.mhp.arena.n-gage.com', 9090), long);
  assert.equal(h.find('udp', ' Snap.Worms.Arena.N-Gage.com', 9090), exact);
  assert.equal(h.find('udp', 'snap.rg.arena.n-gage.com', 9090), short);
  assert.equal(h.find('udp', 'snap.rg.arena.n-gage.com', 9091), null);
  assert.equal(h.find('tcp', 'snap.rg.arena.n-gage.com', 9090), null);
  assert.equal(h.find('udp', 'arena.n-gage.com.evil.example', 9090), null);
  h.registerSuffix('udp', '.arena.n-gage.com', 9090, null);
  assert.equal(h.find('udp', 'snap.rg.arena.n-gage.com', 9090), null);
});

test('a UDP service answers the socket the datagram came from', () => {
  const { hub: h, calls, module } = hub();
  const got = [];
  h.registerSuffix('udp', '.arena.n-gage.com', 9090, {
    datagram(peer, data) {
      got.push([peer.host, peer.port, text(data)]);
      peer.reply(`re:${text(data)}`);
    },
  });
  module.eka2l1OnInet('datagram', 4, 'snap.mhp.arena.n-gage.com', 9090, bytes('LC'));
  module.eka2l1OnInet('datagram', 4, 'snap.mhp.arena.n-gage.com', 9090, bytes('MR'));
  module.eka2l1OnInet('datagram', 4, 'elsewhere.example', 53, bytes('?'));
  assert.deepEqual(got, [['snap.mhp.arena.n-gage.com', 9090, 'LC'], ['snap.mhp.arena.n-gage.com', 9090, 'MR']]);
  assert.deepEqual(calls.log, [
    ['datagram', 4, 'snap.mhp.arena.n-gage.com', 9090, 're:LC'],
    ['datagram', 4, 'snap.mhp.arena.n-gage.com', 9090, 're:MR'],
  ]);
  const stats = h.stats();
  assert.equal(stats.datagramsFromGuest, 3);
  assert.equal(stats.datagramsToGuest, 2);
  assert.equal(stats.unanswered, 1);
  assert.equal(stats.udpSockets, 1);
});

test('a peer of a closed UDP socket answers nothing', () => {
  const { hub: h, calls, module } = hub();
  let saved = null;
  h.register('udp', 'a.example', 9, { datagram(peer) { saved = peer; } });
  module.eka2l1OnInet('datagram', 5, 'a.example', 9, bytes('x'));
  module.eka2l1OnInet('close', 5, '', 0, null);
  assert.equal(saved.reply('late'), false);
  assert.deepEqual(calls.log, []);
  assert.equal(h.stats().udpSockets, 0);
});

test('a service that throws does not stop the hub', () => {
  const { hub: h, calls, module } = hub();
  const errors = console.error;
  console.error = () => {};
  try {
    h.register('tcp', 'a.example', 1, { accept() { throw new Error('broken'); } });
    module.eka2l1OnInet('open', 1, 'a.example', 1, null);
    module.eka2l1OnInet('open', 2, 'b.example', 1, null);
  } finally {
    console.error = errors;
  }
  assert.deepEqual(calls.log, [['accept', 1, true], ['accept', 2, false]]);
  assert.equal(h.stats().errors, 1);
});

test('the attempts a game makes are told once per place', () => {
  const { hub: h, module } = hub();
  const attempts = [];
  h.onattempt = (info) => attempts.push(`${info.op} ${info.proto} ${info.host}:${info.port} ${info.served}`);
  module.eka2l1OnInet('open', 1, 'new.arena.n-gage.com', 80, null);
  module.eka2l1OnInet('open', 2, 'new.arena.n-gage.com', 80, null);
  module.eka2l1OnInet('datagram', 3, 'snap.mhp.arena.n-gage.com', 9090, bytes('a'));
  module.eka2l1OnInet('datagram', 3, 'snap.mhp.arena.n-gage.com', 9090, bytes('b'));
  assert.deepEqual(attempts, [
    'open tcp new.arena.n-gage.com:80 false',
    'datagram udp snap.mhp.arena.n-gage.com:9090 false',
  ]);
  assert.equal(h.stats().seen.find((item) => item.proto === 'tcp').times, 2);
});

test('registering checks the protocol and the port', () => {
  const { hub: h } = hub();
  assert.throws(() => h.register('sctp', 'a', 1, {}), TypeError);
  assert.throws(() => h.register('tcp', 'a', 70000, {}), RangeError);
  assert.throws(() => h.registerSuffix('udp', '.a', -1, {}), RangeError);
});

test('the emulator calls copy into its memory and pass the host as text', () => {
  const memory = new ArrayBuffer(1 << 20);
  let next = 1024;
  const seen = [];
  const module = {
    wasmMemory: { buffer: memory },
    _malloc: (size) => { const at = next; next += size; return at; },
    _free: () => {},
    lengthBytesUTF8: (value) => new TextEncoder().encode(value).length,
    stringToUTF8: (value, pointer) => {
      const encoded = new TextEncoder().encode(value);
      new Uint8Array(memory, pointer, encoded.length + 1).set([...encoded, 0]);
    },
    _eka2l1_web_inet_accept: (id, ok) => seen.push(['accept', id, ok]),
    _eka2l1_web_inet_data: (id, pointer, length) => seen.push(['data', id, text(new Uint8Array(memory, pointer, length))]),
    _eka2l1_web_inet_end: (id) => seen.push(['end', id]),
    _eka2l1_web_inet_datagram: (id, hostPointer, port, pointer, length) => {
      const raw = new Uint8Array(memory, hostPointer);
      const host = text(raw.subarray(0, raw.indexOf(0)));
      seen.push(['datagram', id, host, port, text(new Uint8Array(memory, pointer, length))]);
    },
  };
  assert.equal(hasInet(module), true);
  assert.equal(hasInet({}), false);
  const calls = emulatorCalls(module);
  calls.accept(9, true);
  calls.data(9, bytes('hello'));
  calls.end(9);
  calls.datagram(9, 'snap.mhp.arena.n-gage.com', 9090, bytes('hi'));
  assert.deepEqual(seen, [
    ['accept', 9, 1],
    ['data', 9, 'hello'],
    ['end', 9],
    ['datagram', 9, 'snap.mhp.arena.n-gage.com', 9090, 'hi'],
  ]);
});
