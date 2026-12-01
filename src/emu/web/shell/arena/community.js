// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The N-Gage 2.0 service's web services (N-Gage Arena), answered by the page:
// what the N-Gage application and the games ask of new.arena.n-gage.com:80
// (the games' nafSettings: WebServicesProtocol http://), plus the two public
// pages the application fetches from other hosts (the Store's front page on
// showroom.n-gage.com, the Rankings tab on playapps.ngage.mobi).
//
// Every name and password is accepted, and nothing is kept beyond the page's
// lifetime: a login makes a session (a JSESSIONID cookie, also accepted as the
// `;jsessionid=` matrix part of a path), a profile is what that session last
// wrote. Rankings are empty, updates are none, avatar uploads are refused.
//
// Paths (sources in README.md next to this file):
//   /ngi/axis/services/NGICommunity   GET/HEAD: the heartbeat, 200 and empty;
//                                     POST: SOAP createUser, authenticateUser,
//                                     authenticateUser2, checkImei, HeartBeat,
//                                     getNewAlertStatus
//   /n-gage/axis/services/Community   the same for the older Arena SDK
//   /ngi/axis/services/userprofile    SOAP getMiniProfile, getProfile,
//                                     getFriendsMiniProfiles, getFriendsExtendedProfile,
//                                     updateProfile, setUserEmailAddress
//   /ngi/axis/services/ratings        SOAP rateContent
//   /ngi/servlets/rankings            CSV in <data>: submits confirmed, boards empty
//   /ngi/servlets/xmlachievements     OK
//   /ngi/servlets/upload              refused (<upload_resp ret_code="1"/>)
//   /ngi/servlets/update              200, empty: nothing to update
//   /ngi/servlets/download            404
//   /ngi/assets/avatar.png            the default profile picture
//   showroom.n-gage.com /sh/output/frontpage*.{xhtml,swf,png,txt}, playapps.ngage.mobi /rankings.html

import { HttpServer } from './http.js';
import { parseXml, escapeText, escapeAttr, child, fields } from './xml.js';
import { utf8, text, concat, randomBytes, hex } from './bytes.js';

export const COMMUNITY_HOST = 'new.arena.n-gage.com';
export const STORE_HOST = 'showroom.n-gage.com';
export const RANKINGS_HOST = 'playapps.ngage.mobi';

const SOAP_NS = 'http://schemas.xmlsoap.org/soap/envelope/';
const NGP = 'http://www.nokia.com/ngp/';
const AVATAR_PATH = '/ngi/assets/avatar.png';
const PROFILE_STRINGS = ['firstName', 'lastName', 'email', 'phoneNum', 'city', 'state', 'country',
    'gender', 'quote', 'favoriteGame'];
const PRIVACY = ['displayMyFriendsList', 'displayMyCity', 'displayMyCountry'];
const POINT_TYPES = ['SINGLE_PLAYER_NGPS', 'MULTI_PLAYER_NGPS', 'COMMUNITY_NGPS'];
const SESSION_MS = 3600 * 1000;

// ISO 8601 with microseconds and Z, the form the profile service's timestamps
// had (ngage-arena profiles/service.py); the client sends it back as lastSynchDate.
export function timestamp(ms) {
    return new Date(ms).toISOString().replace(/\.(\d{3})Z$/, '.$1000Z');
}

function parseTime(value) {
    const ms = Date.parse(value);
    return Number.isFinite(ms) ? ms : -Infinity;
}

function envelope(inner) {
    return '<?xml version="1.0"?><soapenv:Envelope xmlns:soapenv="' + SOAP_NS + '" ' +
        'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" xmlns:xsd="http://www.w3.org/2001/XMLSchema">' +
        '<soapenv:Body>' + inner + '</soapenv:Body></soapenv:Envelope>';
}

// The profile services' envelope: the answer element in the request's own
// namespace, its children unqualified.
function profileEnvelope(namespace, name, inner) {
    return "<?xml version='1.0' encoding='utf-8'?>\n" +
        '<ns0:Envelope xmlns:ns0="' + SOAP_NS + '" xmlns:ns1="' + escapeAttr(namespace) + '"><ns0:Body>' +
        (inner ? '<ns1:' + name + '>' + inner + '</ns1:' + name + '>' : '<ns1:' + name + ' />') +
        '</ns0:Body></ns0:Envelope>';
}

