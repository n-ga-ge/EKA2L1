// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// shell/arena/xmpp.js: the Jabber (SegaChat) server with a made-up client
// whose stanzas arrive split at awkward places: the stream, jabber:iq:auth
// for any name, the empty roster and mailbox, presence, a score report of the
// older Arena SDK, unknown requests, and the end of the stream.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { Xmpp, retrieveResponse } from '../shell/arena/xmpp.js';
import { parseXml, child } from '../shell/arena/xml.js';

function client(server) {
    const conn = {
        host: 'imps.arena.n-gage.com', port: 5222, out: '', ended: false, onread: null, onend: null,
        write(bytes) { this.out += new TextDecoder().decode(bytes); }, end() { this.ended = true; },
    };
    server.accept(conn);
    return {
        conn,
        send(textValue, piece = 0) {
            const bytes = new TextEncoder().encode(textValue);
            const step = piece || bytes.length;
            for (let i = 0; i < bytes.length; i += step) {
                conn.onread(bytes.subarray(i, i + step));
            }
        },
        take() {
            const value = conn.out;
            conn.out = '';
            return value;
        },
    };
}

test('a login with any name and the requests the application makes after it', () => {
    const logins = [];
    const server = new Xmpp({ onLogin: (name, password) => logins.push([name, password]) });
    const c = client(server);
    c.send("<?xml version='1.0'?><stream:stream to='ngi-prod' xmlns='jabber:client' xmlns:stream='http://etherx.jabber.org/streams'>", 5);
    assert.match(c.take(), /^<\?xml version='1.0'\?><stream:stream xmlns='jabber:client' xmlns:stream='http:\/\/etherx.jabber.org\/streams' id='[0-9a-f]{16}' from='ngi-prod'>$/);

    c.send("<iq type='get' id='auth_1'><query xmlns='jabber:iq:auth'><username>Ann</username></query></iq>", 3);
    assert.equal(c.take(), '<iq type="result" id="auth_1"><query xmlns="jabber:iq:auth"><username>Ann</username><password/><resource/></query></iq>');

    const verifier = 'a94a8fe5ccb19ba61c4c0873d391e987982fbbd3';
    c.send("<iq type='set' id='auth_2'><query xmlns='jabber:iq:auth'><username>Ann</username><password>" + verifier +
        '</password><resource>segachat</resource></query></iq>', 7);
    assert.equal(c.take(), '<iq type="result" id="auth_2"/>');
    assert.deepEqual(logins, [['Ann', verifier]]);

    c.send("<iq type='get' id='segachat_get_roster'><query xmlns='jabber:iq:roster'/></iq>");
    assert.equal(c.take(), '<iq type="result" id="segachat_get_roster"><query xmlns="jabber:iq:roster"/></iq>');
    c.send("<iq type='get' id='o1'><query xmlns='http://jabber.org/protocol/disco#items' node='http://jabber.org/protocol/offline'/></iq>");
    assert.match(c.take(), /node="http:\/\/jabber.org\/protocol\/offline" count="0"\/><\/iq>$/);
    c.send("<iq type='get' id='b1' to='Bo@ngi-prod'><query xmlns='jabber:iq:browse'/></iq>");
    assert.match(c.take(), /<user xmlns="jabber:iq:browse" jid="Bo@ngi-prod" name="Bo"\/>/);
    c.send("<presence><status>Available</status><ext_pres gcid='e4e8'/></presence>  ");
    assert.equal(c.take(), '');
    c.send("<iq type='get' id='v1'><query xmlns='jabber:iq:version'/></iq>");
    assert.match(c.take(), /<iq type="error" id="v1"><error code="501">/);
    c.send("<message to='Bo@ngi-prod'><body>0001Hello</body></message>");
    assert.equal(c.take(), '');

    c.send('</stream:stream>');
    assert.equal(c.take(), '</stream:stream>');
    assert.ok(c.conn.ended);
    assert.equal(server.stats().open, 0);
});

test('a score report and a leaderboard question of the older Arena SDK', () => {
    const submit = parseXml("<message to='reporter1104@ngage-auth' id='segachat_send_event' event_type='submit' game_class_id='1104'>" +
        "<itemlist><item name='win_lose' value='1'/><item name='$version' value='1'/><item name='queryid' value='12'/></itemlist></message>");
    const answer = parseXml(retrieveResponse(submit));
    assert.equal(answer.attrs.id, 'segachat_retrieve_resp');
    assert.equal(answer.attrs.from, 'reporter1104@ngage-auth');
    assert.equal(answer.attrs.game_class_id, '1104');
    assert.equal(child(child(answer, 'retrieve'), 'response').text, '0\nOK\n12|1|submit|0\n');
    const top = parseXml("<message to='retrieval@ngage-auth' id='segachat_retrieve_req' event_type='topn' game_class_id='1104'>" +
        "<itemlist><item name='board' value='player_skills'/><item name='queryid' value='4'/></itemlist></message>");
    const response = child(child(parseXml(retrieveResponse(top)), 'retrieve'), 'response').text;
    assert.equal(response, '0\nOK\n4|0|0|0|playerskills|alltime\n');
});

test('a broken stream is closed with a stream error', () => {
    const c = client(new Xmpp());
    c.send("<stream:stream xmlns:stream='http://etherx.jabber.org/streams'><iq><a></b></iq>");
    assert.match(c.take(), /xml-not-well-formed[^]*<\/stream:stream>$/);
    assert.ok(c.conn.ended);
});

test('register puts the server on imps.arena.n-gage.com:5222', () => {
    const registered = [];
    new Xmpp().register({ register: (proto, host, port) => registered.push([proto, host, port]) });
    assert.deepEqual(registered, [['tcp', 'imps.arena.n-gage.com', 5222]]);
});
