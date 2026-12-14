// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The site's catalogue as the page looks it up (shell/catalog.js): what was
// found, or found missing, is kept for the visit; what could not be fetched
// (no network, a server error) is asked again the next time.

import assert from 'node:assert/strict';
import test from 'node:test';

let fresh = 0;
// A copy of the module with nothing kept yet.
const load = () => import(`../shell/catalog.js?fresh=${++fresh}`);

// fetch() answering from `files` (url -> object, or a status number), and
// throwing for the urls in `offline` while it is non-empty.
function serve(files, offline = new Set()) {
  const asked = [];
  globalThis.fetch = async (url) => {
    asked.push(url);
    if (offline.has(url)) throw new TypeError('Failed to fetch');
    const file = files[url];
    if (file === undefined) return { ok: false, status: 404, json: async () => null };
    if (typeof file === 'number') return { ok: false, status: file, json: async () => null };
    return { ok: true, status: 200, json: async () => file };
  };
  return asked;
}

const config = { catalog: '/catalog/' };
const index = { games: [{ slug: 'shadowkey', uid: '0x101FD3F6' }] };
const entry = { slug: 'shadowkey', title: 'Shadowkey', uid: '0x101FD3F6' };

test('an entry that arrived is kept for the visit', async () => {
  const { gameBySlug } = await load();
  const asked = serve({ 'config.json': config, '/catalog/games/shadowkey.json': entry });
  assert.deepEqual(await gameBySlug('shadowkey'), entry);
  assert.deepEqual(await gameBySlug('shadowkey'), entry);
  assert.equal(asked.filter((url) => url.endsWith('shadowkey.json')).length, 1);
});

test('a site without a catalogue is not asked again', async () => {
  const { siteConfig, catalogIndex } = await load();
  const asked = serve({});
  assert.deepEqual(await siteConfig(), {});
  assert.equal(await catalogIndex(), null);
  assert.deepEqual(await siteConfig(), {});
  assert.equal(asked.filter((url) => url === 'config.json').length, 1);
});

test('config.json that could not be fetched is fetched again, and so is what came after it', async () => {
  const { gameBySlug, catalogIndex } = await load();
  const offline = new Set(['config.json']);
  serve({ 'config.json': config, '/catalog/index.json': index, '/catalog/games/shadowkey.json': entry }, offline);
  assert.equal(await gameBySlug('shadowkey'), null);
  assert.equal(await catalogIndex(), null);
  offline.clear();
  assert.deepEqual(await gameBySlug('shadowkey'), entry);
  assert.deepEqual(await catalogIndex(), index);
});

test('an entry the server failed to give is fetched again; a missing one is not', async () => {
  const { gameBySlug } = await load();
  const files = { 'config.json': config, '/catalog/games/shadowkey.json': 503 };
  const asked = serve(files);
  assert.equal(await gameBySlug('shadowkey'), null);
  files['/catalog/games/shadowkey.json'] = entry;
  assert.deepEqual(await gameBySlug('shadowkey'), entry);

  assert.equal(await gameBySlug('nothere'), null);
  assert.equal(await gameBySlug('nothere'), null);
  assert.equal(asked.filter((url) => url.endsWith('nothere.json')).length, 1);
});
