// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// shell/arena/crypto.js: SHA-1 and Blowfish against published test vectors
// (FIPS 180 examples; Eric Young's Blowfish ECB and variable-key vectors), and
// a SNAP-SWAN vector computed with Python's `cryptography` package.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { sha1, Blowfish } from '../shell/arena/crypto.js';

const hex = (bytes) => Buffer.from(bytes).toString('hex');
const bytes = (h) => Uint8Array.from(Buffer.from(h, 'hex'));
const ascii = (s) => new TextEncoder().encode(s);

test('SHA-1 of the FIPS examples', () => {
    assert.equal(hex(sha1(ascii('abc'))), 'a9993e364706816aba3e25717850c26c9cd0d89d');
    assert.equal(hex(sha1(ascii('abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq'))),
        '84983e441c3bd26ebaae4aa1f95129e5e54670f1');
    assert.equal(hex(sha1(new Uint8Array(0))), 'da39a3ee5e6b4b0d3255bfef95601890afd80709');
    assert.equal(hex(sha1(ascii('a'.repeat(1000)))), '291e9a6c66994949b57ba5e650361e98fc36b1ba');
});

test('Blowfish ECB vectors', () => {
    assert.equal(hex(new Blowfish(bytes('0000000000000000')).encrypt(bytes('0000000000000000'))), '4ef997456198dd78');
    assert.equal(hex(new Blowfish(bytes('ffffffffffffffff')).encrypt(bytes('ffffffffffffffff'))), '51866fd5b85ecb8a');
    assert.equal(hex(new Blowfish(bytes('0123456789abcdef')).encrypt(bytes('1111111111111111'))), '61f9c3802281b096');
});

test('Blowfish with keys of other lengths (the 9 bytes of SNAP-SWAN cycle)', () => {
    const key = bytes('f0e1d2c3b4a5968778695a4b3c2d1e0f0011223344556677');
    const plain = bytes('fedcba9876543210');
    assert.equal(hex(new Blowfish(key.subarray(0, 1)).encrypt(plain)), 'f9ad597c49db005e');
    assert.equal(hex(new Blowfish(key.subarray(0, 4)).encrypt(plain)), 'be1e639408640f05');
    assert.equal(hex(new Blowfish(key.subarray(0, 9)).encrypt(plain)), '15750e7a4f4ec577');
    assert.equal(hex(new Blowfish('SNAP-SWAN').encrypt(ascii('n-ga.ge!01234567'))), '8ea2830e1b346bede0961c787695f4ef');
});

test('Blowfish pads to whole blocks and decrypts back', () => {
    const cipher = new Blowfish(sha1(ascii('secret')));
    const sealed = cipher.encrypt(ascii('thirteen char'));
    assert.equal(sealed.length, 16);
    assert.equal(new TextDecoder().decode(cipher.decrypt(sealed).subarray(0, 13)), 'thirteen char');
    assert.throws(() => cipher.decrypt(new Uint8Array(5)));
});
