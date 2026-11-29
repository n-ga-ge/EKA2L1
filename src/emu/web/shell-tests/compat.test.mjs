// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// compat.js: the stand-in libraries for older S60 3rd Edition games.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { FP1_LIBRARIES, stubLibrary, uidChecksum } from '../shell/compat.js';

test('the UID checksum is the one Symbian writes', () => {
  // The header of Asphalt 4's asphalt4_full.exe: UIDs 0x1000007A 0x100039CE 0x20017535.
  assert.equal(uidChecksum(0x1000007a, 0x100039ce, 0x20017535), 0x4b693821);
});

test('a stand-in library is an EKA2 DLL whose every export returns 0', () => {
  const image = stubLibrary(0x10005952, 64);
  const view = new DataView(image.buffer);
  const u32 = (at) => view.getUint32(at, true);
  assert.equal(u32(0), 0x10000079);
  assert.equal(u32(8), 0x10005952);
  assert.equal(u32(12), uidChecksum(0x10000079, 0x1000008d, 0x10005952));
  assert.equal(u32(0x10), 0x434f5045);
  assert.equal(u32(0x1c), 0, 'not compressed');
  assert.equal((u32(0x2c) >> 24) & 0xf, 2, 'V header');
  assert.equal(u32(0x2c) & 1, 1, 'a DLL');
  const code = u32(0x64);
  assert.equal(code, 0x9c);
  assert.equal(u32(code), 0xe3a00000);
  assert.equal(u32(code + 4), 0xe12fff1e);
  assert.equal(u32(0x5c), 64);
  const directory = u32(0x58);
  assert.ok(directory >= code && directory + 4 * 64 <= code + u32(0x30), 'the export directory is inside the code');
  for (let i = 0; i < 64; i++) assert.equal(u32(directory + 4 * i), 0);
  assert.equal(image.length, u32(0x7c));
});

test('bteng.dll covers the ordinals Asphalt 4 imports', () => {
  const bteng = FP1_LIBRARIES.find((library) => library.name === 'bteng.dll');
  assert.ok(bteng.exports >= 48);
});
