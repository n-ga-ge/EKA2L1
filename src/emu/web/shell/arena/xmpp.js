// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The N-Gage Arena's Jabber server (SegaChat), answered by the page: the
// N-Gage 2.0 application and the games keep a connection to
// imps.arena.n-gage.com:5222 for their login, presence, friends and messages,
// and the older Arena SDK (sc_lib) sends its score reports and leaderboard
// questions over it as messages to reporter@ and retrieval@.
//
// What is answered (sources in README.md next to this file):
//   stream            the server's stream header, without SASL or TLS features
//   jabber:iq:auth    get: the fields (username, password, resource; no digest,
//                     so the client sends its password field as it is); set:
//                     accepted for every name. The SNAP SDK puts the lower-case
//                     hex SHA-1 of the password there (ngage-arena
//                     accounts/store.py), which snap.js may use as the key of
//                     its login challenge: onLogin(name, password) hands it on.
//   jabber:iq:roster  get: an empty roster; set: accepted
//   offline messages  disco#items of http://jabber.org/protocol/offline: count 0;
//                     fetch and purge: accepted
//   jabber:iq:browse  a user entry for any name asked for (Add friend goes on)
//   presence          kept as the player's; no friends to pass it to
//   message           a score report or leaderboard question (id
//                     segachat_retrieve_req or segachat_send_event) gets a
//                     segachat_retrieve_resp with a CSV answer (confirmed,
//                     empty boards); chat is dropped (no friends here)
//   any other iq      error 501
// Friends and chat between the players of one site room are not built.

import { XmlStream, escapeAttr, escapeText } from './xml.js';
import { utf8, randomBytes, hex } from './bytes.js';

export const XMPP_HOST = 'imps.arena.n-gage.com';
export const XMPP_PORT = 5222;
const DEFAULT_DOMAIN = 'ngage-auth';

function attr(name, value) {
    return value === undefined || value === null ? '' : ' ' + name + '="' + escapeAttr(value) + '"';
}

export class Xmpp {
    // options: log(message); onLogin(name, password); domain (when the stream names none)
    constructor({ log = () => {}, onLogin = () => {}, domain = DEFAULT_DOMAIN } = {}) {
        this.log = log;
        this.onLogin = onLogin;
        this.domain = domain;
        this.connections = new Set();
        this.trace = [];
        this.counters = { connections: 0, stanzas: 0, logins: 0 };
    }

    register(hub) {
        hub.register('tcp', XMPP_HOST, XMPP_PORT, this);
    }

    stats() {
        return { ...this.counters, open: this.connections.size, last: this.trace.slice(-10) };
    }

    accept(conn) {
        this.counters.connections++;
        const connection = new XmppConnection(this, conn);
        this.connections.add(connection);
    }

    note(entry) {
        this.trace.push(entry);
        if (this.trace.length > 200) {
            this.trace.shift();
        }
    }
}

class XmppConnection {
    constructor(server, conn) {
        this.server = server;
        this.conn = conn;
        this.decoder = new TextDecoder();
        this.stream = new XmlStream();
        this.domain = server.domain;
        this.user = '';
        this.resource = '';
        this.presence = null;
        this.closed = false;
        conn.onread = (bytes) => this.read(bytes);
        conn.onend = () => this.close(false);
    }

    send(value) {
        if (!this.closed) {
            this.conn.write(utf8(value));
        }
    }

    close(sayGoodbye) {
        if (this.closed) {
            return;
        }
        if (sayGoodbye) {
            this.send('</stream:stream>');
        }
        this.closed = true;
        this.server.connections.delete(this);
        this.conn.end();
    }

    read(bytes) {
        if (this.closed) {
            return;
        }
        let events;
        try {
            events = this.stream.feed(this.decoder.decode(bytes, { stream: true }));
        } catch (error) {
            this.server.log('xmpp: ' + error.message);
            this.send('<stream:error><xml-not-well-formed xmlns="urn:ietf:params:xml:ns:xmpp-streams"/></stream:error>');
            this.close(true);
            return;
        }
        for (const event of events) {
            if (event.kind === 'open') {
                this.open(event.element);
            } else if (event.kind === 'stanza') {
                this.server.counters.stanzas++;
                this.stanza(event.element);
            } else {
                this.close(true);
                return;
            }
        }
    }

    open(element) {
        if (element.local !== 'stream') {
            this.close(false);
            return;
        }
        const to = element.attrs.to;
        if (to && /^[A-Za-z0-9.-]{1,253}$/.test(to)) {
            this.domain = to;
        }
        this.send("<?xml version='1.0'?><stream:stream xmlns='jabber:client' " +
            "xmlns:stream='http://etherx.jabber.org/streams' id='" + hex(randomBytes(8), 16) +
            "' from='" + this.domain + "'>");
    }

    jid(name) {
        return name + '@' + this.domain + (this.resource ? '/' + this.resource : '');
    }