function el(name, value) {
    return value === undefined || value === null || value === ''
        ? '<' + name + ' />' : '<' + name + '>' + escapeText(value) + '</' + name + '>';
}

function soapOperation(body) {
    const root = parseXml(text(body));
    const soapBody = root.local === 'Envelope' ? child(root, 'Body') : null;
    const operation = soapBody?.children[0];
    if (!operation) {
        throw new SyntaxError('expected one SOAP operation');
    }
    return operation;
}

function fault(message) {
    return envelope('<soapenv:Fault><faultcode>soapenv:Client</faultcode><faultstring>' + escapeText(message) +
        '</faultstring><detail><message>' + escapeText(message) + '</message></detail></soapenv:Fault>');
}

const XML_HEADERS = { 'Content-Type': 'text/xml; charset=utf-8' };

export class Community {
    // options: log(message); now() in ms; keepAlive (http.js); avatar (PNG bytes)
    constructor({ log = () => {}, now = () => Date.now(), keepAlive = false } = {}) {
        this.log = log;
        this.now = now;
        this.sessions = new Map();   // token -> { name, expires }
        this.profiles = new Map();   // lower-case name -> profile
        this.lastName = '';          // the last name that logged in on this page
        this.trace = [];             // the last requests, for the diagnostics
        this.http = new HttpServer({ handler: (request) => this.handle(request), keepAlive, log });
        this.avatar = null;
    }

    // inet.js service: a guest TCP connection to one of the hosts registered.
    accept(conn) {
        this.http.accept(conn);
    }

    register(hub) {
        hub.register('tcp', COMMUNITY_HOST, 80, this);
        // The N-Gage application calls it over HTTPS, which the web build's
        // TLS passes through to the page as plain HTTP (tls_web.cpp).
        hub.register('tcp', COMMUNITY_HOST, 443, this);
        hub.register('tcp', STORE_HOST, 80, this);
        hub.register('tcp', RANKINGS_HOST, 80, this);
    }

    stats() {
        return { ...this.http.stats, sessions: this.sessions.size, last: this.trace.slice(-10) };
    }

    note(entry) {
        this.trace.push({ at: this.now(), ...entry });
        if (this.trace.length > 200) {
            this.trace.shift();
        }
    }

    // --- sessions ---------------------------------------------------------------

    sessionToken(request) {
        const cookie = request.headers.cookie || '';
        const match = /(?:^|[;,]\s*)JSESSIONID=([^;,\s]+)/i.exec(cookie) ||
            /(?:^|;)jsessionid=([^;?]+)/i.exec(request.matrix || '');
        return match ? match[1] : '';
    }

    session(request) {
        const now = this.now();
        for (const [token, s] of this.sessions) {
            if (s.expires <= now) {
                this.sessions.delete(token);
            }
        }
        const token = this.sessionToken(request);
        const found = this.sessions.get(token);
        if (found) {
            found.expires = now + SESSION_MS;
            return { token, session: found };
        }
        return { token: '', session: null };
    }

    login(name) {
        const token = hex(randomBytes(24), 48);
        this.sessions.set(token, { name, expires: this.now() + SESSION_MS });
        this.lastName = name;
        this.profile(name);
        return token;
    }

    // The name a profile request is for: its session's, else the page's last
    // login (one player per page), else none.
    userOf(request) {
        return this.session(request).session?.name || this.lastName || '';
    }

    profile(name) {
        const key = name.toLowerCase();
        if (!this.profiles.has(key)) {
            const profile = { username: name, updated: this.now(), dateOfBirth: '' };
            for (const field of PROFILE_STRINGS) {
                profile[field] = '';
            }
            this.profiles.set(key, profile);
        }
        return this.profiles.get(key);
    }

    // --- the router ---------------------------------------------------------------

