# Atyha for TypeScript

**Multiplayer with no server:** nothing to host, run or pay for; players join by room code and connect directly.

The reference implementation of [Atyha v1](https://github.com/ngspades/atyha/blob/main/spec/atyha-v1.md), for browsers and Node: join a host by a short room
code (`HK4M-7TRW`) over WebRTC, signalled through public Nostr relays, with an optional password (CPace). It
reproduces [the test vectors](https://github.com/ngspades/atyha/blob/main/vectors/atyha-v1.json); every other implementation is checked against it.

Documentation: <https://ngspades.github.io/atyha/>. Licence: MIT. Dependencies: `@noble/curves`, `@noble/hashes`, `@noble/ciphers` (audited, no native code).

```
pnpm add atyha
```

## With WebRTC (the recommended profile)

```ts
import { hostPeers, joinPeer, displayCode, JoinError } from 'atyha';

const host = hostPeers({
  app: 'my-game-3f9a6c1e7b2d4a80', // your own long random id: rooms (and the directory) of another app are never seen
  password: '',                   // optional, any length
  meta: { name: "Gustavo's room" },
  onOpen: () => console.log('code', displayCode(host.code)),
  admit: (meta) => null,          // or a refusal ("room full")
  onPeer: (peer) => {
    peer.reliable.onmessage = (e) => peer.reliable.send('echo ' + e.data);
  },
});

try {
  const peer = await joinPeer({ app: 'my-game', code: 'hk4m 7trw', password: '', meta: { player: 'p1' } });
  peer.reliable.send('hi');               // ordered, reliable
  peer.unreliable.send(new Uint8Array(3)); // unordered, no retransmits
} catch (e) {
  if (e instanceof JoinError && e.code === 'wrong_password') { /* ask for it */ }
}
```

`Peer` is `{ pc, reliable, unreliable, meta }`. No trickle ICE: each side waits for gathering to complete (at most
5 s). In Node pass `RTCPeerConnection` from `node-datachannel/polyfill`. `ice` sets STUN/TURN (default
`stun:stun.l.google.com:19302`); the host's list is sent to its joiners, who use it.

**Choose a random `app` id** (16 or more random characters, generated once and kept in your program): it is the only thing
that separates your rooms, and your directory if you list them, from every other program using Atyha. A short id like
`my-game` is shared with whoever else picked it, spam included.

## Signalling only (bring your own WebRTC)

```ts
import { Host, join } from 'atyha';

const host = new Host({
  app: 'my-game',
  onOffer: async ({ sdp, meta, joiner }) => ({ sdp: await makeAnswer(sdp) }), // or { reject: 'room full' }
});

const { sdp, hostMeta } = await join({
  app: 'my-game', code, password,
  makeOffer: async (ice, hostMeta) => makeOffer(ice), // a complete offer SDP
});
```

Errors are `JoinError` with `code`: `bad_code`, `no_relay`, `no_room`, `wrong_password`, `rejected` (the host's
reason in `message`), `no_answer`, `cancelled` (pass an `AbortSignal` as `signal`).

## API

- Codes: `generateCode()`, `parseCode(text)` (canonical code or `null`), `displayCode(code)`, `ALPHABET`,
  `CODE_LENGTH`.
- `Host` (`code`, `open`, `close()`), options `app, code?, password?, ice?, meta?, onOffer, onOpen?, helloBudget?
  (20/min), bus?, log?`.
- `join(options)`: `app, code, password?, meta?, makeOffer, timeoutMs? (25 s), signal?, bus?, log?`.
- `hostPeers`, `joinPeer`: the same with the DataChannel profile.
- Transports: `nostrBus({ relays?, WebSocket? })` (the default), `memoryHub()` for tests, `DEFAULT_RELAYS`.
- `topicOf(app, code)`, `PROTOCOL`, `KIND`.
- Directory: `listed` on `Host` (see above), `host.setListing(partial)`, `host.unlist()`,
  `host.list(listed?)`, `host.listed`, `listRooms({ app, minPow?, bus?, relays?,
  WebSocket?, onChange?, log? })` returning `{ rooms(), close() }`, `dirTopicOf(app)`, `nostrDirBus`, `memoryDirHub`,
  `eventId`, `leadingZeroBits`, `mine`, `mineSync`, `HOST_POW` (18), `LISTER_MIN_POW` (16).

## Directory: listing open rooms (version 0.2)

A host can list its room in a directory of its app (spec section 11), so that people see the open rooms without
knowing a code. Listing makes the code public: anyone can join a listed room (a password room is listed with
`password: true`, and the password still decides who gets in). It is opt-in; a room that is not listed works as before.

```ts
import { Host, listRooms } from 'atyha';

const host = new Host({
  app: 'my-game',
  password: 'pw',                       // listed as password: true
  listed: { name: 'Sala do Gustavo', max: 4, players: 1 }, // listed once the room is open
  onOffer: async ({ sdp }) => ({ sdp: await makeAnswer(sdp) }),
});
host.setListing({ players: 2 });        // sent at once: the listing follows the room

const list = listRooms({ app: 'my-game', onChange: (rooms) => show(rooms) });
list.rooms();   // [{ code, name, players, max, password, pow, seen }]
// a joiner takes the code of an entry and joins as usual
list.close();
```

`listed` takes `name` (at most 32 code points, no control characters, default ""), `max` (1 to 255, required), `players`
(the host included, default 1), `password` (default: whether a password was given), `pow` (bits of proof of work, 1 to
40, default 18) and `dirBus`. A value out of range throws; nothing is clamped. `setListing` changes only `name`,
`players` and `max`. The host says `gone` when it closes or is unlisted. Each `room` and `gone` carries NIP-13 proof of work: a lister
ignores those below `listRooms({ minPow })` (default 16 bits), which makes spam cost work. Mining runs in slices, so
it does not block the page. `listRooms` drops an entry 75 s after its last announcement, and keeps the first
publisher of a code (a later one cannot take over the entry). `minPow` must be 1 to 40.

A room can leave the list and stay open. `host.unlist()` publishes the `gone` and stops announcing; the code still
works. `host.list()` lists the room again. A 2-player room that is on the list only while it has a free seat:

```ts
import { hostPeers, type Peer } from 'atyha';

let playing = true;
let guest: Peer | null = null;
const host = hostPeers({
  app: 'my-game',
  listed: { name: 'Sala do Gustavo', max: 2 },      // players: 1, the host
  admit: () => (guest ? 'room full' : null),        // someone may still have the code
  onPeer(peer) {
    if (guest) return peer.pc.close();              // two joined at the same moment
    guest = peer;
    host.unlist();                                  // full: off the list, the room stays open
    peer.reliable.addEventListener('close', () => {
      guest = null;
      if (playing) host.list();                     // a free seat: listed again, same values
    });
  },
});
// when the game ends: playing = false; host.close();   (list() throws after close())
```

- `host.unlist()`: does nothing when the room is not listed. `host.close()` unlists too.
- `host.list(listed?)`: takes the same object as the `listed` option, checked the same way, and also works on a host
  created without `listed`. With no argument it uses the last listing. It starts at once when the room is open, else
  when it opens. It throws when a value is out of range, when there is no earlier listing to use, when the room is
  listed already and you pass a listing (use `setListing`, or `unlist()` first), and after `close()`. With no argument
  on a listed room it does nothing.
- `host.listed`: whether the room is listed now (or will be, once it opens).
- `host.setListing(partial)` while the room is not listed publishes nothing: the change is kept for the next `list()`.
  It throws when the host never had a listing.

`dirTopicOf(app)`, `parseDirMessage`, `nostrDirBus({ relays?, WebSocket? })` and `memoryDirHub()` (tests) are the
lower layer, as the room's bus is for the exchange.

## Browser bundle

`pnpm run build:global` writes `dist/atyha.global.js`, one script that defines the global `Atyha` (for pages and
Emscripten programs that load plain scripts, `--pre-js`).

## Tools

- `pnpm test`: the CPace vectors of draft-irtf-cfrg-cpace-21, codes and the session over an in-memory bus.
- `pnpm run vectors`: writes `../vectors/atyha-v1.json`.
- `node tools/peer.ts host|join <code> [--app A] [--password P]`: the reference peer for interop tests.
- `node tools/sigpeer.ts host|join <code> [--app A] [--password P]`: signalling only, with fake SDP strings, for
  interop tests of implementations that run without WebRTC.
- `node tools/relaycheck.ts <relays...>`: which relays deliver an Atyha event, and how fast.
- `pnpm run example:web`: builds `examples/web/` (host or join from a page).
