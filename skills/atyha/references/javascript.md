# Atyha in JavaScript and TypeScript (browsers, Electron, Node)

The `atyha` package is the reference implementation. It ships TypeScript types and has no native code; its only
dependencies are the audited `@noble` crypto libraries. Node 20 or newer.

## Install

With a bundler (Vite, webpack, esbuild, Parcel, Next.js, the PixiJS and Phaser templates...):

```bash
npm i atyha        # or pnpm add atyha / yarn add atyha / bun add atyha
```

```js
import { hostPeers, joinPeer, displayCode, parseCode, JoinError, listRooms } from 'atyha';
```

Without a bundler (one HTML file, a game jam page), load the global build. It defines `window.Atyha`:

```html
<script src="https://unpkg.com/atyha/dist/atyha.global.js"></script>
<script>
  const { hostPeers, joinPeer, displayCode, JoinError } = Atyha;
</script>
```

To use `templates/atyha-net.js` that way, replace its `import ... from 'atyha'` line with
`const { hostPeers, joinPeer, displayCode, JoinError } = window.Atyha;` and load it as a module after the
global script.

In Node there is no `RTCPeerConnection`: install `node-datachannel` and pass its polyfill.

```js
import { RTCPeerConnection } from 'node-datachannel/polyfill';
joinPeer({ ..., RTCPeerConnection });
```

## The fast path: templates/atyha-net.js

Copy [../templates/atyha-net.js](../templates/atyha-net.js) into the game's source (for example
`src/net/atyha-net.js`). It wraps `hostPeers`/`joinPeer` into a small API and has been tested with a host and two
joiners over the real public relays:

```js
import { createNet, JoinError } from './net/atyha-net.js';

const APP_ID = 'my-game-3f9a6c1e7b2d4a80'; // generate your own once, see SKILL.md

const net = createNet({
  app: APP_ID,
  password: '', // optional
  onPeerJoin: (id, meta) => spawnPlayer(id, meta),
  onPeerLeave: (id) => despawnPlayer(id),
  onMessage: (msg, fromId, { reliable }) => handle(msg, fromId),
  onHostLeft: () => backToLobby('The host left the game.'),
});

// Host
const code = await net.host({ maxPlayers: 4, meta: { name: 'Ana', version: 1 } });
showCode(code); // "HK4M-7TRW"

// Joiner
try {
  await net.join(typedCode, { meta: { name: 'Bia', version: 1 } });
} catch (e) {
  showError(e instanceof JoinError ? e.code : 'failed', e.message);
}

net.send({ type: 'chat', text: 'gg' });                          // everyone, reliable
net.send({ type: 'state', seq, x, y }, { reliable: false });    // everyone, unreliable
net.send({ type: 'welcome', level: 3 }, { to: playerId });      // one player
net.id;        // this player's id (random unless you pass `id` to createNet)
net.isHost;    // true on the host
net.hostId;    // the host's player id
net.players;   // Map of every other player: id -> meta
net.room;      // the atyha Host object (host only): net.room.setListing({ players: 3 }), .unlist(), .list()
net.close();   // leave; the host closes the room for everyone
```

How it behaves:

- Star topology: a joiner's message with no `to` reaches the host and is relayed to every other joiner on the
  same kind of channel; a message with `to` is relayed only to that player.
- The host replaces the sender id of every relayed message with the id of the connection it came from, so
  `fromId` can be trusted on every machine.
- After `join()` resolves, `onPeerJoin` fires for the host and for every player already in the room.
- `maxPlayers` counts the host. Joiners beyond it are refused with `rejected` and the reason `room full`.
- A player whose connection fails, closes or stays "disconnected" for 3 s is removed everywhere.
- To refuse other joiners (wrong version, match started), edit the `admit` function in `host()`. It receives the
  joiner's meta and returns a reason string or `null`.
- `host({ listed: { name, max } })` also lists the room in the public directory (see below).

## The library API directly

Use this when the game needs something the template does not do, or in TypeScript projects that want the types.

```ts
import { hostPeers, joinPeer, displayCode, JoinError, type Peer } from 'atyha';

const host = hostPeers({
  app: APP_ID,
  password: '',                      // optional
  meta: { name: "Ana's room" },      // sent to every joiner whose password was right
  ice: [{ urls: 'stun:stun.l.google.com:19302' }], // optional; also sent to joiners (add TURN here)
  admit: (meta) => null,             // or a refusal reason: 'room full'
  onOpen: () => console.log(displayCode(host.code)), // the room is reachable now
  onPeer: (peer: Peer) => {          // a joiner, both channels open
    peer.meta;                       // the joiner's meta
    peer.reliable.onmessage = (e) => {};
    peer.unreliable.onmessage = (e) => {};
    peer.pc;                         // its RTCPeerConnection (watch connectionstatechange for leaves)
  },
});
host.code; host.open; host.close();

const peer = await joinPeer({
  app: APP_ID,
  code: 'hk4m 7trw',                 // any case, spaces or dash
  password: '',
  meta: { player: 'p1' },
  timeoutMs: 25_000,                 // optional
  signal: abortController.signal,    // optional: cancel ("cancelled")
});
peer.meta;                           // the host's meta
peer.reliable.send('hi');            // string, ArrayBuffer or typed array
peer.unreliable.send(new Uint8Array([1, 2, 3]));
```

