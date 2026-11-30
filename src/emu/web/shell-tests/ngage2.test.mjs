// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// ngageFile(): the game file inside an N-Gage 2.0 game's zip, and what kind
// of file it is (a .n-gage file, or a phone game's .sisx installer).

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { ngageFile, startsBeside } from '../shell/ngage2.js';

// A zip of one stored file, as tools/games/pack.py writes it.
function storedZip(name, content) {
  const nameBytes = new TextEncoder().encode(name);
  const header = new Uint8Array(30 + nameBytes.length);
  const view = new DataView(header.buffer);
  view.setUint32(0, 0x04034b50, true);
  view.setUint16(4, 20, true);
  view.setUint16(8, 0, true); // stored
  view.setUint32(18, content.length, true);
  view.setUint32(22, content.length, true);
  view.setUint16(26, nameBytes.length, true);
  header.set(nameBytes, 30);
  return new Blob([header, content]);
}

const source = (blob) => ({ blob: async () => blob });

test('a zip of a .n-gage file gives that file as kind n-gage', async () => {
  const content = new TextEncoder().encode('Content-Type: multipart/mixed; boundary="KBoundary";');
  const file = await ngageFile(source(storedZip('game.n-gage', content)));
  assert.equal(file.kind, 'n-gage');
  assert.equal(file.bytes, content.length);
  assert.deepEqual(new Uint8Array(await (await file.blob()).arrayBuffer()), content);
});

test('a zip of a .sisx file gives that file as kind sisx', async () => {
  const content = new Uint8Array([0x7a, 0x1a, 0x20, 0x10, 0, 0, 0, 0, 0x35, 0x75, 0x01, 0x20]);
  const file = await ngageFile(source(storedZip('asphalt-4-elite-racing.sisx', content)));
  assert.equal(file.kind, 'sisx');
  assert.deepEqual(new Uint8Array(await (await file.blob()).arrayBuffer()), content);
});

test('a file that is not a zip is taken as the .n-gage file itself', async () => {
  const blob = new Blob(['Content-Type: multipart/mixed; and more than thirty bytes of it']);
  const file = await ngageFile(source(blob));
  assert.equal(file.kind, 'n-gage');
  assert.equal(file.bytes, blob.size);
});

test('a zip of anything else is refused', async () => {
  await assert.rejects(ngageFile(source(storedZip('readme.txt', new Uint8Array(40)))), /not an N-Gage 2\.0 game/);
});

test('games start beside the N-Gage application, except those listed to start alone', () => {
  assert.equal(startsBeside('0x2000AFBA'), true); // Pro Series Golf
  assert.equal(startsBeside(0x2000afe5), false); // Block Breaker Deluxe
  assert.equal(startsBeside('0x2000AFE5'), false); // as the emulator writes it
});
