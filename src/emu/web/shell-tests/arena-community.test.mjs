// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// shell/arena/community.js: the N-Gage 2.0 service's web services as the
// N-Gage application calls them (made-up requests in the documented shapes):
// login and registration with any name, the session cookie, the heartbeat,
// profiles, rankings, and the hub registration.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { Community, rankingAnswer, timestamp } from '../shell/arena/community.js';
import { parseXml, child, fields } from '../shell/arena/xml.js';

const ascii = (s) => new TextEncoder().encode(s);
const text = (b) => new TextDecoder().decode(b);
const flush = () => new Promise((resolve) => setImmediate(resolve));

function soap(operation, namespace, inner) {
    return '<?xml version="1.0" encoding="UTF-8"?><soapenv:Envelope xmlns:soapenv="http://schemas.xmlsoap.org/soap/envelope/">' +
        '<soapenv:Body><ns1:' + operation + ' xmlns:ns1="' + namespace + '">' + inner + '</ns1:' + operation + '>' +
        '</soapenv:Body></soapenv:Envelope>';
}

// One request through a guest connection, as the N-Gage application sends it.
async function exchange(community, { method = 'POST', path, body = '', headers = {} }) {
    const conn = {
        host: 'new.arena.n-gage.com', port: 80, out: '', ended: false,
        write(bytes) { this.out += text(bytes); }, end() { this.ended = true; },
    };
    community.accept(conn);
    let head = method + ' ' + path + ' HTTP/1.1\r\nHost: new.arena.n-gage.com\r\n';
    for (const [k, v] of Object.entries(headers)) {
        head += k + ': ' + v + '\r\n';
    }
    head += 'Content-Length: ' + ascii(body).length + '\r\n\r\n';
    conn.onread(ascii(head + body));
    await flush();
    const split = conn.out.indexOf('\r\n\r\n');
    const status = Number(conn.out.split(' ')[1]);
    const headerText = conn.out.slice(0, split);
    const cookie = /Set-Cookie: JSESSIONID=([0-9a-f]+)/.exec(headerText)?.[1];
    return { status, headerText, body: conn.out.slice(split + 4), cookie };
}

const COMMUNITY = '/ngi/axis/services/NGICommunity';
const PROFILE = '/ngi/axis/services/userprofile';

test('authenticateUser accepts any name: the item pair ["0", name] and a session cookie', async () => {
    const community = new Community();
    const answer = await exchange(community, { path: COMMUNITY, body: soap('authenticateUser', 'urn:CommunityApp',
        '<username>Ann</username><password>whatever</password><gameClassId>4444</gameClassId>') });
    assert.equal(answer.status, 200);
    assert.ok(answer.cookie && answer.cookie.length === 48);
    const doc = parseXml(answer.body);
    const result = child(child(child(doc, 'Body'), 'authenticateUserResponse'), 'authenticateUserReturn');
    assert.deepEqual(result.children.map((item) => item.text), ['0', 'Ann']);
    assert.equal(result.children[0].attrs['xsi:type'], 'xsd:string');
});

test('createUser answers with the same pair; authenticateUser2 with a typed boolean', async () => {
    const community = new Community();
    const created = await exchange(community, { path: COMMUNITY, body: soap('createUser', 'urn:CommunityApp',
        '<username>Bo</username><password>pw</password><email/><phoneNum/><dateOfBirth>1990-01-01T00:00:00Z</dateOfBirth>' +
        '<imei/><imsi/><languageId>1</languageId><gameClassId>4444</gameClassId>') });
    assert.match(created.body, /<createUserReturn><item xsi:type="xsd:string">0<\/item><item xsi:type="xsd:string">Bo<\/item>/);
    assert.ok(created.cookie);
    const second = await exchange(community, { path: COMMUNITY, body: soap('authenticateUser2', 'urn:CommunityApp',
        '<username>Bo</username><password>pw</password>') });
    assert.match(second.body, /<item xsi:type="xsd:boolean">true<\/item><item xsi:type="xsd:string">Bo<\/item>/);
    const legacy = await exchange(community, { path: '/n-gage/axis/services/Community',
        body: soap('createUser', 'urn:CommunityApp', '<username>Cy</username>') });
    assert.match(legacy.body, /<createUserReturn>true<\/createUserReturn>/);
});

