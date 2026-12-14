Tests of the page's logic that need no browser. Run them all with

    node --test src/emu/web/shell-tests/

Each file imports modules of `../shell/` directly, which works for a module
that does not touch `document` or `window` when it is loaded. The diagnostics
sections (`shell/diag/`) are written that way so that what they conclude
(`findings(data)`) can be tested here, one file per section. So are the
page's own decisions: `adapt.test.mjs` (the steps the page takes on a slow
device, `shell/adapt.js`), `speedmode.test.mjs` (when the speed mode comes on
by itself, `shell/speedmode.js`), `chooser.test.mjs` (the device chooser,
`shell/chooser.js`, with the parts of `net.js` and `input.js` it works with),
`catalog.test.mjs` (what the page keeps of the site's catalogue for a visit
and what it asks again after a failed fetch, `shell/catalog.js`),
`canvas.test.mjs` (how the canvas is handed to the graphics thread,
`shell/canvas.js`), `games.test.mjs` (the keys of each platform, the N-Gage
2.0 game keys A and B, and the layouts built from catalogue entries,
`shell/games.js`) and `inet.test.mjs` (which service on the page answers the
guest's TCP and UDP, `shell/inet.js`).

The `arena-*.test.mjs` files test the N-Gage 2.0 service the page answers
(`shell/arena/`, its README says what each part answers) with made-up clients:
`arena-http` the HTTP server, `arena-community` the web services,
`arena-xmpp` the Jabber server, `arena-snap` the SNAP lobby and room server
(logins, two players in a room, resends, the page's transports) and
`arena-crypto` its Blowfish and SHA-1 against published vectors.
