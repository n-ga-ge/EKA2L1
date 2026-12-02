# The N-Gage 2.0 service, answered by the page

N-Gage 2.0 games (S60 3rd Edition, run on a Nokia 5320) play online through
the N-Gage 2.0 service ("N-Gage Arena"), whose servers are gone. These modules
answer it inside the page, so that two visitors in one multiplayer room of the
site can play such a game against each other. Nothing goes to the internet,
no account is kept anywhere, and every name and password is accepted.

They are plain ES modules without dependencies. They sit on the page's socket
hub (`../inet.js`, `InetHub`), which carries the guest's TCP connections and
UDP datagrams; `index.js` puts all of them on it:

```js
import { installArena } from './arena/index.js';
const arena = installArena(hub, { log: console.log, playerId: 'local' });
arena.stats();   // what each part counts, the last requests and messages
```

| File | Answers | Host and port |
| --- | --- | --- |
| `http.js` | HTTP/1.1 over one guest connection: requests split across reads, `Content-Length` and chunked bodies, `Expect: 100-continue`, pipelining, keep-alive on request | (used by `community.js`) |
| `community.js` | the web services: SOAP accounts, profiles and ratings, the ranking, achievement, upload and update servlets, the default profile picture, the Store's front page and the Rankings page | TCP `new.arena.n-gage.com:80`, `showroom.n-gage.com:80`, `playapps.ngage.mobi:80` |
| `rankings.js` | the rankings servlet's store: what the games submit, kept for the life of the page, and the boards answered from it (`topn`, `proximitylist`, `getplayer`, `getMatchID`), in the shapes the phone's parser takes | (used by `community.js`; `room.js` passes the scores between the pages of a room) |
| `xmpp.js` | the Jabber (SegaChat) server: stream, `jabber:iq:auth`, roster, offline messages, browse, presence, the older SDK's score reports | TCP `imps.arena.n-gage.com:5222` |
| `snap.js` | the SNAP lobby and room server: framing, reliable delivery, login (direct or with the challenge), lobbies, rooms, attributes, searches, game data | UDP port 9090 of every game's SNAP host: any `snap.<game>.arena.n-gage.com` |
| `settings.js` | a game's own Arena settings (`game.rsc` on drive C or on the card): its game class and the lobby it wants | |
| `resgen.js`, `resgen-data.js` | Reset Generation's own game server behind its SNAP rooms: CasinoSystem (log in, statistics, Quick Match) and the battles, started from battle starts the game's engine made (kept or made by the emulator, `web/src/resgen.cpp`) | the rooms `CasinoSystem` and `table_N` of the lobby `resgen` |
| `crypto.js` | Blowfish (ECB) and SHA-1 for the SNAP challenge | |
| `xml.js`, `bytes.js` | a small XML reader (SOAP and the Jabber stream) and byte helpers | |

Tests: `../../shell-tests/arena-*.test.mjs` (`node --test src/emu/web/shell-tests/`).

## Sources

Three public descriptions of the protocols, written by people who brought the
original servers back for real clients:

- **ngage-arena** (GPL-3.0): `arena/services/{community,launcher,profiles,messaging,rankings,snap}/protocol.md`
  and the code beside them, `arena/games/high_seize/protocol.md` and `server.py`.
  N-Gage 2.0's application (Launcher 1.40.1557 on the 5320) against a
  replacement service, and High Seize, an Arena game of the original N-Gage
  whose `snapcomm.dll` is kkClient 2.1, with two clients in an emulator.
- **PhantomLink** (MIT): `docs/ARENA.md` (sections "SNAP", "Friends and chat",
  "Worms World Party") and `server/src/gcs_snap.c`. Arena games of the
  original N-Gage (Rifts, Pocket Kingdom, Pathway to Glory) on real hardware.
- **restart-generation** (GPL-3.0): `docs/protocol.md` and `docs/re/`,
  Reset Generation's PC build. Its SNAP Mobile 1.4.4 gateway over TCP is a
  different protocol and not used here (the phone build's config names
  `snap.rg.arena.n-gage.com` UDP 9090), but the game's own layer inside the
  SNAP rooms is the same on the phone: the engine's message layer (MT),
  CasinoSystem's messages, the battle's GameMessages and join handshake, the
  Game and snapshot layouts, the random generator, and how the battle server
  ends phases. `resgen.js` and `resgen-data.js` are written from those
  descriptions; that the phone speaks them was seen with two pages.