test('the heartbeat is an empty 200 with or without a session, never a 401', async () => {
    const community = new Community();
    const beat = await exchange(community, { method: 'GET', path: COMMUNITY });
    assert.equal(beat.status, 200);
    assert.equal(beat.body, '');
    assert.equal(beat.cookie, undefined);
    const other = await exchange(community, { path: COMMUNITY, body: soap('getNewAlertStatus', 'urn:CommunityApp', '') });
    assert.match(other.body, /<getNewAlertStatusReturn>false</);
});

test('profiles: mini profile, a full profile only when newer, an update, the e-mail form', async () => {
    let now = Date.UTC(2026, 10, 30, 12);
    const community = new Community({ now: () => now });
    const login = await exchange(community, { path: COMMUNITY, body: soap('authenticateUser', 'urn:CommunityApp',
        '<username>Ann</username><password>x</password>') });
    const cookie = { Cookie: 'JSESSIONID=' + login.cookie };
    const mini = await exchange(community, { path: PROFILE, headers: cookie,
        body: soap('getMiniProfile', 'http://www.nokia.com/ngp/getminiprofile', '<username>Ann</username>') });
    const miniDoc = parseXml(mini.body);
    const response = child(child(miniDoc, 'Body'), 'getMiniProfileResponse');
    assert.equal(response.ns, 'http://www.nokia.com/ngp/getminiprofile');
    const profile = child(response, 'miniProfile');
    assert.equal(fields(profile).username, 'Ann');
    assert.equal(fields(profile).iconUrl, 'http://new.arena.n-gage.com/ngi/assets/avatar.png');
    assert.equal(child(profile, 'ngps').children.length, 3);

    const first = await exchange(community, { path: PROFILE, headers: cookie,
        body: soap('getProfile', 'http://www.nokia.com/ngp/getprofile', '<lastSynchDate>0001-01-01T00:00:00Z</lastSynchDate>') });
    const user = child(child(child(parseXml(first.body), 'Body'), 'getProfileResponse'), 'user');
    assert.equal(fields(user).username, 'Ann');
    const synced = fields(user).lastProfileEditDate;
    assert.equal(synced, timestamp(now));
    const again = await exchange(community, { path: PROFILE, headers: cookie,
        body: soap('getProfile', 'http://www.nokia.com/ngp/getprofile', '<lastSynchDate>' + synced + '</lastSynchDate>') });
    assert.equal(child(child(child(parseXml(again.body), 'Body'), 'getProfileResponse'), 'user'), null);

    now += 5000;
    const update = await exchange(community, { path: PROFILE, headers: cookie,
        body: soap('updateProfile', 'http://www.nokia.com/ngp/updateprofile', '<user><quote>Hello</quote><games/></user>') });
    assert.match(update.body, /<timeStamp>2026-11-30T12:00:05\.000000Z<\/timeStamp>/);
    const after = await exchange(community, { path: PROFILE, headers: cookie,
        body: soap('getProfile', 'http://www.nokia.com/ngp/getprofile', '<lastSynchDate>' + synced + '</lastSynchDate>') });
    assert.match(after.body, /<quote>Hello<\/quote>/);

    const email = await exchange(community, { path: PROFILE + ';jsessionid=' + login.cookie,
        body: soap('setUserEmailAddress', 'http://www.nokia.com/ngp/userprofile/', '<emailAddress>ann</emailAddress>') });
    assert.match(email.body, /<ns1:setUserEmailAddressResponse \/>/);
    const friends = await exchange(community, { path: PROFILE, headers: cookie,
        body: soap('getFriendsMiniProfiles', 'http://www.nokia.com/ngp/getfriendsminiprofiles', '<lastSyncDate>0001-01-01T00:00:00Z</lastSyncDate>') });
    assert.match(friends.body, /<friendsMiniProfiles><timestamp>/);
});

