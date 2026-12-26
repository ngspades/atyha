---
name: atyha
description: Add online multiplayer to a game with NO server to host, run or pay for, using Atyha: players join a friend's match by a short room code (HK4M-7TRW) and connect directly over WebRTC (no game server, no signaling server). Use it when someone wants to add multiplayer, online co-op, versus, "play with a friend", invite codes, room codes, a lobby, LAN-less online play or WebRTC data channels to a game, or uses the `atyha` npm package, the Atyha Unity package, the Godot addon, the C library, the Go module or the Rust crate. Works for browser games (PixiJS, Phaser, Three.js, Babylon.js, Kaplay, plain canvas), Node, Unity, Godot 4, C/C++, Go and native Rust.
license: MIT
---

# Atyha: P2P multiplayer by room code

Atyha gives a game **online multiplayer with no server**: nothing to host, run, scale or pay for. One player
**hosts** a room and others **join** it by typing a short code. The two sides find each
other through public Nostr relays (the WebRTC offer and answer travel there, encrypted), then talk directly over
WebRTC data channels. The developer deploys nothing: no game server, no signaling server, no accounts.

- Repository: https://github.com/ngspades/atyha (MIT). Docs: https://ngspades.github.io/atyha/
- Every implementation speaks the same protocol, so a browser player can join a room hosted by a Unity, Godot,
  C, Go or Rust build, and the other way round.

## Is Atyha the right tool?

Good fit: co-op and versus games for friends, party games, jams and prototypes, turn-based games, small
real-time games (2 to about 8 players), anything where "send your friend a code" is the whole lobby.

Poor fit, say so to the user: games that must keep running when the host leaves, MMOs or rooms of dozens of
players, competitive games that need a trusted server against cheating, or matchmaking with strangers at scale
(the directory helps with discovery, but there is no ranking or skill matching).

## Step 1: find the platform, read its reference

Look at the project before writing code (package.json, `*.csproj`/`Packages/manifest.json`, `project.godot`,
`CMakeLists.txt`, `go.mod`, `Cargo.toml`), then read the one reference that applies:

| The game is in | Read | Package |
| --- | --- | --- |
| a browser (any JS/TS engine or canvas), Electron, Node | [references/javascript.md](references/javascript.md) | `npm i atyha` |
| Unity (C#), or another .NET program | [references/unity-csharp.md](references/unity-csharp.md) | `com.ngspades.atyha` by git URL |
| Godot 4 | [references/godot.md](references/godot.md) | `godot/addons/atyha` (pure GDScript, web too) + the WebRTC plugin |
| C or C++ (own engine, SDL, raylib, Emscripten) | [references/c.md](references/c.md) | CMake, `atyha/c` |
| Go (Ebitengine, servers, bots) | [references/go.md](references/go.md) | `go get github.com/ngspades/atyha/go` |
| Native Rust (Tokio) | [references/rust.md](references/rust.md) | Cargo Git dependency with `rtc` |

Then read [references/netcode.md](references/netcode.md) to decide **what** to send. Atyha gives you the
connection; the game still has to choose a sync model.

For JavaScript games, start from [templates/atyha-net.js](templates/atyha-net.js). It is a tested,
engine-agnostic module with host and join, relaying through the host, a player roster, messages to everyone or
to one player, and leave detection. Copy it into the game rather than rewriting the same logic.

## Core concepts (the same everywhere)

- **App id.** Every call takes `app`. It is the only thing that separates this game's rooms (and its public
  directory) from every other program on the same relays. **Generate a random one once** (16 or more random
  characters, for example `my-game-` plus 16 hex digits from a secure random source), put it in a constant, and
  never change it after release, because builds with different ids cannot see each other. Never use a short
  guessable id like `my-game`, and never reuse the ids from the docs (`atyha-example`, `ngspades`).
- **Host and joiners.** The host opens a room and gets a code. Joiners connect to the host only, so the topology
  is a star. To let joiners talk to each other, the host relays (the JS template does this). The host is the
  natural authority for game state.
