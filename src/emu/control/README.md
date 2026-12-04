# Cross-platform control API

The control API uses HTTP/JSON on loopback. The versioned `/v1` contract remains
compatible with the iOS simulator automation. `GET /v1` lists endpoints and
`GET /v1/capabilities` describes frontend-specific features. Screenshots, icons,
logs and file downloads retain their native content types rather than a JSON
encoding.

Qt enables the listener only with `--debug-control-port <1..65535>`. Android
enables it only when a cold-start Activity Intent carries the integer extra
`debug_control_port` in that range. Neither setting is persisted. With no
argument/extra, neither frontend opens a control socket. Android host clients
can reach the listener through `adb forward tcp:<port> tcp:<port>`. Changing the
Android port requires a new process. The iOS simulator retains its default port
8765 and `-DebugServerPort`; physical iOS builds do not start the listener.

The `control` library owns the transport, endpoint index, jobs, input sequences,
key-name mapping, waits and host file/log I/O. Frontend adapters execute atomic operations on the
frontend's control or UI queue. The native backend shares the Qt and Android
emulator operations; iOS retains its DeviceStore/navigation adapter. Neither
HTTP parsing nor input timing belongs in the emulator kernel or guest services.
A second transport can call the service without duplicating task and input
semantics. Frontends depend on `control`; `control_native` depends on the emulator
libraries. Emulator libraries do not depend on either control target. File/log
I/O runs on control workers after the frontend resolves a path, without holding
the UI queue or Android lifecycle mutex.

The service is constructed only when enabled. Timed operations have four slots
separate from ordinary requests and the long-operation worker, so waits cannot
starve session close or job polling. Extra timed requests receive HTTP 503.
The transport limits connections to 32, headers to 16 KiB and aggregate incoming
bodies to 1 GiB. Binary bodies move through the C++ transport without extra
whole-body copies.

Long operations are jobs. The default request waits for the result; `async=1`
returns a job record and HTTP 202. Records include progress when the underlying
operation provides it, completion/error and timing. Only one long operation
owns the frontend at a time. Polling and waits remain available. Input sequences
run in order, release held input on errors, and are cancelled before an API
launch, close or device operation changes the session. A JSON-RPC batch would
not provide this ordering contract.

