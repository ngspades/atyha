# What to send: choosing a sync model

Atyha gives every pair of players an open connection with a reliable and an unreliable channel. The game still
decides what goes over it. Pick the simplest model that fits the game.

## 1. Owner-sends-state (start here)

Each player is the authority over its own character and sends its state (position, velocity, animation, facing)
at a fixed rate on the **unreliable** channel. Everyone draws the others interpolated. Shared things (pickups,
enemies, the score, the timer) are owned by the host, which sends them the same way, and joiners send requests
("I picked up coin 7") on the **reliable** channel for the host to accept or refuse.

- Easy, feels instant for the local player, fine for co-op and casual versus.
- Cheating is possible (a player can lie about its own position). Acceptable among friends.

```js
// every 50 ms (20 Hz)
net.send({ t: 'me', seq: seq++, x, y, vx, vy, anim }, { reliable: false });

// on receive
if (msg.t === 'me') {
  const p = players.get(fromId);
  if (msg.seq <= p.seq) return;          // unordered channel: drop stale packets
  Object.assign(p, { seq: msg.seq, tx: msg.x, ty: msg.y, vx: msg.vx, vy: msg.vy, anim: msg.anim });
}
```

## 2. Host-authoritative (inputs up, state down)

Joiners send only their **inputs** (pressed keys, aim angle, actions) to the host. The host runs the whole
simulation and broadcasts snapshots of the world. Joiners render the snapshots interpolated and may predict their
own character locally, then correct towards the host's position.

- Fair (the host decides everything), no desync, simplest to reason about for physics and collisions.
- Joiners feel their round-trip time on their own character unless you add client-side prediction.
- The host's machine does all the work and has zero latency (a "host advantage"): acceptable for most games.

```js
// joiner, 30 Hz: inputs on unreliable, plus edge events (jump, shoot) on reliable
net.send({ t: 'in', seq: seq++, left, right, up, down, aim }, { reliable: false });
if (justPressedFire) net.send({ t: 'fire', aim }, { to: net.hostId });

// host, 20 Hz: one snapshot of everything
net.send({ t: 'snap', tick, ents: world.map((e) => [e.id, e.x | 0, e.y | 0, e.state]) }, { reliable: false });
```

## 3. Turn-based and event-based games

Card games, board games, puzzle duels, trivia: send each **action** on the **reliable** channel, never state on a
timer. The host validates the action, applies it and broadcasts the result. The channel is ordered, so everyone
applies the same actions in the same order. Use the host's random numbers (or a seed the host sends) so every
machine computes the same outcome.

```js
// joiner
net.send({ t: 'play', card: 'Q♠' }, { to: net.hostId });
// host: check it is that player's turn and the move is legal, then
net.send({ t: 'played', by: fromId, card: 'Q♠', next: nextPlayerId });
```

## 4. Lockstep (only if you know you need it)

Every machine runs the same deterministic simulation and exchanges only inputs per tick; nobody advances until it
has everyone's inputs for that tick. Very low bandwidth for RTS-style games with many units, but it needs a fully
deterministic engine (no floating-point differences across machines, fixed tick order) and stalls on the slowest
player. Most JS engines and physics libraries are not deterministic across browsers; avoid unless the user asks.

## Practical rules

- **Fixed send rate**, independent of the frame rate: 10 to 30 Hz for movement, 20 Hz is a good default.
- **Interpolate** remote entities: move them a fraction of the way to the last received position each frame
  (`x += (tx - x) * 0.2..0.3`), or buffer 100 ms of snapshots and interpolate between two of them for smoother
  results. Extrapolate with the last velocity only for short gaps.
- **Sequence numbers** (or the host's tick) on every unreliable message; drop anything older than what you have.
- **Message types.** A short `t` field and short keys. Switch to binary when sending many entities: a
  `DataView` over an `ArrayBuffer` with fixed-size records (type byte, uint16 entity id, int16 x and y) is
  usually 5 to 10 times smaller than JSON.
- **Size.** Keep each message well under 16 KB (a safe size for WebRTC data channel messages across
  implementations). Chunk anything larger (a level, a save) on the reliable channel.
- **Joining mid-game.** When a player joins, the host sends it the full current state once (reliable), then
  deltas as usual.
- **Versioning.** Put a protocol version in the joiner's meta and refuse mismatches in the host's admit hook.
- **Host leaving** ends the session: joiners are connected only through the host, so once it is gone they
  cannot reach each other. If the game must survive it (host migration), prepare while the host is still there:
  the host names a successor, the successor opens a backup room and the host shares its code with everyone, and
  the host keeps the successor's copy of the game state up to date. When the host drops, the others join the
  backup room. This is advanced; do it only if the user asks.
- **Pause and tabs.** A browser host in a hidden tab gets throttled timers; consider pausing the game, or telling
  players to keep the host's window visible.
