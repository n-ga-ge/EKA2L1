// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Stand-ins for libraries an older S60 3rd Edition game links to and the
// Nokia 5320 (Feature Pack 2) does not have.
//
// Asphalt 4: Elite Racing came as Gameloft's own installer for Feature Pack 1
// phones (N95, N81, N73), and its executable links to bteng.dll, the
// Bluetooth engine of those phones; Feature Pack 2 split it into other
// libraries. Without it the loader refuses the executable. The game uses the
// library only for Bluetooth (three of its functions), so a library whose
// every export returns 0 is enough: the settings object it asks for comes
// back null and the game goes on without Bluetooth.
//
// stubLibrary() writes such a library: a minimal EKA2 E32 image (uncompressed,
// V header, no imports, no data) whose exports all point at
// `mov r0, #0; bx lr`. The page writes it to E:\sys\bin before it starts a
// phone game installed from a .sisx; the loader looks on the game's own drive
// first.

// The libraries a Feature Pack 1 game may need: name, UID3, export count
// (at least the highest ordinal a game imports).
export const FP1_LIBRARIES = [
  { name: 'bteng.dll', uid3: 0x10005952, exports: 64 },
];

// CRC-CCITT as Symbian's Mem::Crc computes it (polynomial 0x1021, from 0).
function crc16(bytes) {
  let crc = 0;
  for (const byte of bytes) {
    crc ^= byte << 8;
    for (let bit = 0; bit < 8; bit++) crc = ((crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1) & 0xffff;
  }
  return crc;
}

// TCheckedUid: the CRC of the odd bytes of the three UIDs in the high half,
// of the even bytes in the low half. The loader refuses an image without it.
export function uidChecksum(uid1, uid2, uid3) {
  const raw = new Uint8Array(12);
  const view = new DataView(raw.buffer);
  view.setUint32(0, uid1, true);
  view.setUint32(4, uid2, true);
  view.setUint32(8, uid3, true);
  const even = raw.filter((_, i) => i % 2 === 0);
  const odd = raw.filter((_, i) => i % 2 === 1);
  return ((crc16(odd) << 16) | crc16(even)) >>> 0;
}

const HEADER = 0x9c; // E32ImageHeaderV

export function stubLibrary(uid3, exports) {
  const codeSize = 8 + 4 * exports; // the two instructions, then the export directory
  const image = new Uint8Array(HEADER + codeSize);
  const view = new DataView(image.buffer);
  const put = (at, value) => view.setUint32(at, value >>> 0, true);
  const uid1 = 0x10000079; // KDynamicLibraryUid
  const uid2 = 0x1000008d; // KSharedLibraryUid
  put(0x00, uid1);
  put(0x04, uid2);
  put(0x08, uid3);
  put(0x0c, uidChecksum(uid1, uid2, uid3));
  put(0x10, 0x434f5045); // 'EPOC'
  put(0x18, 0x000a0000); // module version 10.0
  view.setUint8(0x20, 2); // tools version 2.1
  view.setUint8(0x21, 1);
  // A DLL, its entry point not called, EABI, EKA2 entry point, V header.
  put(0x2c, 0x01 | 0x02 | 0x08 | 0x20 | (2 << 24));
  put(0x30, codeSize); // code
  put(0x58, HEADER + 8); // export directory: right after the code
  put(0x5c, exports);
  put(0x60, codeSize); // text
  put(0x64, HEADER); // code offset
  view.setUint16(0x78, 0x15e, true); // EPriorityForeground
  view.setUint16(0x7a, 0x2001, true); // ARMv5
  put(0x7c, image.length); // uncompressed size
  put(0x80, uid3); // secure ID
  put(0x88, 0xffffffff); // capabilities: all, as a library must have at least its loader's
  put(0x8c, 0xffffffff);
  put(HEADER, 0xe3a00000); // mov r0, #0
  put(HEADER + 4, 0xe12fff1e); // bx lr
  // Every export is at offset 0 of the code (the directory is already zero).
  return image;
}
