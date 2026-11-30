// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Byte helpers shared by the Arena modules: text in and out of Uint8Arrays,
// fixed-size zero-terminated names, joining, and a hex dump for logs.

const encoder = new TextEncoder();
const decoder = new TextDecoder();

export function utf8(text) {
    return encoder.encode(text);
}

export function text(bytes) {
    return decoder.decode(bytes);
}

// Latin-1: one byte per character, as the Arena's fixed name fields hold.
export function latin1(bytes) {
    let out = '';
    for (const b of bytes) {
        out += String.fromCharCode(b);
    }
    return out;
}

// A zero-terminated name in a field of `size` bytes (the rest is ignored).
export function readName(bytes, offset, size) {
    const end = Math.min(bytes.length, offset + size);
    let stop = offset;
    while (stop < end && bytes[stop]) {
        stop++;
    }
    return latin1(bytes.subarray(offset, stop));
}

// A name written into a zeroed field of `size` bytes; it keeps at least one zero.
export function nameField(name, size) {
    const out = new Uint8Array(size);
    for (let i = 0; i < name.length && i < size - 1; i++) {
        out[i] = name.charCodeAt(i) & 0xff;
    }
    return out;
}

export function concat(...parts) {
    const out = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
    let at = 0;
    for (const part of parts) {
        out.set(part, at);
        at += part.length;
    }
    return out;
}

// Big-endian 32-bit words, as SNAP sends them.
export function words(...values) {
    const out = new Uint8Array(values.length * 4);
    const view = new DataView(out.buffer);
    values.forEach((v, i) => view.setUint32(i * 4, v >>> 0));
    return out;
}

export function be32(bytes, offset) {
    return ((bytes[offset] << 24) | (bytes[offset + 1] << 16) | (bytes[offset + 2] << 8) | bytes[offset + 3]) >>> 0;
}

export function be16(bytes, offset) {
    return (bytes[offset] << 8) | bytes[offset + 1];
}

export function fourcc(code) {
    return ((code.charCodeAt(0) << 24) | (code.charCodeAt(1) << 16) | (code.charCodeAt(2) << 8) |
        code.charCodeAt(3)) >>> 0;
}

export function fourccText(value) {
    return String.fromCharCode(value >>> 24, (value >>> 16) & 0xff, (value >>> 8) & 0xff, value & 0xff);
}

export function hex(bytes, limit = 64) {
    let out = '';
    for (let i = 0; i < bytes.length && i < limit; i++) {
        out += bytes[i].toString(16).padStart(2, '0');
    }
    return bytes.length > limit ? out + '...' : out;
}

// Random bytes from the page's (or Node's) crypto; Math.random only as a last resort.
export function randomBytes(count) {
    const out = new Uint8Array(count);
    if (globalThis.crypto?.getRandomValues) {
        globalThis.crypto.getRandomValues(out);
    } else {
        for (let i = 0; i < count; i++) {
            out[i] = Math.floor(Math.random() * 256);
        }
    }
    return out;
}
