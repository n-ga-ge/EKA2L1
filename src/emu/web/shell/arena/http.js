// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// A small HTTP/1.1 server over one guest TCP connection of the page's socket
// hub (inet.js): the guest connects, `accept(conn)` takes the connection, and
// every request is handed to one handler, which answers with a status, headers
// and a body. Used by community.js for the N-Gage Arena's web services.
//
// conn (from inet.js): { host, port, write(bytes), end(), onread, onend }
//
// What it understands of a request: the request line (a path may carry a
// `;jsessionid=...` matrix part and a `?query`), headers (lines ending in CRLF,
// or LF alone), a body by Content-Length or chunked transfer coding, and
// `Expect: 100-continue` (the Arena SDK of 2005 waits for the interim answer
// before it sends a SOAP body: ngage-arena, games/high_seize/protocol.md).
// Requests that arrive together are answered in order.
//
// Keep-alive: the Arena's servers that worked with the real clients answered
// with HTTP/1.0 and closed the connection after every answer (ngage-arena's
// community/server.py), so that is the default. With { keepAlive: true } a
// request that does not ask for a close is answered with HTTP/1.1 and the
// connection stays open for the next one.
//
// handler(request) returns (or resolves to) a response:
//   request  = { method, target, path, matrix, query, version, headers, body, host, port }
//              headers: lower-case names; body: Uint8Array; host/port: what the
//              guest connected to
//   response = { status, reason?, headers?: { Name: value }, body?: Uint8Array | string }

import { concat, utf8, text } from './bytes.js';

const REASONS = {
    100: 'Continue', 200: 'OK', 204: 'No Content', 400: 'Bad Request', 401: 'Unauthorized',
    403: 'Forbidden', 404: 'Not Found', 405: 'Method Not Allowed', 411: 'Length Required',
    413: 'Payload Too Large', 417: 'Expectation Failed', 500: 'Internal Server Error',
    501: 'Not Implemented', 505: 'HTTP Version Not Supported',
};

class BadRequest extends Error {
    constructor(status, message) {
        super(message);
        this.status = status;
    }
}

// Where a header block ends: the offset after the empty line, or -1.
function headerEnd(buffer) {
    for (let i = 0; i + 1 < buffer.length; i++) {
        if (buffer[i] === 10) {
            if (buffer[i + 1] === 10) {
                return i + 2;
            }
            if (buffer[i + 1] === 13 && buffer[i + 2] === 10) {
                return i + 3;
            }
        }
    }
    return -1;
}

export function parseHead(bytes) {
    const lines = text(bytes).split(/\r?\n/);
    const [method, target, version] = lines[0].split(' ').filter(Boolean);
    if (!method || !target || !/^HTTP\/1\.[01]$/.test(version || '')) {
        throw new BadRequest(400, 'bad request line');
    }
    const headers = {};
    for (const line of lines.slice(1)) {
        if (!line) {
            continue;
        }
        const colon = line.indexOf(':');
        if (colon <= 0) {
            throw new BadRequest(400, 'bad header line');
        }
        const name = line.slice(0, colon).trim().toLowerCase();
        const value = line.slice(colon + 1).trim();
        headers[name] = name in headers ? headers[name] + ', ' + value : value;
    }
    let rest = target;
    try {
        rest = new URL(target).pathname + new URL(target).search; // an absolute target (a proxy request)
    } catch {
        // the usual origin-form target
    }
    const queryAt = rest.indexOf('?');
    const query = queryAt >= 0 ? rest.slice(queryAt + 1) : '';
    const beforeQuery = queryAt >= 0 ? rest.slice(0, queryAt) : rest;
    const matrixAt = beforeQuery.indexOf(';');
    return {
        method: method.toUpperCase(),
        target,
        path: matrixAt >= 0 ? beforeQuery.slice(0, matrixAt) : beforeQuery,
        matrix: matrixAt >= 0 ? beforeQuery.slice(matrixAt + 1) : '',
        query,
        version,
        headers,
    };
}