What each module takes from where:

- **Accounts** (`community.js`): `authenticateUser` and `createUser` on
  `/ngi/axis/services/NGICommunity` answer with two `item` elements, `"0"`
  and the name; a number or a boolean there gives the application's
  "invalid credentials" or "unable to create your account" (ngage-arena
  community/protocol.md). `authenticateUser2` answers a typed boolean and the
  name; `checkImei` false; `HeartBeat` true; `getNewAlertStatus` false (High
  Seize's SDK, ngage-arena high_seize/protocol.md). The legacy
  `/n-gage/axis/services/Community` answers `true` and a number (ngage-arena
  community/server.py).
- **Session** (`community.js`): a `JSESSIONID` cookie on every login, also read
  from a `;jsessionid=` matrix part of a path; the Arena framework keeps it
  across game-room exits and crashes when it is missing (ngage-arena
  high_seize/protocol.md). The ten-minute heartbeat is a plain GET of
  `NGICommunity` without a cookie and must get an empty 200: a 401 logs the
  client out (ngage-arena profiles/protocol.md).
- **Profiles** (`community.js`): `getMiniProfile`, `getProfile` (only when the
  profile changed after `lastSynchDate`), `getFriendsMiniProfiles` (with
  `lastSyncDate`), `updateProfile` (answers `timeStamp`),
  `setUserEmailAddress`; the answer element in the request's namespace,
  children unqualified, `ngpException` for `getProfile` and `ngpexception`
  otherwise; an empty `iconUrl` stops some live friend events, hence the
  default picture at `/ngi/assets/avatar.png` (ngage-arena profiles/protocol.md
  and service.py). `rateContent` answers `content` and `overallRating`
  (ngage-arena profiles/ratings.py).
- **Rankings** (`rankings.js`): the requests' shape (`<rankings EventType>`,
  `gameinfo gameclassid`, `playerlist`, the `itemlist` with `board`, `stat`,
  `offset`, `limit`, `name`, `above`, `below`, `ordering` and, for `hsfilter`,
  an item `filters` with a list of its own), `<data format="csv">`, status
  `0`, message `OK`, a header with the numeric query ID second and the board
  fifth, rows `name|rank|score|0`, a submit confirmed with
  `1|<query>|0|0|submit|0`, every report kept with its own items so that a
  filter selects by them, each player's best value, equal scores sharing a
  rank (ngage-arena rankings/service.py, points.py, games/hooked: its
  fixtures and `ReportStore`). The number of header fields for each board and
  operation, the same number of fields in every row, an answer without rows
  being a result and not an error, and `getMatchID`'s line of four fields
  with the id last are read from the phone's own parser, `nafranking_v3.dll`
  of the N-Gage runtime 1.40, dumped from a running game (the response
  dispatcher at code offset 0x6ad8, the parsers at 0x6c8a to 0x79d4); they
  are the numbers PhantomLink's docs/ARENA.md has for the older
  `arenabase.dll` (its table of `playerskills`, `highscores`, `hsfilter`),
  except `hsfilter`, which wants one field more here, as ngage-arena found.
  The page had sent seven header fields for every operation: a `getplayer`
  on `highscores` wants six (Café Sudoku's "Failed!"). Seen with the games:
  a `getplayer` may name several stats and gets one row for each (Café
  Sudoku asks for PLAYCOUNT and SCORE and shows the rows' scores as "Games
  played" and "Total score"); items may be texts (Guitar Hero World Tour:
  DIFFICULTY "Easy", INSTRUMENT "Guitar", in the report and as filters);
  Powerboat Challenge asks for another player's `ASSET_ID` with `getplayer`
  and then posts `<download app_id asset_class="PBC_Ghost_Data" asset_id>` to
  `/ngi/servlets/download` (a kept upload, which is not built). The
  `playerskills` row `name|rank|points|wins|losses|draws` is PhantomLink's.
  Point boards (`ngps`, `ngpsglobal`) have a seven-field header and nobody on
  them (ngage-arena rankings/points.py). Achievements: a body that starts
  with `OK` (ngage-arena games/hooked/protocol.md).
- **Rankings between the pages of a room** (`room.js`, frames of the kind
  `KIND_SCORES`): every page keeps its own boards; a page sends each score its
  player submits to the others, and all of them to a member new to it. No
  document describes this: the service was one for everybody.
- **Store and Rankings pages** (`community.js`): the four files of the
  Store's Update Now and the featured game's UTF-16 text of four lines
  (ngage-arena catalogue/protocol.md); the Rankings tab's page on
  `playapps.ngage.mobi` (ngage-arena rankings/protocol.md). The pages,
  picture and movie are drawn here.
- **Jabber** (`xmpp.js`): the server's stream header, `jabber:iq:auth` with the
  password field as it is, the SNAP SDK's lower-case hex SHA-1 in it
  (ngage-arena community/server.py, accounts/store.py); the roster query
  `segachat_get_roster`, offline headers by `disco#items` with a `count`,
  fetch and purge (ngage-arena messaging/protocol.md); `jabber:iq:browse`
  answered with a named `user` (PhantomLink "Friends and chat"); score
  reports and leaderboard questions as messages `segachat_send_event` /
  `segachat_retrieve_req`, answered by `segachat_retrieve_resp`, and the
  header widths per board (PhantomLink "SegaChat services", ngage-arena
  community/server.py).
- **SNAP framing and reliability** (`snap.js`): the header, the flags, the
  trailer, 896 bytes a datagram, acknowledgement of every reliable message,
  resends after 1, 2, 4, then every 8 s, never given up; reliable messages
  from 0 after the login, numbered only on a datagram's first message, the
  others packed behind it with 0; sequence-0 messages alone and series with
  stale numbers; everything unacknowledged resent when a quiet client is
  heard again; a session ends after 30 minutes of silence (PhantomLink docs/ARENA.md "Transport" and "SNAP sessions of
  idle players", gcs_snap.c; ngage-arena snap/protocol.md and
  high_seize/protocol.md: separate reliable and unreliable counters, the
  reliable stream must have no gaps).
- **SNAP login** (`snap.js`): operation 44 (name[40], JID[60], game class at
  100, `LC`/`MR` TLVs). Direct: 41 `{0, 0, user id}` at once (PhantomLink,
  Rifts on hardware: "the login answer is enough without the encrypted
  challenge"). Challenge: 64 (280 bytes Blowfish `SNAP-SWAN`: status, salt
  length, salt, encrypted and actual nonce length at 136 and 140, the nonce
  encrypted with SHA-1 of password and salt at 148), 65 (136 bytes: nonce
  length at 0, nonce at 8), 45 (flags 0x7000, sequence 1, the proof's
  acknowledged; 320 bytes `SNAP-SWAN`: name, IPv4 address at 40, port at 44,
  user id at 56), then 1 to that address and 41 `{port, 0, user id}` with
  sequence 2 (ngage-arena snap/protocol.md and protocol.py).
- **Lobbies** (`snap.js`): 71 (36-byte entries: name[16], users, -, max,
  status, id; no 40 after it), 14 (28-byte entries), 3 (by name, then 40),
  72 (criteria; on room attributes it becomes a room search), 6 with 0x1000
  (enter by id or name), 7 with 0x1000 (leave); lobby ids from 1, since
  lobby 0 crashed a client (PhantomLink, ngage-arena high_seize/protocol.md).
- **Rooms** (`snap.js`): 4 (create: name[16], max users, password[16]; the
  creator is in the room), 6 (enter: room id, password[16]; 3 when it does
  not exist, 10 when full), 7, 8 (attributes, kept and passed to the others as
  `{room id, attribute, value}`; STAT is the room's status, MAXI its size),
  9 (read: 9 `{id, attribute, value}` then 40), 10 (users: 24-byte entries),
  11 (rooms of a lobby: 36-byte entries name, users, lobby, status, max, id),
  73 (open rooms of every lobby: 40-byte entries name, lobby, users, -,
  status, max, id; criteria STAT masked, USER fewer than, equality), the
  results 40 `{op, value, 0}` and 39 `{op, reason}` with the request's command
  sequence and lobby flag; 5, 12, 13, 37, 67, 70, 74, 75 answered with success
  (PhantomLink gcs_snap.c, docs/ARENA.md). On entering a room: the room entry
  (op 4), success, each member's entry (op 6) to the newcomer and the
  newcomer's to them, the newcomer's own, then `HOST` (op 8) (ngage-arena
  high_seize/server.py: what two kkClient 2.1 clients needed).
- **Game data** (`snap.js`): 15 to the room and 16 `{count, user ids, data}` to
  some members, passed on with their reliability and the 0x0400 flag, 16
  with its list; 17 is for a game server: dropped, unless the room is a
  service's (PhantomLink gcs_snap.c, and docs/ARENA.md: "game data to the
  room's game server", `SendGameDataToServer`). Passing 17 on to the room or
  to its host starts nothing: tried with Million Dollar Poker, whose players
  send `50 00000001` (the host) and `08 00000000` (each) and wait for a
  dealer.
- **A game's settings** (`settings.js`): the keys of `game.rsc` by the
  framework's own names, from the file's source that Dance Fabulous ships
  beside it (`E:\private\2000AFC7\Arena\game.rss`): `EParamLobbyToJoin`
  (0x200a), `EParamRoomToJoin` (0x200b), `EParamCreateRoomToJoin` (0x2023),
  `EParamRatedLobbies` (0x2022) and the rest. The file is on drive C for most
  games and only on the card for some.
- **Services** (`snap.js` `addService`): a game's server behind its rooms, as
  PhantomLink's `gcs_snap_game`. Its fixed rooms exist before anybody enters
  (made when a player of the class looks with 11, 72 or 73); in its rooms
  every member's game data (15, 16 or 17) goes to the service only, members
  are not told of each other, and the service answers one member with 16
  `{1, that member's id}` from user 0 (`gcs_snap_send_user_data`). Reset
  Generation's phone sends 17 and takes 16 so.
- **Reset Generation** (`resgen.js`, restart-generation's docs/protocol.md):
  the server speaks first in each of its rooms (PING with a word); the game
  sends its messages to the server with 17. CasinoSystem answers log in,
  statistics, rankings, achievements, the friendly list (empty) and the ranked
  casino's Quick Match; a table is a room `table_N`, its address in
  MATCHED_UP `naf://snap.rg.arena.n-gage.com:9090/table_N`. The battle:
  the join handshake, every order acknowledged and passed on, EndTurn when
  every player placed its tile (phase 2) or fired its cannons (phase 5), and
  at a player's own end-turn request in phase 4. A battle starts from a kept
  battle start with as many castles as players, else the smallest bigger one
  (its other castles stay empty), with a new seed and environment. The
  battle starts are those of every page in the room: at each log in the room's
  first page asks the others (`room.js` KIND_GAME_DATA), which send their
  newest one for each number of castles. With none in the room, the players
  are told so by the game's own "matchmaking failed" (LOCK_PLAYER_IN_GAME,
  then UNLOCK_PLAYER) after 30 s.

## Guessed, or chosen where the documents differ

Each is a place to look first when a game does not get on.

- `http.js` closes after every answer unless created with `keepAlive`
  (the servers that worked answered HTTP/1.0 and closed).
- `community.js`: a profile request without a session is taken as the
  page's last login (one player per page) instead of refused. The update
  servlet's empty 200, the download servlet's 404 and the refused upload are
  not from any document.
- `rankings.js`:
  - a row's fourth field is 0 (ngage-arena: "trailing metadata"; PhantomLink
    put a date there). No game seen shows it.
  - `ordering` is `natural` in every request seen: the board's own order,
    which the service knew for each game. Here it is the highest first,
    except for the game classes listed as times (`TIMES`: Ducati Moto's laps,
    Powerboat Challenge's `CHALLENGE_TIMES`); a game not listed whose scores
    are times gets its board upside down.
  - a board nobody is on yet is answered with the asking player's own row,
    rank 1 and score 0, which is not kept (`TAKES_NO_ROWS` lists the games
    that are given the empty list instead). Six of the eight games seen asking
    for a top list do not survive an empty one, so a game not seen yet gets
    the row. It is never another player's.
  - a `getplayer` for a player without a score answers the row with rank 0
    and score 0 (PhantomLink: "getplayer for a player without ranked games
    answers rank 0").
  - the header's fourth field is the first stat of the request, its sixth the
    number of rows; nothing checks either.
  - a match id is a number made from the clock.
  - two players of the same name on two pages of a room are one player on
    the boards.
- `xmpp.js`: the stream header's `from` is the stream's `to` (ngage-arena sent
  a fixed name, so the client does not seem to check). Presence goes nowhere
  and chat is dropped: friends between the pages of a room are not built.
- `snap.js`:
  - the login is `direct` by default; `login: 'challenge'` gives the other
    flow. Which one the N-Gage 2.0 NAF libraries want is not known.
  - the 3-word list headers start with 0 (ngage-arena: a status) where
    PhantomLink puts the game class (71) or nothing checked; op 11 starts with
    the lobby id (PhantomLink only).
  - results carry 12 bytes (PhantomLink) where ngage-arena sent 8;
    acknowledgements have flags 0x6000 like the client's (ngage-arena sent
    0x4000).
  - the user id field of what the server sends is the receiving user's
    (PhantomLink); of relayed game data, the sending user's.
  - up to 16 reliable messages are in flight to a client (PhantomLink sent
    them all at once; ngage-arena one at a time).
  - a game class without configured lobbies gets one named `Lobby`;
    `lobbies: { [gameClass]: [names] }` sets others (a game may look for a
    lobby by name, as Rifts looked for "S79"). A lobby asked for by name (op 3,
    op 6 with a name, op 72 with NAME) is made on first use.
  - when the host leaves, the next member becomes the host and the others get
    a new `HOST`; the room closes when it is empty.
  - a challenge's proof that does not match is accepted; without the
    player's Jabber password (another page's player) the nonce is encrypted
    with SHA-1 of an empty password.
  - one service object answers every game's SNAP host name: a page plays one
    game at a time. Any `snap.<game>.arena.n-gage.com` is answered, since
    what speaks there is the games' common library; Age of Empires III and
    AMF Bowling Pinbusters! needed nothing but their names.
  - what the others change in a room (op 8) waits for a newcomer until it has
    asked for the room's users (op 10), or three seconds: a host's "started"
    status that reached a joiner still reading the room was dropped by its
    library (AMF Bowling; in the runs that went well it happened to come
    later).
  - game data of the game classes in `DATA_DELAY_MS` takes that long to the
    other members: AMF Bowling's start counts on a link that takes time (the
    comment there says how).
  - a logout drops what the player had not acknowledged.
  - Ranked Mode (AMF Bowling, tried on one page) ends with "No Lobby To
    Join" after a room search (op 73 with `STAT` masked 0x30000010): its
    settings have `EParamRatedLobbies`, and how a lobby says its rating is
    not known. A lobby named "Ranked" is not it.

