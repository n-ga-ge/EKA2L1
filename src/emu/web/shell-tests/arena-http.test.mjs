// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// shell/arena/http.js: requests split across reads, Content-Length and chunked
// bodies, Expect: 100-continue, pipelined requests with keep-alive, the closing
// default, and a TLS handshake on the plain port.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { HttpServer, parseHead } from '../shell/arena/http.js';

const ascii = (s) => new TextEncoder().encode(s);
const flush = () => new Promise((resolve) => setImmediate(resolve));

// A guest TCP connection as inet.js hands it to a service.
function connection(host = 'new.arena.n-gage.com', port = 80) {
    const conn = {
        host, port, written: '', ended: false, onread: null, onend: null,
        write(bytes) { this.written += new TextDecoder().decode(bytes); },
        end() { this.ended = true; },
    };
    return conn;
}

function echoServer(options = {}) {
    const seen = [];
    const server = new HttpServer({
        handler: (request) => {
            seen.push(request);
            return { status: 200, headers: { 'Content-Type': 'text/plain' },
                body: request.method + ' ' + request.path + ' ' + new TextDecoder().decode(request.body) };
        },
        ...options,
    });
    return { server, seen };
}

test('a request split across reads, answered and closed (the default)', async () => {
    const { server, seen } = echoServer();
    const conn = connection();
    server.accept(conn);
    const request = 'POST /ngi/axis/services/NGICommunity;jsessionid=abc?x=1 HTTP/1.1\r\nHost: new.arena.n-gage.com\r\n' +
        'Content-Length: 5\r\n\r\nhello';
    for (let i = 0; i < request.length; i += 7) {
        conn.onread(ascii(request.slice(i, i + 7)));
    }
    await flush();
    assert.equal(seen.length, 1);
    assert.equal(seen[0].path, '/ngi/axis/services/NGICommunity');
    assert.equal(seen[0].matrix, 'jsessionid=abc');
    assert.equal(seen[0].query, 'x=1');
    assert.equal(seen[0].headers.host, 'new.arena.n-gage.com');
    assert.match(conn.written, /^HTTP\/1\.0 200 OK\r\n/);
    assert.match(conn.written, /Content-Length: 42\r\n/);
    assert.match(conn.written, /Connection: close\r\n\r\nPOST \/ngi\/axis\/services\/NGICommunity hello$/);
    assert.ok(conn.ended);
});

test('Expect: 100-continue gets the interim answer before the body comes', async () => {
    const { server, seen } = echoServer();
    const conn = connection();
    server.accept(conn);
    conn.onread(ascii('POST /a HTTP/1.1\r\nContent-Length: 3\r\nExpect: 100-continue\r\n\r\n'));
    await flush();
    assert.equal(conn.written, 'HTTP/1.1 100 Continue\r\n\r\n');
    assert.equal(seen.length, 0);
    conn.onread(ascii('abc'));
    await flush();
    assert.equal(seen.length, 1);
    assert.match(conn.written, /HTTP\/1\.1 100 Continue\r\n\r\nHTTP\/1\.0 200 OK/);
});

test('a chunked body with an extension and a trailer', async () => {
    const { server, seen } = echoServer();
    const conn = connection();
    server.accept(conn);
    conn.onread(ascii('POST /c HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n4;x=y\r\nWiki\r\n5\r\n'));
    conn.onread(ascii('pedia\r\n0\r\nX-Trailer: 1\r\n\r\n'));
    await flush();
    assert.equal(new TextDecoder().decode(seen[0].body), 'Wikipedia');
});

test('keep-alive answers pipelined requests in order and leaves the connection open', async () => {
    let release;
    const gate = new Promise((resolve) => { release = resolve; });
    const server = new HttpServer({
        keepAlive: true,
        handler: async (request) => {
            if (request.path === '/slow') {
                await gate;
            }
            return { status: 200, body: request.path };
        },
    });
    const conn = connection();
    server.accept(conn);
    conn.onread(ascii('GET /slow HTTP/1.1\r\nHost: a\r\n\r\nGET /fast HTTP/1.1\r\nHost: a\r\n\r\n'));
    await flush();
    assert.equal(conn.written, '');
    release();
    await flush();
    await flush();
    const answers = conn.written.split(/(?=HTTP\/1\.1 200)/);
    assert.equal(answers.length, 2);
    assert.match(answers[0], /\/slow$/);
    assert.match(answers[1], /\/fast$/);
    assert.match(answers[0], /Connection: keep-alive/);
    assert.equal(conn.ended, false);
    conn.onread(ascii('GET /last HTTP/1.1\r\nConnection: close\r\n\r\n'));
    await flush();
    assert.match(conn.written, /HTTP\/1\.0 200 OK[^]*\/last$/);
    assert.ok(conn.ended);
});

test('HEAD gets the headers without the body; a TLS handshake is closed', async () => {
    const { server } = echoServer();
    const conn = connection();
    server.accept(conn);
    conn.onread(ascii('HEAD /x HTTP/1.1\r\n\r\n'));
    await flush();
    assert.match(conn.written, /Content-Length: 8\r\nConnection: close\r\n\r\n$/);
    const logs = [];
    const tls = new HttpServer({ handler: () => ({ status: 200 }), log: (line) => logs.push(line) });
    const secure = connection('new.arena.n-gage.com', 443);
    tls.accept(secure);
    secure.onread(Uint8Array.from([0x16, 0x03, 0x01, 0x00, 0x10]));
    assert.ok(secure.ended);
    assert.match(logs[0], /TLS/);
});

test('malformed requests get 400; the guest closing first ends our side', async () => {
    const { server } = echoServer();
    const conn = connection();
    server.accept(conn);
    conn.onread(ascii('NONSENSE\r\n\r\n'));
    await flush();
    assert.match(conn.written, /^HTTP\/1\.0 400 Bad Request/);
    assert.ok(conn.ended);
    const other = connection();
    server.accept(other);
    other.onend();
    assert.ok(other.ended);
    assert.deepEqual(parseHead(ascii('GET http://h/p;m?q HTTP/1.1\r\nA: 1\r\nA: 2\r\n')).headers, { a: '1, 2' });
});