    async handle(request) {
        const { method, path } = request;
        const host = (request.headers.host || request.host || '').split(':')[0].toLowerCase();
        this.note({ host, method, path });
        if (host === STORE_HOST || path.startsWith('/sh/output/')) {
            return this.store(request);
        }
        if (host === RANKINGS_HOST || path === '/rankings.html') {
            return this.page(request, 'Rankings', 'No rankings are kept here.');
        }
        if (path === AVATAR_PATH) {
            return this.getOnly(request, { 'Content-Type': 'image/png' }, this.avatarPng());
        }
        if (path === '/ngi/axis/services/NGICommunity' || path === '/n-gage/axis/services/Community') {
            if (method === 'GET' || method === 'HEAD') {
                // The ten-minute heartbeat: 200 and empty, never 401 (a 401 logs the client out).
                return { status: 200 };
            }
            return this.soapCommunity(request, path.startsWith('/ngi/'));
        }
        if (method !== 'POST') {
            return { status: method === 'GET' || method === 'HEAD' ? 404 : 405 };
        }
        switch (path) {
            case '/ngi/axis/services/userprofile':
                return this.soapProfile(request);
            case '/ngi/axis/services/ratings':
                return this.soapRatings(request);
            case '/ngi/servlets/rankings':
                return { status: 200, headers: XML_HEADERS, body: this.rankings(request.body) };
            case '/ngi/servlets/xmlachievements':
                return { status: 200, headers: { 'Content-Type': 'text/plain' }, body: 'OK' };
            case '/ngi/servlets/upload':
                return { status: 200, headers: { 'Content-Type': 'text/xml' }, body: '<upload_resp ret_code="1"/>' };
            case '/ngi/servlets/update':
                return { status: 200, headers: { 'Content-Type': 'text/plain' } };
            default:
                this.log('community: no answer for POST ' + path);
                return { status: 404 };
        }
    }

    getOnly(request, headers, body) {
        if (request.method !== 'GET' && request.method !== 'HEAD') {
            return { status: 405, headers: { Allow: 'GET, HEAD' } };
        }
        return { status: 200, headers: { 'Cache-Control': 'no-store', ...headers }, body };
    }

    withCookie(token, response) {
        if (token) {
            response.headers = { ...response.headers, 'Set-Cookie': 'JSESSIONID=' + token + '; Path=/; HttpOnly' };
        }
        return response;
    }

    // --- Community: accounts --------------------------------------------------------

    soapCommunity(request, ngi) {
        let operation;
        try {
            operation = soapOperation(request.body);
        } catch (error) {
            return { status: 200, headers: XML_HEADERS, body: fault(error.message) };
        }
        const method = operation.local;
        const params = fields(operation);
        this.note({ soap: method });
        let { token } = this.session(request);
        let result;
        const name = (params.username || '').trim();
        const items = (first, second, type = 'xsd:string') =>
            '<item xsi:type="' + type + '">' + escapeText(first) + '</item><item xsi:type="xsd:string">' +
            escapeText(second) + '</item>';
        switch (method) {
            case 'createUser':
            case 'authenticateUser':
            case 'authenticateUser2': {
                if (!name) {
                    return { status: 200, headers: XML_HEADERS, body: fault('A name is needed') };
                }
                token = this.login(name);
                this.log('community: ' + method + ' for ' + name);
                if (method === 'authenticateUser2') {
                    // a typed boolean, then the name (High Seize's SDK)
                    result = '<authenticateUser2Response xmlns="urn:CommunityApp"><authenticateUser2Return>' +
                        items('true', name, 'xsd:boolean') + '</authenticateUser2Return></authenticateUser2Response>';
                } else if (ngi) {
                    // the N-Gage application wants the item pair ["0", name] for both
                    result = '<' + method + 'Response xmlns="urn:CommunityApp"><' + method + 'Return>' +
                        items('0', name) + '</' + method + 'Return></' + method + 'Response>';
                } else if (method === 'createUser') {
                    result = '<createUserResponse xmlns="urn:CommunityApp"><createUserReturn>true</createUserReturn>' +
                        '</createUserResponse>';
                } else {
                    result = '<authenticateUserResponse xmlns="urn:CommunityApp"><authenticateUserReturn>' +
                        this.numericId(name) + '</authenticateUserReturn></authenticateUserResponse>';
                }
                break;
            }
            case 'checkImei':
                result = '<checkImeiResponse xmlns="urn:CommunityApp"><checkImeiReturn xsi:type="xsd:boolean">false' +
                    '</checkImeiReturn></checkImeiResponse>';
                break;
            case 'HeartBeat':
                result = '<HeartBeatResponse xmlns="urn:CommunityApp"><HeartBeatReturn>true</HeartBeatReturn>' +
                    '</HeartBeatResponse>';
                break;
            case 'getNewAlertStatus':
                result = '<getNewAlertStatusResponse xmlns="urn:CommunityApp"><getNewAlertStatusReturn>false' +
                    '</getNewAlertStatusReturn></getNewAlertStatusResponse>';
                break;
            default:
                this.log('community: unknown Community operation ' + method);
                return { status: 200, headers: XML_HEADERS, body: fault('Unknown Community operation') };
        }
        return this.withCookie(token, { status: 200, headers: XML_HEADERS, body: envelope(result) });
    }