// Decodes a chunked body at the start of `buffer`: { body, used } or null when
// it is not complete yet.
export function parseChunked(buffer, limit) {
    const parts = [];
    let at = 0;
    let size = 0;
    for (;;) {
        const lineEnd = buffer.indexOf(10, at);
        if (lineEnd < 0) {
            return null;
        }
        const line = text(buffer.subarray(at, lineEnd)).trim();
        const length = parseInt(line.split(';')[0], 16);
        if (!/^[0-9a-fA-F]+/.test(line) || !Number.isFinite(length)) {
            throw new BadRequest(400, 'bad chunk size');
        }
        at = lineEnd + 1;
        if (length === 0) {
            // trailers until an empty line
            for (;;) {
                const end = buffer.indexOf(10, at);
                if (end < 0) {
                    return null;
                }
                const trailer = text(buffer.subarray(at, end)).trim();
                at = end + 1;
                if (!trailer) {
                    return { body: concat(...parts), used: at };
                }
            }
        }
        size += length;
        if (size > limit) {
            throw new BadRequest(413, 'body too large');
        }
        if (buffer.length < at + length + 1) {
            return null;
        }
        parts.push(buffer.slice(at, at + length));
        at += length;
        if (buffer[at] === 13) {
            at++;
        }
        if (at >= buffer.length) {
            return null;
        }
        if (buffer[at] !== 10) {
            throw new BadRequest(400, 'bad chunk end');
        }
        at++;
    }
}

export class HttpServer {
    constructor({ handler, keepAlive = false, log = () => {}, maxHeader = 16384, maxBody = 262144 } = {}) {
        this.handler = handler;
        this.keepAlive = keepAlive;
        this.log = log;
        this.maxHeader = maxHeader;
        this.maxBody = maxBody;
        this.stats = { connections: 0, requests: 0, errors: 0 };
    }

    accept(conn) {
        this.stats.connections++;
        new HttpConnection(this, conn);
    }
}

class HttpConnection {
    constructor(server, conn) {
        this.server = server;
        this.conn = conn;
        this.buffer = new Uint8Array(0);
        this.head = null;        // the request whose body is awaited
        this.continued = false;  // 100 Continue sent for it
        this.queue = [];         // complete requests not answered yet
        this.busy = false;
        this.closed = false;     // our side ended
        this.peerEnded = false;  // the guest closed its side
        this.first = true;
        conn.onread = (bytes) => this.read(bytes);
        conn.onend = () => {
            this.peerEnded = true;
            if (!this.busy && !this.queue.length) {
                this.close();
            }
        };
    }

    read(bytes) {
        if (this.closed) {
            return;
        }
        if (this.first && bytes.length && bytes[0] === 0x16) {
            // A TLS ClientHello: the guest wants HTTPS on this port.
            this.server.log('http: TLS handshake from the guest to ' + this.conn.host + ':' + this.conn.port +
                ' (HTTPS is not answered)');
            this.close();
            return;
        }
        this.first = false;
        this.buffer = this.buffer.length ? concat(this.buffer, bytes) : Uint8Array.from(bytes);
        try {
            this.parse();
        } catch (error) {
            this.server.stats.errors++;
            const status = error instanceof BadRequest ? error.status : 400;
            this.server.log('http: ' + error.message);
            this.queue.push({ error: status });
            this.buffer = new Uint8Array(0);
            this.pump();
        }
    }

