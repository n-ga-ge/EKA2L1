// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The hosting site's game catalogue, if it has one. config.json next to the
// page may name:
//   "catalog"  base URL of the catalogue. <catalog>index.json lists the games,
//              { games: [{ slug, title, uid, status, variantOf, ... }] }, and
//              <catalog>games/<slug>.json describes one: its title, app UID,
//              control profile ("controls", shaped like a profile in games.js)
//              and notes. An entry with "enhance": { "engine" } has an
//              enhancement profile at <catalog>enhance/<engine>.json: where
//              the game's engine draws its triangles, which the emulator
//              takes as it is (PUT /v1/enhance/profile).
//   "assets"   base URL the game files are served from; a game's card is
//              <assets>games/<slug>.zip unless its entry has an absolute "zip".
//   "fw"       URL of the firmware.
//   "ngage2Device", "ngage2App"
//              URLs of what an N-Gage 2.0 game needs instead (an entry with
//              "platform": "ngage2"): the phone's device zip and the N-Gage
//              application.
// Other keys of config.json are read elsewhere: "home" and "docs" (the menu's
// links back to the site, profiles.js), "cacheMB" (the size bound of the
// download cache, loader.js, which also reads <catalog>assets.json) and
// "title" and "game" (a one-click "Play <title>" for a site without a
// catalogue, app.js).
// Everything here resolves to null when the site has no catalogue or a file is
// missing, so the page works the same on a bare build.

let configPromise = null;
const games = new Map();
const enhancements = new Map();

// The JSON object at `url`; null when there is none there (not found, not
// JSON); undefined when it could not be fetched (no network, a server error),
// which the lookups below do not keep, so that it is asked again next time.
async function fetchJson(url, options) {
  let response;
  try {
    response = await fetch(url, options);
  } catch {
    return undefined;
  }
  if (!response.ok) return response.status >= 500 ? undefined : null;
  try {
    const value = await response.json();
    return value && typeof value === 'object' ? value : null;
  } catch {
    return null;
  }
}

const withSlash = (base) => (base.endsWith('/') ? base : `${base}/`);

// The site's config.json, or {} when there is none.
export function siteConfig() {
  if (!configPromise) {
    const promise = fetchJson('config.json', { cache: 'no-store' }).then((config) => {
      if (config === undefined && configPromise === promise) configPromise = null;
      return config || {};
    });
    configPromise = promise;
  }
  return configPromise;
}

// A file of the catalogue, kept by `cache` under `key` once it was fetched
// (or found missing); not kept when it, or config.json before it, could not
// be fetched.
function fromCatalog(cache, key, file) {
  if (!cache.has(key)) {
    const promise = siteConfig().then(async (config) => {
      const configKept = configPromise !== null;
      const value = config.catalog ? await fetchJson(`${withSlash(config.catalog)}${file}`) : null;
      if ((value === undefined || !configKept) && cache.get(key) === promise) cache.delete(key);
      return value || null;
    });
    cache.set(key, promise);
  }
  return cache.get(key);
}

const indexCache = new Map();

// { games: [...] } or null.
export function catalogIndex() {
  return fromCatalog(indexCache, 'index', 'index.json');
}

// The full entry of one game, or null.
export function gameBySlug(slug) {
  if (!/^[a-z0-9-]+$/.test(String(slug))) return Promise.resolve(null);
  return fromCatalog(games, slug, `games/${slug}.json`);
}

// The entry for an app UID as the emulator reports it ("0x101FD3F6"). Variants
// share their base game's UID; the base game's entry is the one returned.
export async function gameByUid(uid) {
  const index = await catalogIndex();
  if (!index || !Array.isArray(index.games)) return null;
  const wanted = String(uid).toUpperCase();
  const matches = index.games.filter((game) => String(game.uid).toUpperCase() === wanted);
  const entry = matches.find((game) => !game.variantOf) || matches[0];
  return entry ? gameBySlug(entry.slug) : null;
}

// The enhancement profile of an engine, as the catalogue publishes it, or null.
export function enhanceProfile(engine) {
  if (!/^[a-z0-9][a-z0-9-]*$/.test(String(engine))) return Promise.resolve(null);
  if (!enhancements.has(engine)) {
    enhancements.set(engine, siteConfig().then(async (config) => {
      const profile = config.catalog ? await fetchJson(`${withSlash(config.catalog)}enhance/${engine}.json`) : null;
      // One that did not arrive is fetched again the next time it is wanted.
      if (!profile) enhancements.delete(engine);
      return profile;
    }));
  }
  return enhancements.get(engine);
}

// Where a game's card archive is downloaded from, or null.
export async function gameUrl(game) {
  if (!game) return null;
  if (game.zip && /^(https?:)?\/\//.test(game.zip)) return game.zip;
  const config = await siteConfig();
  return config.assets ? `${withSlash(config.assets)}games/${game.slug}.zip` : null;
}

// The site's firmware URL, or null.
export async function firmwareUrl() {
  return (await siteConfig()).fw || null;
}

// What a catalogue entry runs on: 'ngage' (the original N-Gage, the default)
// or 'ngage2' (N-Gage 2.0 on a phone).
export function platformOf(game) {
  return game && game.platform === 'ngage2' ? 'ngage2' : 'ngage';
}

// The site's URLs of the N-Gage 2.0 phone's files, { device, app }, either
// null when the site has none.
export async function phoneUrls() {
  const config = await siteConfig();
  return { device: config.ngage2Device || null, app: config.ngage2App || null };
}