test('a profile request before any login is a 401 ngpexception', async () => {
    const community = new Community();
    const answer = await exchange(community, { path: PROFILE,
        body: soap('getProfile', 'http://www.nokia.com/ngp/getprofile', '<lastSynchDate>0001-01-01T00:00:00Z</lastSynchDate>') });
    assert.match(answer.body, /<ngpException><errorCode>401<\/errorCode>/);
});

test('rankings: a submit is confirmed with the query ID second, boards are empty', async () => {
    const request = (type, items) => parseXml('<rankings EventType="' + type + '" name="Ann" source="jabber:Ann"><request type="' +
        type + '"><gameinfo gameclassid="58600"/><itemlist>' +
        Object.entries(items).map(([k, v]) => '<item name="' + k + '" value="' + v + '"/>').join('') + '</itemlist></request></rankings>');
    assert.equal(rankingAnswer(request('submit', { $version: 1, queryid: 77, SCORE: 5 })), '0\nOK\n1|77|0|0|submit|0\n');
    assert.equal(rankingAnswer(request('topn', { $version: 1, queryid: 8, board: 'ngpsglobal', offset: 0, limit: 10 })),
        '0\nOK\n1|8|topn||ngpsglobal|0|0\n');
    assert.equal(rankingAnswer(request('topn', { $version: 1, queryid: 9, board: 'hsfilter', stat: 'TOTAL_XP', offset: 0 })),
        '0\nOK\n1|9|topn|TOTAL_XP|hsfilter|0|0|alltime\n');
    assert.equal(rankingAnswer(request('proximitylist', { queryid: 3, board: 'highscores', stat: 'S' })),
        '0\nOK\n1|3|proximitylist|S|highscores|0|0\n');
    const community = new Community();
    const answer = await exchange(community, { path: '/ngi/servlets/rankings',
        body: '<rankings EventType="submit"><request type="submit"><gameinfo gameclassid="1"/><itemlist>' +
            '<item name="queryid" value="5"/></itemlist></request></rankings>' });
    assert.equal(answer.body, '<data format="csv">0\nOK\n1|5|0|0|submit|0\n</data>');
});

test('servlets, the avatar and the public pages', async () => {
    const community = new Community({ now: () => Date.UTC(2026, 10, 30) });
    assert.equal((await exchange(community, { path: '/ngi/servlets/xmlachievements', body: '<player/>' })).body, 'OK');
    assert.match((await exchange(community, { path: '/ngi/servlets/upload', body: 'x' })).body, /ret_code="1"/);
    assert.equal((await exchange(community, { path: '/ngi/servlets/update', body: 'x' })).status, 200);
    const avatar = await community.handle({ method: 'GET', path: '/ngi/assets/avatar.png', headers: {}, body: new Uint8Array(0) });
    assert.deepEqual([...avatar.body.subarray(1, 4)], [0x50, 0x4e, 0x47]);
    const featured = await community.handle({ method: 'GET', headers: { host: 'showroom.n-gage.com' }, body: new Uint8Array(0),
        path: '/sh/output/featuredGame_mcc-_mnc-_device-Nokia%205320d-1.txt' });
    const utf16 = new TextDecoder('utf-16le').decode(featured.body.subarray(2));
    assert.equal(utf16.split('\n')[2], '30/11/2026');
    const swf = await community.handle({ method: 'GET', headers: { host: 'showroom.n-gage.com' }, body: new Uint8Array(0),
        path: '/sh/output/frontpage_x.swf' });
    assert.equal(text(swf.body.subarray(0, 3)), 'FWS');
    assert.equal(swf.body.length, swf.body[4]);
    const rankings = await community.handle({ method: 'GET', headers: { host: 'playapps.ngage.mobi' }, body: new Uint8Array(0),
        path: '/rankings.html' });
    assert.match(rankings.body, /<html xmlns/);
});

test('register puts the services on the hub', () => {
    const registered = [];
    const hub = { register: (proto, host, port) => registered.push(proto + ' ' + host + ':' + port) };
    new Community().register(hub);
    assert.deepEqual(registered, ['tcp new.arena.n-gage.com:80', 'tcp new.arena.n-gage.com:443', 'tcp showroom.n-gage.com:80', 'tcp playapps.ngage.mobi:80']);
});