API touches bypass host UI event delivery. Guest coordinates refer to guest
pixels; normalized coordinates are relative to the guest picture. Qt and Android
support these two spaces. iOS additionally supports render-surface coordinates.
The native screenshot path reads the guest render texture, which holds the
composited screen (window contents and any GLES surface drawn into it). That
texture is drawn at the scale the frontend shows the screen at, often a
fraction (3.4 times the guest's size, say); the screenshot brings it back to the
guest's size (or `scale` times that) by averaging the texels whose centres fall
in each pixel, so a guest pixel drawn as a block of texels keeps its own value
and text drawn at the full scale comes out smoothed. Its pixels are returned
opaque: the texture's alpha is whatever the last drawing left, and a GLES
surface brings its own, often 0. Only iOS currently
supports a screenshot of the entire host window. Accelerometer injection uses
the guest device's natural axes in m/s², or g with `unit: "g"`. Android and iOS
provide an override; Qt reports this capability as unavailable because its null
sensor backend does not deliver motion samples.

Paths in install requests belong to the machine running the emulator, including
Android's app-accessible filesystem. Clients can upload through `PUT /v1/files`
with a raw body, then pass the resulting `hostPath` to installation. `docs:/`
addresses the frontend's data root; `C:/`, `D:/` and `E:/` address the selected
device's own writable drives, including E underneath a mounted card. Components
of these virtual paths match case-insensitively. `host:` explicitly selects an
absolute host path, including Windows drive letters that would otherwise mean
a guest drive. Other absolute host paths remain accepted. On native frontends,
boot another device before deleting the active one. Config keys returned by a
frontend describe that frontend; iOS-only JIT and performance settings are not
portable.

In Android control mode the host process survives guest exits so that another
API launch can use the same listener. Launches still create EmulatorActivity,
use its profile and wait for its rendering surface. Ordinary Android launches
retain their process-exit behavior.

`GET|PUT /v1/clock` reads or sets the guest clock: `{"unixMs": ...}`, Unix
time in milliseconds. It starts at the host's time and runs on from the value
set until the kernel is created again. N-Gage 2.0's application checks its
certificates against it and refuses to install games from 2019 on, so a
frontend sets a date before that for an N-Gage 2.0 device.

`POST /v1/apps` takes `{"path": ...}` or `{"paths": [...]}` and an optional
`type`, guessed from the extension when absent: `sis` (`.sis`, `.sisx`),
`ngage` (an N-Gage card folder or zip), `ngage2` (`.n-gage`: the file is copied
to `E:\n-gage`, where the N-Gage application finds and installs it itself after
checking its certificate), or `ngage2-direct`. It answers
`{"results": [...], "added": [{uid, name, system}]}`, `added` being the apps
the install made appear.

`ngage2-direct` installs a `.n-gage` file without the N-Gage application, so a
game installs in the same way whether or not it is signed, and starts with
`POST /v1/apps/{uid}/launch` without Games running. The file is a MIME
multipart container (`Content-Description: Ngage-Install-File`) of three
parts: `RetailerInfo` (XML), `Metadata` (a SIS that drops `metadata.xml` and
banner PNGs into `c:\private\20007b38\import`) and `Game` (the game's SIS,
with the same package UID as the Metadata SIS, so installing the Metadata
part after it would replace the game). The control reads the title and
description from `metadata.xml` inside the Metadata part without installing
it, installs the Game part silently to E: (the default install drive when
there is no E:), and writes the registration the game packages lack and the
N-Gage application would otherwise stand in for: `<exe>_reg.rsc` in
`\private\10003a3f\import\apps` and `<exe>_loc.rsc` with the title as caption
in `\resource\apps`, both on the exe's drive. The exe is the one in
`\sys\bin` whose UID3 is the package UID (ONE also installs a helper exe), or
the only one there; a game that cannot be registered is uninstalled again and
the request fails with `install_failed`.
Both files are recorded with the package, so `DELETE /v1/apps/{uid}` removes
them with the game. No icon is registered: the metadata's PNG banners are not
an icon format apparc reads. Its result entry adds `package`, `title`,
`description` and `apps` (`[{uid, name, executable}]`), and the game is listed
in `added` even when it was installed before. The runtime libraries the games
link to come from the N-Gage application's own `.sis`, which still has to be
installed (as `sis`) first.

A phone starts an N-Gage 2.0 game from the N-Gage application, which stays
open behind it, so the game finds the application's PlayServer running. Started
alone, the game starts PlayServer itself, whose window takes the focus from the
game for a moment while the game is still starting (Tetris and Café Solitaire
crash on that). The page therefore starts the application
(`POST /v1/apps/0x20003B78/launch`), waits with `POST /v1/wait
{"until": "ready"}` until the session's app has marked its window group ready
(the app framework does so once the app's UI is constructed; `GET /v1/status`
has it as `session.ready`), then starts the game with
`POST /v1/apps/{uid}/launch {"keep": true}`, which starts an app beside the
programs that run instead of ending the session first.

`GET /v1/ngage2/games` opens Games if needed and reads its PlayServer GamesList
catalogue. `POST /v1/ngage2/games/{uid}/launch` uses the same launch IPC as the
Games GUI. Both endpoints keep the session attached to Games. The guest IPC
agent is embedded in `control_guest`; its SDK sources live in `guest/ngage`.

`GET /v1/web/diag` exists on the web frontend only and returns the counters
behind the player's diagnostics (`src/emu/web/src/diag.cpp`, `web/diag.h`):
`{ "v": 1, "uptimeMs", "speed", "graphics", "audio", "exits" }`. Each part is
built and documented in `src/emu/web/src/diag_<part>.cpp` from the atomics in
`common/webdiag/<part>.h`. Numbers are totals since the page loaded. Like
`GET /v1/net` it is answered without the control lock, so it never reports
"busy".
`POST /v1/web/diag/stop?how=exception|abort|hang` is for tests of the
diagnostics: the thread that runs the guest ends with an exception, aborts,
or stops answering, the next time it goes round its loop
(`src/emu/web/src/diag_exits.cpp`, `thread.cpp`).
It answers `{ "how" }`, and 400 for any other `how`.

`PUT /v1/files?path=<path>&offset=<n>[&size=<total>]` (web frontend only,
`src/emu/web/src/main.cpp`) writes the body at `offset` of the file instead
of replacing the file, so that the page can hand a large download over piece
by piece; `size`, sent with the first piece, sets the file's length up front.
The path is resolved as for a whole-file `PUT`. Offsets and sizes must be
non-negative integers (400 otherwise).

`GET /v1/web/recompiler` and `PUT /v1/web/recompiler` exist on the web
frontend only (`src/emu/web/src/recompiler.cpp`, `web/recompiler.h`) and are
the switch of the ARM to WebAssembly recompiler
(`cpu/src/dyncom/wasmjit`), which is on from the start. `{ "on": false }`
leaves all guest code to the interpreter from the processor's next time
slice; `{ "on": true }` switches it back. For measurements `PUT` also takes
the limits of the next compiled region (`threshold`, `regionInstructions`,
`regionBlocks`, `copiedInstructions`, `batchRegions`, `batchBytes`,
`windowUs`, `registers`) and switches for parts of it (`link`,
`systemCalls`, `splitTransfers`, `exclusive`, `directState`, `pageTable`,
`countExits`), with `"again": true` to have everything compiled anew under
them; `web/recompiler.h` documents each. Both answer `{ "on", "available",
"modules", "regions", "regionInstructions", "moduleBytes", "live",
"compileUs", "compileMaxUs", "refused", "failed", "deferred", "flushes",
"forgotten", "entries", "chained", "instructions" }`, totals since the page
loaded: `available` is false once the browser was found unable to run
compiled code, `instructions` are the guest instructions that ran as
compiled code. `GET ...?exits=1` adds `exits`, how often compiled code went
back to the interpreter by the interpreter's instruction index, counted
while `countExits` is on. The same object is the `recompiler` field of the
speed part of `GET /v1/web/diag`. Like that request it is answered without
the control lock.

`GET /v1/web/slow` and `PATCH /v1/web/slow` exist on the web frontend only
and are a test instrument (`src/emu/web/src/slow.cpp`,
`common/webdiag/slow.h`): `{ "factor": 4 }` makes the emulator behave as on a
processor four times slower, by making the thread that runs the guest, the
graphics thread and the audio mixer wait three times as long as each stretch
of their work took; `{ "threads": { "graphics": false } }` leaves a thread
out. 1 is off, which is how it starts, and nothing in the page sets it. Both
answer `{ "factor", "threads": { "emulation" | "graphics" | "audio": { "on",
"workUs", "waitUs", "waits" } } }`.

`GET /v1/web/input` and `PATCH /v1/web/input` exist on the web frontend only
(`src/emu/web/src/input.cpp`, `web/input.h`). There a key or a touch, from
the page's exports and from `POST /v1/input/key` and `/v1/input/touch` alike,
is copied into a queue, and a thread of its own hands the queue to the window
server: the page's thread must not wait for the emulator's lock. So a key
request is answered once its events are queued, not once the guest has them.
`GET` answers `{ "direct", "thread", "attached", "queued", "posted",
"delivered", "dropped": { "full", "detached", "stale" }, "held", "unpaired",
"delay": { "count", "meanUs", "maxUs", "classes", "recentUs" } }`: `held`
lists the scancodes the guest was last given as down, `unpaired` counts key
events that did not alternate (a down for a key that was down, an up for one
that was not), and `delay` is the time from the
call that handed an event in to the event being in the guest's queue. `PATCH`
is for tests: `{ "reset": true }` starts the counters over, and `{ "direct":
true }` makes the calling thread deliver the events itself, as the build did
before it had the queue (in Firefox that froze the page when a key met a
pixel read). A frontend opts in with `native_frontend::input`; without it the
control API hands its events to the window server directly, as before.

`GET /v1/web/waits` and `PATCH /v1/web/waits` exist on the web frontend only
and are a test instrument too (`src/emu/web/src/waits.cpp`,
`common/webdiag/waits.h`): the account of the time the thread that runs the
guest waits inside a frame without computing, and the switches that put the
build's cures for such waits back to what they replaced, so that both can
be measured in one session. `{ "wake": false }`: a draw command that returns
something is run at the graphics thread's next animation frame instead of
waking that thread. `{ "late": false }`: upstream's rules for the sleep
after an update hold again (every update of a window sleeps until the
emulated screen's next refresh, and an update of the frame buffer does when
it comes between one and two refreshes after the one before) instead of the
web build's, by which only an update that is ahead of the screen sleeps.
`{ "readback": true }`: the screen is read back into the guest's frame
buffer after each composition while it is at the guest's own size, as
upstream does for EKA1 and the web build does not. `{ "spin": false }`: a
guest thread that waits by reading the clock in a loop spins, as it does on
a phone, instead of resting until the clock moves
(`common/webdiag/spin.h` has the rule: only a thread that is alone, whose
loop changes nothing it keeps and makes no other call, and only until just
before the clock's next step). `wake`, `late` and `spin` start
on and `readback` off, and nothing in the page sets them. Both requests
answer `{ "wake", "late", "readback", "spin", "spinning" (the rests and the
loops: `src/emu/web/src/waits.cpp` lists its fields), "commands" and "commandsElsewhere": {
"newBitmap" | "newTexture" | "newBuffer" | "newOther" | "readBitmap" |
"readFramebuffer": { "count", "waitMs" } } (the commands waited for by the
guest's thread, and by every other thread), "wakes": { "asked", "runs",
"lists", "stops" }, "screenUpdate" and "windowUpdate": { "count", "sleeps",
"sleepMs" }, "readbacksLeftOut", "after" and "timer": { "count", "ms" }
(what the guest asked of the kernel's timers itself) }`, all totals since
the page loaded.

`GET /v1/net` exists on the web frontend only and reports the Bluetooth link
between players (`src/emu/web/src/net.cpp`, `services/bluetooth/protocols/web`).
The page owns the transport and hands the emulator whole frames; this endpoint
shows what the emulator makes of them:

| Field | Content |
|---|---|
| `link` | `up`, `self` (our id in the room, 0 while down), `name` (the device name the page gave), `thread` (whether the link's thread was started: it is not until the link first comes up), `dropped` (frames thrown away because the emulator fell more than 8 MB behind; every connection is reset when that happens). |
| `attached` | Whether a guest is running and has a Bluetooth stack. Without one the lists below are empty and `address` is null. |
| `address` | The device's Bluetooth address, `aa:bb:cc:dd:ee:ff`. A new one for every start of the emulator. |
| `peers[]` | `id`, and `address` and `name` once that member's emulator has announced itself (null before); `linked`: a connection was made with it and neither guest has dropped the link since (`KLMDisconnectACL`); `listening`: its guest has an accept pending on a port that is not service discovery's, as it last announced (a game that waits for a connection). |
| `listeners[]` | `protocol` (`l2cap` or `rfcomm`), `port`, `queued` (connections not yet accepted by the guest), `accepting` (the guest has an accept pending). L2CAP port 1 is the guest's own service discovery server. |
| `connections[]` | `peer`, `id` and `initiator` (which together name a connection), `protocol`, `port`, `state` (`connecting`, `queued`, `open`, `closed`), `txBytes`, `rxBytes`, `rxQueued` (received and not yet read by the guest). |
| `totals` | `framesIn`, `framesOut` (since the page loaded), and for the running guest `badFrames`, `seqErrors`, `connectsIn`, `connectsOut`, `refused`, `inquiries`, `selections`, `sdpQueries`. |
| `events[]` | The last 32 operations: `ms` (since the guest started), `op` (`bind`, `listen`, `unlisten`, `accept`, `incoming`, `connect`, `send`, `shutdown`, `close`, `inquiry`, `select` (the answer to the guest's "choose a device": `peer` is the device, or 0 with -1 when nobody was there, with -3 when the player cancelled and with -13 when the guest that asked had ended), `select-asks` (that question was put to the player on the page), `sdp-connect`, `sdp-query`, `set-name`, `acl-disconnect` (the guest dropped the link to a device; `peer` 0 for an address nobody has), `acl-down` (the other guest dropped it; noted 150 ms after its word came, when the link ends here), `call-waits` (a call for a port nobody listens on yet: it waits up to 1.5 s for a listener), `link-setup` (a call that its caller will not confirm, an older build's, from a device with which a link was dropped: it arrives 0.3 s later, or never if its caller gives up in that time), `link-up`, `link-down`, `peer-join`, `peer-announce`, `peer-leave`, `overflow`), `protocol`, `port`, `peer` and `result`, a Symbian error code (0 is success, -36 a lost connection or a dropped link, -34 nobody to connect to, -25 on a `close`: the other side closed its socket (the guest itself is told -36 there, as on a phone), -1 no link to drop, -35 a link that a connect is still bringing up). A connection in `connections[]` that is `connecting` and not the initiator's is a call answered and not confirmed by its caller yet. |

`/v1/net/choice` (web frontend only) is the device a guest asks the player to
choose. A game may ask the phone which Bluetooth device to connect to (the
device selection notifier, `0x100069D1`). With one other member in the room
that member is the answer. With more, and a page that has said that it asks
its player, the guest's request waits, the page gets the event `net-choice`
(also when the request stops waiting), reads the question and answers it:

| Request | Meaning |
|---|---|
| `GET` | `{ "asks", "request", "devices": [{ "peer", "address", "name", "listening" }] }`: whether the page said that it asks, the number of the waiting request (0: none waits) and the members that can be chosen now, lowest id first. `name` is the device's Bluetooth name as its game set it, `listening` as in `peers[]` above. |
| `PATCH { "ask": bool }` | The page has a chooser (or no longer). Until a page says so no request ever waits: the answer is the member with the lowest id. Answers like `GET`. |
| `POST { "request": n, "peer": id }` | The player chose that member: the guest's request completes with its address and name. Answers like `GET`; 409 `stale` when request `n` no longer waits, 404 `no_peer` when that member is not there (the request waits on). |
| `POST { "request": n, "cancel": true }` | The player cancelled: the guest gets `KErrCancel` (-3), as from the phone's own list. |

One request waits at a time; a second gets `KErrInUse` (-14). A guest that
cancels its request takes the question back, and so does the end of the
guest; a request whose thread has ended is found out at the next `GET`.

`GET /v1/net/trace` is the guest's last 4096 socket calls on its Bluetooth
sockets, with the events above among them, oldest first, as text. The
counters say that bytes crossed; this says when the guest asked for them and
when it got them, which is what a game that runs in step with the other
player's depends on. One line each:

```text
<n> <host us> <guest us> <op> <protocol> <port> <asked> <arg> <result> <first bytes in hex>
```

`n` counts the calls since the guest's Bluetooth stack was made. Both times
are microseconds: the host's since then, and the guest's own clock.
`protocol` is `-` where an event has none, and `port` is the port of the
socket's connection, or the one it is bound to while it has none.

| `op` | `asked` | `arg` | `result` |
|---|---|---|---|
| `send` | bytes | 0 | bytes sent, or the error; the bytes follow (the first 40) |
| `recv` | the buffer's size | the flags of the call | bytes that were queued at that moment, or the error of a read refused at once |
| `recv-done` | the buffer's size | the code the read completed with | bytes read; they follow |
| `recv-cancel` | 0 | 0 | 1 when a read was pending |
| `getopt` | the option | its level | the value, or -1 where the inet base class answers |
| `setopt`, `ioctl` | the option or command | its level | 0, or -1 where the inet base class answers; an ioctl's argument follows |
| an event's `op` | 0 | the peer | the event's result |

`?after=<n>` leaves out the lines up to that one and `?max=<count>` stops
after so many, so a long trace can be taken in pieces and a later call can
continue where the last one ended. An `after` beyond the newest line (the
guest was started again) gives the whole trace.

`GET /v1/inet` exists on the web frontend only and reports the guest's TCP and
UDP sockets, which in a browser end in the page (`src/emu/web/src/inet.cpp`,
`services/internet/protocols/web`, the page's `shell/inet.js`). The guest's
resolver gives every name an address of its own in 10.0.0.0/8, the same for a
name every time, and the page is told the name when the guest connects to or
sends to that address; nothing reaches the network unless a service on the
page sends it there. It is answered without the control lock.

| Field | Content |
|---|---|
| `attached` | Whether a guest runs with the page's sockets (its socket server made the protocols). |
| `thread` | Whether the thread that hands the page's answers to the guest was started (with the page's first answer). |
| `sockets[]` | The guest's open sockets: `id` (the number the page knows it by), `proto` (`tcp`, `udp`), `state` (TCP: `idle`, `connecting`, `open`, `peer-ended`, `half-closed`, `ended`, `refused`, `closed`; UDP: `open`, `bound`), `host`, `address` and `port` of its connection (UDP: where it sends when connected), `localPort`, `txBytes`, `rxBytes`, `txDatagrams`, `rxDatagrams`, `queued` (bytes waiting for the guest to read), `error` (the last error, as a Symbian code), `reuse` (`KSoReuseAddr`). |
| `names[]` | Every name the guest looked up: `name`, `address`, `lookups`. |
| `totals` | `lookups`, `opens` (TCP connects), `accepted`, `refused` (nobody on the page took it: the guest got -34), `txBytes`, `rxBytes`, `txDatagrams`, `rxDatagrams`, `dropped` (answers of the page for a socket that was gone, or past the 8 MB the queue holds). |

`GET /v1/inet/trace` is the guest's last 512 calls on those sockets and the
page's answers among them, oldest first, as text, one line each:

```text
<n> <host us> <op> <proto> <socket> <where> <asked> <arg> <result> <first bytes in hex>
```

`where` is `host:port` (the name the guest used, or an address as text), or
`:port` for a socket bound without a peer, or `-`. `?after` and `?max` work
as for `/v1/net/trace`.

| `op` | `asked` | `arg` | `result` |
|---|---|---|---|
| `resolve` | 0 | 0 | the address the name got (a number); `where` is the name |
| `open`, `close` | the address family / 0 | 0 | `close`: 1 when the page was told |
| `connect` | the address | 1 when non-blocking | 0, or the error |
| `send` | bytes | the flags | bytes sent, or the error; the first 16 bytes follow |
| `sendto` | bytes | the local port | the same |
| `recv` | the buffer's size | the flags | bytes waiting at that moment |
| `recv-done` | the buffer's size | the code the read completed with | bytes read; they follow |
| `select`, `select-done` | the events asked for | 0 | those ready |
| `getopt`, `setopt`, `ioctl` | the option or command | its level | the value (-1: not supported), or the code |
| `bind` | the port | 1 with `KSoReuseAddr` | 0, or the error (-14 for a port another socket holds) |
| `shutdown` | the reason | 0 | 0 |
| `page-accept`, `page-data`, `page-end`, `page-datagram`, `page-lost` | what the page handed in: accepted (1) or refused, bytes, the end of its side, a datagram, an answer for a socket that is gone |

The guest's TLS (the SSL patch, `dispatch/src/tls.cpp`) is a passthrough on
the web build (`drivers/src/network/tls_web.cpp`): a session is ready at once
and the bytes cross unencrypted, so a service on the page for port 443 reads
and answers plain HTTP.

## Looking into the guest, and enhancement profiles

These routes are served by `src/emu/enhance` on every frontend that links
`control_native`. The hooks they use exist only on the interpreter (`dyncom`):
`arm::core::set_hooks` puts a call in front of the instruction at an address
without changing guest code, so a hook may sit on a function that runs
thousands of times a frame. On another backend the routes answer, but no hook
is ever hit. The web build's recompiler ends compiled code in front of a
hooked address, so there the interpreter's hook runs as before.

Addresses and UIDs are JSON numbers or hexadecimal strings (`"0xE00A280C"`).
An `at` together with an `image` (an executable's file name, any letter case)
is an offset from the start of that image's code section, resolved for every
process the image is loaded in and again whenever code is loaded or a process
ends. Without `image` it is an absolute address.

| Route | Content |
|---|---|
| `GET /v1/debug/codesegs` | Every code segment: `name`, `path`, `uid3`, `hash` (XXH32 of the code as it is in the file, seed `0x5B001101`), `rom`, `codeBase` (linked address), `codeSize`, `dataBase`, `dataSize`, `bssSize`, `exports`, `romCode`, and `attaches[]` (`process`, `uid`, and where `code` and `data` run there). |
| `GET /v1/debug/threads` | Every thread: `name`, `id`, `process`, `processUid`, `state`, `running`, `regs[16]`, `cpsr`. The running thread's registers are read from the core; pause the emulator for a steady picture. |
| `GET /v1/debug/mem?addr=&len=&process=` | Guest memory as bytes (at most 16 MB). `process` is a UID; without it the process that is running at that moment. Unmapped pages read as zero and `X-Mapped-Bytes` says how much was mapped. |
| `PUT /v1/debug/mem` | `{ "addr", "hex", "process" }`: write bytes. Code that was already translated keeps running as it was. |
| `POST /v1/debug/profile` | `{ "ms": 1000, "limit": 400, "guest": false }`: sample the program counter and the link register for that long, from the request's own thread, and return the most frequent pairs (`limit` of them, at most 200,000) as `top[]` of `[pc, lr, count]`, with `samples` and `distinct`. The program counter stands still while the emulator works for the guest and while no thread runs; the browser build knows those states (`states` true) and also returns `guest` (samples that saw guest code being interpreted), `inCall` (samples inside a system call or a hook) and `calls[]` of `[pc, count]` for the latter, and with `"guest": true` keeps `top[]` to the first kind (`guestOnly` says whether it did). Where the recompiler exists, it is switched off while the samples are taken (and for 30 ms before), since compiled code writes the program counter only where it leaves a function. |
| `GET /v1/debug/standins`, `PATCH /v1/debug/standins` | The host routines that stand in for guest ones (`cpu/include/cpu/dyncom/standin.h`): `enabled`, and `routines[]` with `name`, `address` (null for one found by its code), `found` (blocks translated that start with it), `calls`, `declined` and `instructions` (guest instructions its calls stood in for). `PATCH { "enabled": false }` makes every routine run as the guest's own code from the next call on. Both work before a device is started. |
| `POST /v1/debug/hooks` | `{ "image", "hash", "at", "limit": 16, "stack": 0, "watch": [], "skip": false, "return" }`: hook an address. The first `limit` hits record the registers, `stack` words from the stack pointer, and the value of each `watch` expression; every hit is counted. With `skip` the hooked function returns at once (`return` sets r0), so the hook must be on a function's first instruction. |
| `GET /v1/debug/hooks`, `GET /v1/debug/hooks/{id}` | The hooks with their hit counts; one hook with what it `captured[]` (`regs`, `cpsr`, `stack`, `values`, `thread`). |
| `DELETE /v1/debug/hooks/{id}`, `DELETE /v1/debug/hooks` | Remove one (its last state is returned) or all. |
| `PUT /v1/enhance/profile` | Load an enhancement profile: which addresses of which images begin and end a frame and draw triangles, and how to read a triangle there. The format and its expression language are described in the arcade repository's `docs/enhancements.md` and `catalog/enhance.schema.json`. Returns the status below. `DELETE` unloads it. |
| `GET /v1/enhance` | `available` (a profile is loaded), `engine`, `active` (one of its images is loaded), `replace`, `frames`, `triangles` and `textures` of the last frame, `droppedDraws`, and `hooks[]` with `addresses`, `hits` and `faults` (draws dropped because memory they name is not mapped). The GPU layer: `scale` (the factor it draws at, 0 when it is off; a fraction with `"auto"`), `auto`, `filter`, `flat`, `composed` (pictures it drew), `presents` (presents of the screen it was offered), `passed` (presents at a scale of one that had no 3D in them and were left as the screen made them), `cachedTextures`, `textureUploads`, `keyPixels` (guest pixels filled with the key colour), `resolves` and `resolvedPixels` (times a profile's `resolve` hook read the screen back into the guest's picture, and the pixels it wrote), `layerFailed` (it tried to draw and cannot: no OpenGL, a shader that does not compile, an upside-down screen; the guest then draws its 3D itself). |
| `PATCH /v1/enhance` | `{ "scale": 0\|1\|2\|3\|4\|6\|"auto", "filter": "nearest"\|"linear", "flat": "scaler"\|"smooth"\|"sharp", "replace": bool }`, each optional. `scale` switches the GPU layer: 0 (the default) off, a whole number (up to 8) draws the loaded profile's triangles at that multiple of the screen's size, `"auto"` at the scale the frontend shows the screen at (at most 8). Setting it also sets `replace` (on with the layer, off without), since the layer shows what the guest no longer draws. `filter` is how the triangles' textures are sampled. While the layer is on, everything else the game shows (its menus, text, logos, the 2D over its 3D) is drawn at the same scale, enlarged as `flat` says: `"scaler"` (the default) with xBRZ, an edge-directed pixel-art scaler, which also rounds off the edges of what is over the 3D; `"smooth"` blended between pixels; `"sharp"` a block for each pixel. A `scale` of 1 is the game's own size: nothing is enlarged (`flat` then changes nothing, a picture without 3D is not drawn again, and the screen texture is not read back into the guest's buffer after the layer drew into it), and the layer's use is that the guest no longer draws its 3D itself, which is faster. `replace` alone: whether hooks marked `skip` return from the guest function instead of letting it draw (off by default; for proving a profile). Returns the status above. |
| `GET /v1/enhance/frame` | The last completed frame: `width`, `height`, `vertexLayout`, `vertices` (eight numbers each: x, y, z, w, u, v, colour as `0xAARRGGBB`, and the palette row), `draws[]` (`first`, `count`, `texture`, `blend`, `depth`, `hook`), `textures[]` (with `paletteRows` and `paletteRowStride`, zero for a texture without palette rows) and `target`. |
| `POST /v1/enhance/test-frame` | Show a made-up frame, for testing the layer without a profile; the layer must be on (409 otherwise). The body is what `GET /v1/enhance/frame` returns (`width`, `height`, `vertices`, `draws`, `textures`), where a texture may carry its pixels inline as `data` (base64 of R, G, B, A bytes, `width` × `height` of them) instead of a guest address, or, for a texture with palette rows, `paletteRows` with `indices` (base64 of one byte a texel) and `table` (base64 of R, G, B, A bytes, 256 of them a row); `vertices` may have seven numbers each (no row) when `vertexLayout` lists seven; plus an optional `screen`: `{ "width", "height", "data" }`, a picture that stands in for the guest's screen while the frame is shown (pixels in the key colour `#FF00FF` are where the triangles show). It is drawn at once, also while the emulator is paused, and every time the guest presents after, until a captured frame with triangles replaces it, the layer is switched off, or `DELETE /v1/enhance/test-frame` removes it. `tools/re/layertest.py` in the arcade repository uses it. |
| `GET /v1/enhance/texture?index=`, `GET /v1/enhance/target` | A texture of that frame, or the buffer the guest draws into, read from guest memory now: two little-endian words (width, height), then R, G, B, A bytes. A texture with palette rows comes through each of its palettes, one picture under another (height × rows; 422 past 16 million pixels). |

`enhance::set_sink` (`enhance/enhance.h`) hands every completed frame to
whatever draws it, on the thread that runs the guest. The GPU layer
(`enhance/src/layer.cpp`) is that sink while it is on, and also the screens'
`screen_compositor` (`services/window/screen.h`): every time the guest presents,
also without 3D in the picture (except at a scale of one, where such a picture
is left alone), it draws the screen texture again at its scale:
the guest's picture enlarged as `flat` says, with the triangles where it has
the key colour. How, and what it gets wrong, is in the
arcade repository's `docs/enhancements.md`. `GET /v1/screenshot` stays at the
guest's size, with the layer's picture scaled down into it.