- Channels have `binaryType = 'arraybuffer'`. Text arrives as a string, binary as an `ArrayBuffer`.
- `joinPeer` rejects with `JoinError` (`e.code` is one of `bad_code no_relay no_room wrong_password rejected
  no_answer cancelled`; for `rejected`, `e.message` is the host's reason), or with a plain `Error` when WebRTC
  could not connect after the handshake (NAT: a TURN server is needed).
- `hostPeers` and `joinPeer` accept `RTCPeerConnection` (Node polyfill), `log` (a function receiving relay log
  lines, useful to debug), and `bus` (tests: `memoryHub()` runs everything in memory, no network).
- Codes: `generateCode()`, `parseCode(text)` (canonical code or `null`), `displayCode(code)`.
- A host may pass its own `code` (for example to reopen the same room after a reload).

## Signalling only (your own WebRTC setup)

`Host` and `join` exchange one complete offer and one complete answer and leave the peer connection to you:

```ts
import { Host, join } from 'atyha';

const host = new Host({
  app: APP_ID,
  onOffer: async ({ sdp, meta, joiner }) => ({ sdp: await makeAnswer(sdp) }), // or { reject: 'room full' }
});

const { sdp, hostMeta } = await join({
  app: APP_ID, code, password,
  makeOffer: async (ice, hostMeta) => makeOffer(ice), // a complete offer SDP: wait for ICE gathering
});
```

## Directory: listing open rooms

```ts
import { hostPeers, listRooms, displayCode } from 'atyha';

const host = hostPeers({
  app: APP_ID,
  listed: { name: "Ana's room", max: 4, players: 1 }, // published once the room is open
  onPeer, onOpen,
});
host.setListing({ players: 2 });  // update when players join or leave; host.close() removes the listing
host.unlist();                    // off the list, the room stays open and its code still works
host.list();                      // listed again, with the last values

const list = listRooms({ app: APP_ID, onChange: (rooms) => render(rooms) });
// rooms: [{ code, name, players, max, password, pow, seen }]; join one with its code as usual
list.close();
```

`name` is at most 32 characters; `max` is 1 to 255 and required. Listing a room makes its code public (a
password room is listed with `password: true` and still needs the password). An entry disappears 75 s after its
last announcement. Mining the listing's proof of work takes a moment and runs in slices, so it does not block the
page.

- `host.unlist()` does nothing when the room is not listed.
- `host.list(listed?)` takes the same object as the `listed` option and also works on a host created without it. It
  throws on a value out of range, with no argument when the host never had a listing, with an argument when the room is
  already listed (use `setListing`, or `unlist()` first), and after `close()`.
- `host.listed` tells whether the room is listed now, or will be once it opens.
- `host.setListing()` while the room is not listed only keeps the change for the next `list()`. It throws when the
  host never had a listing.

A 2-player room that is on the list only while it has a free seat, with the template:

```js
const net = createNet({
  app: APP_ID,
  onPeerJoin: () => { if (net.isHost) net.room.unlist(); }, // full
  onPeerLeave: () => { if (net.isHost) net.room.list(); },  // a free seat again
});
await net.host({ maxPlayers: 2, listed: { name: "Ana's room", max: 2 } });
```

Keep refusing joiners when the room is full (`maxPlayers`, or `admit` with the library API): a player may still have
the code after the room leaves the list.

## Wiring into common engines

The network layer is independent of rendering. Apply messages to game state as they arrive and send on a timer.

PixiJS v8:

```js
app.ticker.add((time) => {
  movePlayer(me, input, time.deltaTime);
  for (const p of remotePlayers.values()) {
    p.sprite.x += (p.targetX - p.sprite.x) * 0.3; // interpolate toward the last update
    p.sprite.y += (p.targetY - p.sprite.y) * 0.3;
  }
});
setInterval(() => net.send({ t: 'pos', seq: seq++, x: me.x, y: me.y }, { reliable: false }), 50);
```

Phaser 3: create `net` in the scene's `create()`, apply messages to sprites in `onMessage`, interpolate in
`update(time, delta)`, and call `net.close()` on the scene's `shutdown` event.

Three.js / Babylon.js: the same, with `renderer.setAnimationLoop` or `scene.onBeforeRenderObservable` for
interpolation, sending positions and rotations (quaternions) at 10 to 20 Hz.

## Testing

- Two browser windows side by side on one machine. Keep both visible: a hidden tab is throttled.
- Automated: Playwright can open two pages, click Host in one, read the code, type it in the other.
- Without the network: pass `bus: memoryHub()` (same hub object) to both sides in unit tests.