    parse() {
        for (;;) {
            if (!this.head) {
                const end = headerEnd(this.buffer);
                if (end < 0) {
                    if (this.buffer.length > this.server.maxHeader) {
                        throw new BadRequest(413, 'header too large');
                    }
                    return;
                }
                this.head = parseHead(this.buffer.subarray(0, end));
                this.buffer = this.buffer.slice(end);
                this.continued = false;
                const coding = (this.head.headers['transfer-encoding'] || '').toLowerCase();
                if (coding && coding !== 'identity') {
                    if (!coding.split(',').map((s) => s.trim()).includes('chunked')) {
                        throw new BadRequest(501, 'unknown transfer coding ' + coding);
                    }
                    this.head.chunked = true;
                } else {
                    const length = this.head.headers['content-length'];
                    if (length !== undefined && !/^\d+$/.test(length)) {
                        throw new BadRequest(400, 'bad content length');
                    }
                    this.head.length = length === undefined ? 0 : Number(length);
                    if (this.head.length > this.server.maxBody) {
                        throw new BadRequest(413, 'body too large');
                    }
                }
                const expect = (this.head.headers.expect || '').toLowerCase();
                if (expect && expect !== '100-continue') {
                    throw new BadRequest(417, 'unknown expectation ' + expect);
                }
            }
            let body;
            if (this.head.chunked) {
                const done = parseChunked(this.buffer, this.server.maxBody);
                if (done) {
                    body = done.body;
                    this.buffer = this.buffer.slice(done.used);
                }
            } else if (this.buffer.length >= this.head.length) {
                body = this.buffer.slice(0, this.head.length);
                this.buffer = this.buffer.slice(this.head.length);
            }
            if (!body) {
                if (!this.continued && (this.head.headers.expect || '').toLowerCase() === '100-continue') {
                    this.continued = true;
                    this.conn.write(utf8('HTTP/1.1 100 Continue\r\n\r\n'));
                }
                return;
            }
            const request = { ...this.head, body, host: this.conn.host, port: this.conn.port };
            delete request.chunked;
            delete request.length;
            this.head = null;
            this.queue.push({ request });
            this.pump();
        }
    }

    async pump() {
        if (this.busy) {
            return;
        }
        this.busy = true;
        while (this.queue.length && !this.closed) {
            const item = this.queue.shift();
            if (item.error) {
                this.respond({ method: 'GET', version: 'HTTP/1.0', headers: {} }, { status: item.error }, true);
                break;
            }
            const { request } = item;
            this.server.stats.requests++;
            let response;
            try {
                response = await this.server.handler(request);
            } catch (error) {
                this.server.stats.errors++;
                this.server.log('http: ' + request.method + ' ' + request.path + ' failed: ' +
                    (error && error.message || error));
                response = { status: 500 };
            }
            const wantsClose = (request.headers.connection || '').toLowerCase().includes('close') ||
                (request.version === 'HTTP/1.0' &&
                    !(request.headers.connection || '').toLowerCase().includes('keep-alive'));
            const close = !this.server.keepAlive || wantsClose;
            this.respond(request, response || { status: 404 }, close);
            if (close) {
                break;
            }
        }
        this.busy = false;
        if (this.peerEnded && !this.closed && !this.queue.length) {
            this.close();
        }
    }

    respond(request, response, close) {
        if (this.closed) {
            return;
        }
        const status = response.status || 200;
        let body = response.body ?? new Uint8Array(0);
        if (typeof body === 'string') {
            body = utf8(body);
        }
        const version = close ? 'HTTP/1.0' : 'HTTP/1.1';
        let head = version + ' ' + status + ' ' + (response.reason || REASONS[status] || 'Unknown') + '\r\n';
        const headers = { ...(response.headers || {}) };
        headers['Content-Length'] = String(body.length);
        headers.Connection = close ? 'close' : 'keep-alive';
        for (const [name, value] of Object.entries(headers)) {
            for (const one of Array.isArray(value) ? value : [value]) {
                head += name + ': ' + one + '\r\n';
            }
        }
        head += '\r\n';
        this.conn.write(request.method === 'HEAD' || !body.length ? utf8(head) : concat(utf8(head), body));
        if (close) {
            this.close();
        }
    }

    close() {
        if (!this.closed) {
            this.closed = true;
            this.conn.end();
        }
    }
}