    numericId(name) {
        let id = 1;
        for (const key of this.profiles.keys()) {
            if (key === name.toLowerCase()) {
                return id;
            }
            id++;
        }
        return id;
    }

    // --- profiles -----------------------------------------------------------------

    iconUrl(request) {
        const host = request.headers.host || COMMUNITY_HOST;
        return 'http://' + host + AVATAR_PATH;
    }

    miniProfile(name, request) {
        const ngps = POINT_TYPES.map((type) => '<ngp>' + el('type', type) + el('score', 0) + '</ngp>').join('');
        return '<miniProfile>' + el('username', name) + el('iconUrl', this.iconUrl(request)) +
            '<ngps>' + ngps + '</ngps><games /></miniProfile>';
    }

    fullProfile(profile, request) {
        return '<user>' + PROFILE_STRINGS.map((f) => el(f, profile[f])).join('') +
            '<alertSubscription /><privacySetting>' + PRIVACY.map((f) => el(f, 'false')).join('') +
            '</privacySetting><ignoreUsersList />' + el('newsLetterSubscription', 'false') +
            el('username', profile.username) + el('dateOfBirth', profile.dateOfBirth || '0001-01-01') +
            el('lastProfileEditDate', timestamp(profile.updated)) + el('iconUrl', this.iconUrl(request)) +
            el('level', 0) + el('reputation', '0.0') + '</user>';
    }

    soapProfile(request) {
        let operation;
        try {
            operation = soapOperation(request.body);
        } catch (error) {
            return { status: 200, headers: XML_HEADERS, body: fault(error.message) };
        }
        const method = operation.local;
        const namespace = operation.ns || NGP + method.toLowerCase();
        const answer = method + 'Response';
        const params = fields(operation);
        const name = this.userOf(request);
        this.note({ soap: method, user: name });
        const exception = (code, message) => '<' + (method === 'getProfile' ? 'ngpException' : 'ngpexception') + '>' +
            el('errorCode', code) + el('errorMsg', message) + '</' + (method === 'getProfile' ? 'ngpException' : 'ngpexception') + '>';
        let inner;
        if (!name) {
            inner = exception(401, 'Login required');
        } else {
            const profile = this.profile(name);
            switch (method) {
                case 'getMiniProfile':
                    inner = this.miniProfile(params.username || name, request);
                    break;
                case 'getProfile':
                    // only when it changed since the client's last synchronisation
                    inner = profile.updated > parseTime(params.lastSynchDate || '') ? this.fullProfile(profile, request) : '';
                    break;
                case 'getFriendsMiniProfiles':
                    inner = '<friendsMiniProfiles>' + el('timestamp', timestamp(this.now())) + '</friendsMiniProfiles>';
                    break;
                case 'getFriendsExtendedProfile':
                    inner = '<friendProfile>' + el('reputation', '0.0') + el('level', 0) + el('numberOfFriends', 0) +
                        el('quote', '') + el('lastLoginDate', timestamp(this.now()).slice(0, 10)) + '<games /></friendProfile>';
                    break;
                case 'updateProfile': {
                    const user = child(operation, 'user');
                    for (const c of user?.children || []) {
                        if (PROFILE_STRINGS.includes(c.local)) {
                            profile[c.local] = c.text.slice(0, 1024);
                        }
                    }
                    profile.updated = Math.max(this.now(), profile.updated + 1);
                    inner = el('timeStamp', timestamp(profile.updated));
                    break;
                }
                case 'setUserEmailAddress':
                    profile.email = (params.emailAddress || '').slice(0, 256);
                    profile.updated = Math.max(this.now(), profile.updated + 1);
                    inner = '';
                    break;
                default:
                    this.log('community: unknown profile operation ' + method);
                    inner = exception(400, 'Not available here');
            }
        }
        return { status: 200, headers: XML_HEADERS, body: profileEnvelope(namespace, answer, inner) };
    }