## For the coordinator

- **HTTPS.** ngage-arena says the Launcher posts `authenticateUser` over
  HTTPS (and its TLS listener takes both). The games' config says `http://`.
  `http.js` logs and closes a TLS handshake ("TLS handshake from the guest");
  if the application insists on HTTPS, the TLS has to end in the emulator.
- **The zero-length receive.** High Seize's SDK starts with a zero-capacity
  TCP receive that must complete with zero bytes (ngage-arena
  high_seize/protocol.md): the guest's sockets, not this side.
- **The challenge's redirect.** Operation 45 sends the client to an IPv4
  address and port (`address`, `port` of the server, or `attach(..., {
  address })` per player); the guest then sends operation 1 there, so the
  hub must route that address's UDP 9090 to the same service. The direct
  login keeps the client where it is.
- **Several pages.** Run one `SnapServer` on the site room's host page and
  `attach(playerId, send)` each other player with a `send` over the room
  relay; give each other page `installArena(hub, { remote: new SnapRemote(forward) })`
  and hand what the relay brings to `remote.receive(bytes)`. Each page keeps
  its own `community.js` and `xmpp.js` (accounts need nothing shared).
- **Diagnostics.** `arena.stats()`: the HTTP requests and SOAP operations,
  Jabber stanzas, and SNAP sessions, lobbies, rooms and the last 20 messages
  each way.