- **Codes.** 8 characters, shown as `HK4M-7TRW`. Parsing ignores case, spaces and the dash, so accept whatever
  the player types or pastes. Use `displayCode()` (or the platform's equivalent) to show it.
- **Meta.** A small JSON object each side sends the other during the handshake: the joiner's player name, id
  and game version; the host's room name. The host can refuse a joiner from its meta (wrong version, room full)
  with a reason string the joiner receives.
- **Two channels per connection.** `reliable` is ordered and retransmitted (chat, events, "player left",
  inputs of turn-based games, anything that must arrive once). `unreliable` is unordered with no retransmits
  (positions and other state that is stale a moment later). Both carry text or binary.
- **Password (optional).** Same password on both sides. It is checked with CPace (a PAKE), so it never travels
  and cannot be guessed offline by anyone watching the relays. A wrong one fails with `wrong_password`.
- **Directory (optional).** A host can list its room publicly; any client can list the open rooms of the app
  and join one by its code. Listing makes the code public. Listings carry a proof of work against spam.
  The host can take the room off the list while it stays open (when it is full) and list it again later.
- **Errors when joining** (same names everywhere): `bad_code` (not a code), `no_relay` (no relay reachable,
  usually offline), `no_room` (no host with that code is open, or a different app id), `wrong_password`,
  `rejected` (the host refused: show its reason), `no_answer` (the host stopped answering), `cancelled`.
- **Timing.** Opening a room or joining takes a few seconds (relays, then ICE gathering of up to 5 s; no
  trickle ICE). Show a "connecting…" state. After that, latency is the direct path between the players.
- **NAT.** The default ICE server is Google's public STUN, which works on most home networks. Some corporate,
  school or mobile networks need a TURN server: pass it as `ice` on the host and Atyha forwards it to the joiners.
  If a join fails after the handshake with "the connection did not open / failed", that is the cause.

## Step 2: integrate, in this order

1. **Install** the package for the platform (see its reference) and add the generated app id constant.
2. **Lobby UI.** A "Host" button that shows the code (big, selectable, with a copy button), a code field and a
   "Join" button, an optional password field, and a status line. Map every join error to a plain sentence (table
   below). Disable the buttons while connecting.
3. **Network layer.** One module owns the Atyha objects and exposes `host()`, `join(code)`, `send(msg, opts)`,
   callbacks for messages, players joining and leaving, and `close()`. In JS, copy `templates/atyha-net.js`.
4. **Messages.** Give every message a type field. Choose reliable or unreliable per type. Add a protocol version
   to the joiner's meta and refuse mismatches in the host's admit hook, so old builds get a clear "update the
   game" message instead of desyncing.
5. **Game loop.** Apply received messages to game state, and send at a fixed rate (10 to 30 Hz is plenty for
   most games), not once per rendered frame. Interpolate remote entities between updates.
6. **Players leaving.** Remove their entities. When the host leaves, the room is gone: show "the host left" and
   return joiners to the lobby. The host should close the room (`close()`) when the match ends or the game
   quits, so the code stops working and a listed room disappears from the directory.
7. **Test** with two instances (two browser windows, two editor or player instances, two processes) on one
   machine first, then across two networks (for example a phone hotspot) to exercise NAT traversal.

Suggested error messages:

| code | Tell the player |
| --- | --- |
| `bad_code` | That doesn't look like a room code. |
| `no_relay` | Can't reach the matchmaking network. Check your internet connection. |
| `no_room` | No open room with that code. Check it, or ask your friend for a new one. |
| `wrong_password` | Wrong password. |
| `rejected` | The host refused: *reason*. (room full, game already started, different version...) |
| `no_answer` | The host stopped answering. Try again. |
| connection failed after joining | Couldn't connect directly to the host (a strict network may need a TURN server). |

## Pitfalls to avoid

- Do not trust joiners: they run their own code. Validate what they send on the host; let the host decide
  scores, hits and anything that matters. The JS template stamps the sender id on the host side so a joiner
  cannot impersonate another player.
- The unreliable channel can deliver out of order: put a sequence number or timestamp in state messages and drop
  older ones.
- Do not send a message the moment the connection opens on the host side without knowing the other side is
  listening. The JS template waits for a `hello` from the joiner before sending it anything.
- WebRTC reports "disconnected" for short network hiccups. Wait a few seconds (or for "failed"/"closed")
  before treating a player as gone.
- Browsers throttle background tabs (timers and `requestAnimationFrame`), so a host in a hidden tab updates
  slowly. Mention it to players, or drive the network on a `setInterval` rather than on rendering.
- Keep messages small. JSON is fine for prototypes; for many entities at 20 Hz or more, send binary
  (`Uint8Array`, `ArrayBuffer`, `byte[]`, `PackedByteArray`).
- Unity: `com.unity.webrtc` does not run on WebGL builds. There, use the signalling core with the browser's own
  WebRTC through a `.jslib` (see the Unity reference).

## Verifying an integration

- Two instances connect by code and each sees the other's player move; a third sees both.
- A wrong code fails with `no_room` within about 25 s; a wrong password fails with `wrong_password`.
- A full room refuses with its reason; a different protocol version is refused.
- Closing a joiner removes its player for everyone within a few seconds; closing the host sends joiners back to
  the lobby with a message.