    soapRatings(request) {
        let operation;
        try {
            operation = soapOperation(request.body);
        } catch (error) {
            return { status: 200, headers: XML_HEADERS, body: fault(error.message) };
        }
        const content = child(operation, 'content');
        const rating = Math.min(5, Math.max(1, parseInt(fields(operation).rating, 10) || 1));
        const inner = '<content>' + el('id', fields(content).id || '') + el('type', fields(content).type || 'USER') +
            '</content>' + el('overallRating', rating.toFixed(1));
        return {
            status: 200, headers: XML_HEADERS,
            body: profileEnvelope(operation.ns || NGP + 'ratings', operation.local + 'Response', inner),
        };
    }

    // --- rankings: CSV inside <data format="csv"> ---------------------------------------

    rankings(body) {
        let payload;
        try {
            payload = rankingAnswer(parseXml(text(body)));
        } catch (error) {
            payload = '1\n' + error.message + '\n';
        }
        this.note({ rankings: payload.split('\n')[2] || payload.split('\n')[1] });
        return '<data format="csv">' + escapeText(payload) + '</data>';
    }

    // --- the public pages ------------------------------------------------------------

    page(request, title, line) {
        const body = '<?xml version="1.0" encoding="utf-8"?>\n<!DOCTYPE html PUBLIC "-//W3C//DTD XHTML 1.0 Strict//EN" ' +
            '"http://www.w3.org/TR/xhtml1/DTD/xhtml1-strict.dtd">\n<html xmlns="http://www.w3.org/1999/xhtml"><head><title>' +
            escapeText(title) + '</title></head><body><h1>' + escapeText(title) + '</h1><p>' + escapeText(line) +
            '</p></body></html>';
        return this.getOnly(request, { 'Content-Type': 'application/xhtml+xml; charset=utf-8' }, body);
    }

    // The Store's Update Now downloads frontpage*.xhtml, frontpage*.swf,
    // featuredGame*.png and featuredGame*.txt (ngage-arena catalogue/protocol.md).
    store(request) {
        const name = decodeURIComponent(request.path.split('/').pop() || '');
        if (/\.x?html?$/i.test(name)) {
            return this.page(request, 'N-Gage', 'Games are played from the n-ga.ge site.');
        }
        if (/\.swf$/i.test(name)) {
            return this.getOnly(request, { 'Content-Type': 'application/x-shockwave-flash' }, EMPTY_SWF);
        }
        if (/\.png$/i.test(name)) {
            return this.getOnly(request, { 'Content-Type': 'image/png' }, this.avatarPng());
        }
        if (/\.txt$/i.test(name)) {
            const d = new Date(this.now());
            const date = String(d.getUTCDate()).padStart(2, '0') + '/' + String(d.getUTCMonth() + 1).padStart(2, '0') +
                '/' + d.getUTCFullYear();
            return this.getOnly(request, { 'Content-Type': 'text/plain; charset=utf-16' },
                utf16WithBom('n-ga.ge\nOnline play in the browser\n' + date + '\n1\n'));
        }
        return { status: 404 };
    }

    avatarPng() {
        if (!this.avatar) {
            this.avatar = drawAvatar(64);
        }
        return this.avatar;
    }
}

