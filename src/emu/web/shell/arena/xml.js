// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Just enough XML for the Arena's SOAP bodies (community.js) and its Jabber
// stream (xmpp.js), without DOMParser, which a worker and Node do not have.
// Elements carry their attributes, children, text and namespace (resolved from
// xmlns declarations); declarations, comments and processing instructions are
// skipped, and a DOCTYPE is refused (no entity tricks).
//
// element = { name, local, prefix, ns, attrs: { name: value }, children: [element], text }

const ENTITIES = { lt: '<', gt: '>', amp: '&', quot: '"', apos: "'" };

export function decodeEntities(value) {
    return value.replace(/&(#x[0-9a-fA-F]+|#\d+|[a-zA-Z]+);/g, (whole, name) => {
        if (name[0] === '#') {
            const code = name[1] === 'x' ? parseInt(name.slice(2), 16) : parseInt(name.slice(1), 10);
            return Number.isFinite(code) && code <= 0x10ffff ? String.fromCodePoint(code) : whole;
        }
        return ENTITIES[name] ?? whole;
    });
}

export function escapeText(value) {
    return String(value).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
}

export function escapeAttr(value) {
    return escapeText(value).replace(/"/g, '&quot;').replace(/'/g, '&apos;');
}

// One token at `at`: { kind, end, ... } or null when the text ends inside it.
// kinds: 'open' (name, attrs, selfClosing), 'close' (name), 'text' (value), 'skip'.
function token(source, at, final) {
    if (source[at] !== '<') {
        const next = source.indexOf('<', at);
        if (next < 0 && !final) {
            return null;
        }
        const end = next < 0 ? source.length : next;
        return { kind: 'text', value: decodeEntities(source.slice(at, end)), end };
    }
    if (source.startsWith('<!--', at)) {
        const end = source.indexOf('-->', at + 4);
        return end < 0 ? null : { kind: 'skip', end: end + 3 };
    }
    if (source.startsWith('<![CDATA[', at)) {
        const end = source.indexOf(']]>', at + 9);
        return end < 0 ? null : { kind: 'text', value: source.slice(at + 9, end), end: end + 3 };
    }
    if (source.startsWith('<?', at)) {
        const end = source.indexOf('?>', at + 2);
        return end < 0 ? null : { kind: 'skip', end: end + 2 };
    }
    if (source.startsWith('<!', at)) {
        throw new SyntaxError('XML declarations are not accepted');
    }
    // find the end of the tag, outside quoted values
    let quote = '';
    let end = -1;
    for (let i = at + 1; i < source.length; i++) {
        const c = source[i];
        if (quote) {
            if (c === quote) {
                quote = '';
            }
        } else if (c === '"' || c === "'") {
            quote = c;
        } else if (c === '>') {
            end = i;
            break;
        }
    }
    if (end < 0) {
        return null;
    }
    const inner = source.slice(at + 1, end);
    if (inner[0] === '/') {
        return { kind: 'close', name: inner.slice(1).trim(), end: end + 1 };
    }
    const selfClosing = inner.endsWith('/');
    const body = selfClosing ? inner.slice(0, -1) : inner;
    const nameMatch = /^[^\s/>]+/.exec(body);
    if (!nameMatch) {
        throw new SyntaxError('bad tag');
    }
    const attrs = {};
    const pattern = /([^\s=]+)\s*=\s*("([^"]*)"|'([^']*)')/g;
    const rest = body.slice(nameMatch[0].length);
    let match;
    while ((match = pattern.exec(rest))) {
        attrs[match[1]] = decodeEntities(match[3] ?? match[4]);
    }
    return { kind: 'open', name: nameMatch[0], attrs, selfClosing, end: end + 1 };
}