    stanza(node) {
        const id = node.attrs.id;
        const type = node.attrs.type || '';
        this.server.note({ tag: node.local, type, id: id || '', to: node.attrs.to || '' });
        if (node.local === 'iq') {
            if (type === 'result' || type === 'error') {
                return;
            }
            const query = node.children[0];
            const ns = query?.ns || '';
            if (ns === 'jabber:iq:auth') {
                return this.auth(node, query);
            }
            if (ns === 'jabber:iq:roster') {
                this.send('<iq type="result"' + attr('id', id) + '>' +
                    (type === 'get' ? '<query xmlns="jabber:iq:roster"/>' : '') + '</iq>');
                return;
            }
            if (ns === 'http://jabber.org/protocol/disco#items') {
                const node2 = query.attrs.node || '';
                this.send('<iq type="result"' + attr('id', id) + '><query xmlns="http://jabber.org/protocol/disco#items"' +
                    attr('node', node2) + (node2 === 'http://jabber.org/protocol/offline' ? ' count="0"' : '') +
                    '/></iq>');
                return;
            }
            if (ns === 'http://jabber.org/protocol/offline') {
                this.send('<iq type="result"' + attr('id', id) + '/>');
                return;
            }
            if (ns === 'jabber:iq:browse' && type === 'get' && node.attrs.to) {
                const to = node.attrs.to;
                const name = to.split('@')[0];
                this.send('<iq type="result"' + attr('id', id) + attr('from', to) + '><user xmlns="jabber:iq:browse"' +
                    attr('jid', to) + attr('name', name) + '/></iq>');
                return;
            }
            this.server.log('xmpp: unanswered iq ' + (query ? query.local + ' ' + ns : '(empty)'));
            this.send('<iq type="error"' + attr('id', id) + '><error code="501">Not implemented</error></iq>');
            return;
        }
        if (node.local === 'presence') {
            if (!node.attrs.to && (type === '' || type === 'unavailable')) {
                this.presence = type === 'unavailable' ? null : node;
            }
            return;
        }
        if (node.local === 'message') {
            if (id === 'segachat_retrieve_req' || id === 'segachat_send_event') {
                this.send(retrieveResponse(node));
            }
            return;
        }
        this.server.log('xmpp: ignored <' + node.local + '>');
    }

    auth(node, query) {
        const id = node.attrs.id;
        const values = {};
        for (const c of query.children) {
            values[c.local] = c.text;
        }
        if (node.attrs.type === 'get') {
            this.send('<iq type="result"' + attr('id', id) + '><query xmlns="jabber:iq:auth"><username>' +
                escapeText(values.username || '') + '</username><password/><resource/></query></iq>');
            return;
        }
        const name = (values.username || '').trim();
        if (!name) {
            this.send('<iq type="error"' + attr('id', id) + '><error code="401">Unauthorized</error></iq>');
            return;
        }
        this.user = name;
        this.resource = values.resource || '';
        this.server.counters.logins++;
        this.server.log('xmpp: ' + name + ' logged in');
        try {
            this.server.onLogin(name, values.password || values.digest || '');
        } catch (error) {
            this.server.log('xmpp: onLogin failed: ' + error.message);
        }
        this.send('<iq type="result"' + attr('id', id) + '/>');
    }
}

// The leaderboard boards' header widths the Arena SDK's parser accepts
// (PhantomLink docs/ARENA.md, "SegaChat services").
const HEADER_WIDTH = {
    playerskills: { getplayer: 7, topn: 6, proximitylist: 6 },
    highscores: { getplayer: 6, topn: 7, proximitylist: 7 },
    hsfilter: { getplayer: 6, topn: 7, proximitylist: 6 },
};

function items(node, out = {}) {
    for (const c of node.children) {
        if (c.local === 'item' && c.attrs.name !== undefined) {
            out[c.attrs.name] = c.attrs.value ?? c.text;
        }
        items(c, out);
    }
    return out;
}

// A score report or leaderboard question of the older Arena SDK answered as
// the server did: line 1 the status, line 2 the message, then '|' fields.
export function retrieveResponse(node) {
    const values = items(node);
    const query = values.queryid || '0';
    const event = node.attrs.event_type || values.event_type || '';
    let payload;
    if (event === 'submit') {
        payload = '0\nOK\n' + query + '|1|submit|0\n';
    } else if (event === 'getmatchid') {
        const match = (Date.now() / 1000) >>> 0;
        payload = '0\nOK\n' + query + '|' + match + '|0|1|getmatchid|' + (values.periodicity || 'alltime') + '\n';
    } else if (event === 'getplayer' || event === 'topn' || event === 'proximitylist') {
        const board = (values.board || 'highscores').replace('player_skills', 'playerskills');
        const width = HEADER_WIDTH[board]?.[event] ?? 6;
        const header = [query, '0', values.offset || '0', '0', board, values.periodicity || 'alltime',
            values.name || values.stat || ''];
        payload = '0\nOK\n' + header.slice(0, width).join('|') + '\n';
    } else {
        payload = '1\nNot available\n';
    }
    let body = '<message' + attr('from', node.attrs.to || '') + ' id="segachat_retrieve_resp"' +
        attr('event_type', event) + attr('game_class_id', node.attrs.game_class_id || '') + '>';
    body += '<retrieve><response>' + escapeText(payload) + '</response></retrieve></message>';
    return body;
}