// The answer to one /ngi/servlets/rankings request, as the CSV text the NAF
// ranking parser reads: a status line ("0"), a message ("OK"), a header whose
// second field is the numeric query ID (NAFRanking_V3), then no rows.
export function rankingAnswer(root) {
    const request = child(root, 'request');
    const operation = request?.attrs.type || root.attrs.EventType || '';
    const params = {};
    for (const item of child(request, 'itemlist')?.children || []) {
        if (item.attrs.name && item.attrs.value !== undefined) {
            params[item.attrs.name] = item.attrs.value;
        }
    }
    const query = params.queryid || '0';
    if (operation === 'submit') {
        return '0\nOK\n1|' + query + '|0|0|submit|0\n';
    }
    const board = params.board || '';
    const offset = params.offset || '0';
    let header;
    if (board === 'ngps' || board === 'ngpsglobal') {
        header = ['1', query, operation, '', board, '0', offset];
    } else {
        header = ['1', query, operation, params.stat || '', board, '0', offset, params.periodicity || 'alltime'];
        if (board !== 'hsfilter') {
            header.pop();
        }
    }
    // The player's own skills: one row name|rank|points|wins|losses|draws
    // (PhantomLink's playerskills rows). Without it the N-Gage 2.0 Play Now
    // (Snakes Subsonic's Filtered Mode) waits for the profile until its
    // countdown runs out, logs out and starts again.
    if (operation === 'getplayer' && board === 'playerskills' && params.name) {
        return '0\nOK\n' + header.join('|') + '\n' + [params.name.replace(/[|\n]/g, ''), 0, 0, 0, 0, 0].join('|') + '\n';
    }
    return '0\nOK\n' + header.join('|') + '\n';
}

// --- small media, drawn here (no Nokia assets) ----------------------------------

// A SWF of one empty frame: "FWS", version 6, length, an empty RECT, 12 fps,
// one frame, ShowFrame, End.
const EMPTY_SWF = Uint8Array.from([0x46, 0x57, 0x53, 6, 17, 0, 0, 0, 0x00, 0x00, 0x0c, 1, 0, 0x40, 0, 0, 0]);

function utf16WithBom(value) {
    const out = new Uint8Array(2 + value.length * 2);
    out[0] = 0xff;
    out[1] = 0xfe;
    for (let i = 0; i < value.length; i++) {
        const c = value.charCodeAt(i);
        out[2 + i * 2] = c & 0xff;
        out[3 + i * 2] = c >> 8;
    }
    return out;
}

const CRC_TABLE = (() => {
    const table = new Uint32Array(256);
    for (let n = 0; n < 256; n++) {
        let c = n;
        for (let k = 0; k < 8; k++) {
            c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
        }
        table[n] = c >>> 0;
    }
    return table;
})();

function crc32(bytes) {
    let c = 0xffffffff;
    for (const b of bytes) {
        c = CRC_TABLE[(c ^ b) & 0xff] ^ (c >>> 8);
    }
    return (c ^ 0xffffffff) >>> 0;
}

function u32(value) {
    return Uint8Array.from([value >>> 24, (value >>> 16) & 0xff, (value >>> 8) & 0xff, value & 0xff]);
}

function pngChunk(type, data) {
    const typed = concat(utf8(type), data);
    return concat(u32(data.length), typed, u32(crc32(typed)));
}

// A plain profile picture: a light figure (head and shoulders) on a dark
// square, as an RGB PNG with stored (uncompressed) deflate blocks.
export function drawAvatar(size) {
    const row = 1 + size * 3;
    const raw = new Uint8Array(row * size);
    for (let y = 0; y < size; y++) {
        raw[y * row] = 0;
        for (let x = 0; x < size; x++) {
            const hx = x - size / 2, hy = y - size * 0.38, by = y - size * 1.02;
            const inside = hx * hx + hy * hy < (size * 0.18) ** 2 || hx * hx + by * by < (size * 0.42) ** 2;
            const at = y * row + 1 + x * 3;
            raw.set(inside ? [0xd8, 0xdc, 0xe0] : [0x2a, 0x34, 0x40], at);
        }
    }
    const blocks = [];
    for (let at = 0; at < raw.length; at += 65535) {
        const part = raw.subarray(at, Math.min(raw.length, at + 65535));
        const last = at + 65535 >= raw.length ? 1 : 0;
        blocks.push(Uint8Array.from([last, part.length & 0xff, part.length >> 8, ~part.length & 0xff, (~part.length >> 8) & 0xff]), part);
    }
    let a = 1, b = 0;
    for (const v of raw) {
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    const zlib = concat(Uint8Array.from([0x78, 0x01]), ...blocks, u32(((b << 16) | a) >>> 0));
    const header = concat(u32(size), u32(size), Uint8Array.from([8, 2, 0, 0, 0]));
    return concat(Uint8Array.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
        pngChunk('IHDR', header), pngChunk('IDAT', zlib), pngChunk('IEND', new Uint8Array(0)));
}