function makeElement(name, attrs, parent) {
    const colon = name.indexOf(':');
    const prefix = colon >= 0 ? name.slice(0, colon) : '';
    const scope = Object.create(parent ? parent.scope : null);
    for (const [key, value] of Object.entries(attrs)) {
        if (key === 'xmlns') {
            scope[''] = value;
        } else if (key.startsWith('xmlns:')) {
            scope[key.slice(6)] = value;
        }
    }
    const element = {
        name,
        local: colon >= 0 ? name.slice(colon + 1) : name,
        prefix,
        ns: scope[prefix] ?? '',
        attrs,
        children: [],
        text: '',
    };
    Object.defineProperty(element, 'scope', { value: scope, enumerable: false });
    return element;
}

// A whole document: its root element.
export function parseXml(source) {
    const stack = [];
    let root = null;
    let at = 0;
    while (at < source.length) {
        const t = token(source, at, true);
        at = t.end;
        if (t.kind === 'open') {
            const element = makeElement(t.name, t.attrs, stack[stack.length - 1]);
            if (stack.length) {
                stack[stack.length - 1].children.push(element);
            } else if (root) {
                throw new SyntaxError('more than one root element');
            } else {
                root = element;
            }
            if (!t.selfClosing) {
                stack.push(element);
            }
        } else if (t.kind === 'close') {
            const open = stack.pop();
            if (!open || open.name !== t.name) {
                throw new SyntaxError('mismatched </' + t.name + '>');
            }
        } else if (t.kind === 'text' && stack.length) {
            stack[stack.length - 1].text += t.value;
        }
    }
    if (!root || stack.length) {
        throw new SyntaxError('incomplete document');
    }
    return root;
}

// An XMPP-style stream: one root element left open, its children arriving one
// by one. feed(text) returns the events it completed:
//   { kind: 'open', element }   the root element's start tag
//   { kind: 'stanza', element } one complete child of the root
//   { kind: 'close' }           the root's end tag
export class XmlStream {
    constructor({ limit = 65536 } = {}) {
        this.buffer = '';
        this.stack = [];
        this.root = null;
        this.limit = limit;
    }

    feed(chunk) {
        this.buffer += chunk;
        const events = [];
        let at = 0;
        for (;;) {
            if (at >= this.buffer.length) {
                break;
            }
            const t = token(this.buffer, at, false);
            if (!t) {
                break;
            }
            at = t.end;
            if (t.kind === 'open') {
                const parent = this.stack[this.stack.length - 1] || this.root;
                const element = makeElement(t.name, t.attrs, parent);
                if (!this.root) {
                    this.root = element;
                    events.push({ kind: 'open', element });
                    if (t.selfClosing) {
                        events.push({ kind: 'close' });
                    }
                    continue;
                }
                if (this.stack.length) {
                    this.stack[this.stack.length - 1].children.push(element);
                }
                if (t.selfClosing) {
                    if (!this.stack.length) {
                        events.push({ kind: 'stanza', element });
                    }
                } else {
                    this.stack.push(element);
                }
            } else if (t.kind === 'close') {
                if (!this.stack.length) {
                    events.push({ kind: 'close' });
                    continue;
                }
                const open = this.stack.pop();
                if (open.name !== t.name) {
                    throw new SyntaxError('mismatched </' + t.name + '>');
                }
                if (!this.stack.length) {
                    events.push({ kind: 'stanza', element: open });
                }
            } else if (t.kind === 'text' && this.stack.length) {
                this.stack[this.stack.length - 1].text += t.value;
            }
        }
        this.buffer = this.buffer.slice(at);
        if (this.buffer.length > this.limit) {
            throw new RangeError('XML stanza too large');
        }
        return events;
    }
}

export function child(element, local) {
    return element?.children.find((c) => c.local === local) || null;
}

export function childText(element, local, fallback = '') {
    const found = child(element, local);
    return found ? found.text : fallback;
}

// The children of an element as { local name: text }.
export function fields(element) {
    const out = {};
    for (const c of element?.children || []) {
        out[c.local] = c.text;
    }
    return out;
}
