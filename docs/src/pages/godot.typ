#import "../template.typ": *


#link("https://github.com/ngspades/atyha/blob/main/spec/atyha-v1.md")[Atyha v1] in Godot 4, in pure GDScript: join a
host by a short room code (`HK4M-7TRW`) over WebRTC, signalled through public Nostr relays, with an optional
password (CPace). No native code of its own, so nothing to compile and every export platform works, the web
included. The peer connections are Godot's `WebRTCPeerConnection`: the
#link("https://github.com/godotengine/webrtc-native")[webrtc-native] plugin on desktop and mobile, the browser's on
the web. MIT. Source: #repo("godot/")[`godot/`] in this repository, the addon
itself in #repo("godot/addons/atyha/").

= Install <godot:install>

+ Copy `addons/atyha/` from the repository's `godot/` folder into the game (or the zip that
  `godot/tools/package.sh` makes).
+ Desktop and mobile: install the *WebRTC plugin* (`webrtc-native`) from the Asset Library or its releases page. Web
  exports need nothing.
+ Reopen the project. Godot 4.3 or later.

The scripts have no `class_name`; load them with `preload`.

#table(
  columns: (auto, 1fr),
  table.header([script], [what]),
  [`atyha_multiplayer.gd`], [Godot's high-level multiplayer (`@rpc`, `MultiplayerSpawner`, `MultiplayerSynchronizer`) behind a room code],
  [`atyha_peers.gd`], [open `reliable` / `unreliable` channels, interoperable with every Atyha client (browser, Unity, C, Go)],
  [`host.gd`, `joiner.gd`], [the two sides of the exchange (section 7), signalling only],
  [`lister.gd`, `directory.gd`, `dir_book.gd`], [the directory of open rooms (section 11)],
  [`protocol.gd`, `nostr.gd`, `jobs.gd`, `crypto/`], [codes, CPace, messages; the relays; the worker queue; SHA-512, ChaCha20-Poly1305, ristretto255, secp256k1 and BIP-340],
)

= Godot's multiplayer API by room code <godot:multiplayer>

```gdscript
const AtyhaMultiplayer := preload("res://addons/atyha/atyha_multiplayer.gd")
const APP_ID := "my-game-3f9a6c1e7b2d4a80"   # generate your own once: 16+ random characters

var net := AtyhaMultiplayer.new()

func _ready() -> void:
    add_child(net)
    net.room_opened.connect(func(code): $Code.text = code)          # host: show it
    net.joined.connect(func(): $Status.text = "connected")          # joiner
    net.join_failed.connect(func(error, reason): $Status.text = error + ": " + reason)

func host() -> void:
    net.host_game(APP_ID, {"max_players": 4, "protocol": "1"})     # sets multiplayer.multiplayer_peer

func join(code: String) -> void:
    net.join_game(APP_ID, code, {"protocol": "1"})
```

The game then uses `@rpc`, `MultiplayerSpawner`, `MultiplayerSynchronizer` and `multiplayer.peer_connected` as with
ENet. The host is peer 1; Godot relays between joiners. Options of `host_game`: `password`, `meta`, `max_players`
(the host included), `protocol` (joiners with another one are refused with "different game version"), `ice`
(STUN/TURN, sent to joiners), `code`, `listed` (`{name, max}`: list the room; the player count follows the peers).
`join_failed` gives the error names below, plus `webrtc` and `timeout` when the direct connection does not open (a
strict network may need TURN). These connections use the channels `WebRTCMultiplayerPeer` makes, so they talk to
Godot games only; `atyha_peers.gd` is the interoperable one.

= Raw channels <godot:peers>

```gdscript
const AtyhaPeers := preload("res://addons/atyha/atyha_peers.gd")
var peers := AtyhaPeers.new()
add_child(peers)                                   # it polls in _process
peers.opened.connect(func(code): show(code))       # host: "HK4M-7TRW"
peers.peer_connected.connect(func(p): ...)         # p.reliable, p.unreliable, p.meta, p.pc
peers.failed.connect(func(error, reason): ...)     # joiner
peers.host(APP_ID, "", "secret", {"name": "srv"})  # or:
peers.join(APP_ID, "HK4M-7TRW", "secret", {"player": "p1"})
AtyhaPeers.Peer.send_text(p.reliable, "hello")
AtyhaPeers.Peer.send_bytes(p.unreliable, bytes)
```

Godot's `WebRTCPeerConnection` is trickle-style (the description arrives before gathering, then one candidate at a
time) while Atyha carries one complete offer and one complete answer, so the script keeps the description, collects
the candidates, waits for gathering to complete (at most 5 s) and writes them into the SDP (`with_candidates`).

= Signalling API <godot:signalling>

```gdscript
var host := preload("res://addons/atyha/host.gd").new()
host.opened.connect(func(): print(host.get_display_code()))
host.offer_received.connect(func(attempt, sdp, meta): host.answer(attempt, make_answer(sdp)))  # or reject(attempt, reason)
host.open(APP_ID, "", password, ice_servers, {"name": "my room"})   # -> Error
# every frame: host.poll();  host.close() ends the room

var j := preload("res://addons/atyha/joiner.gd").new()
j.need_offer.connect(func(ice, host_meta): j.set_offer(make_offer(ice)))
j.answered.connect(func(sdp): pc.set_remote_description("answer", sdp))
j.failed.connect(func(error_name, reason): pass)
j.join(APP_ID, "hk4m 7trw", password, {"player": "p1"})
# every frame: j.poll()
```

Error names: `bad_code`, `no_relay`, `no_room`, `wrong_password`, `rejected` (reason: the host's text), `no_answer`,
`cancelled`.

= Directory <godot:directory>

```gdscript
host.set_listing("Ana's room", 1, 4, false)   # name, players, max, password, pow = 18 -> Error (after opened)
host.unlist()                                 # off the directory; the room stays open, joining by code still works
host.list()                                   # -> Error; listed again, with the last values
var lister := preload("res://addons/atyha/lister.gd").new()
lister.changed.connect(func(): print(lister.rooms()))   # [{code, name, players, max, password, pow, seen_ms}]
lister.open(APP_ID)                           # min_pow = 16
# every frame: lister.poll()
```

The host announces every 30 s, answers `ls`, and sends `gone` after `close()` or `unlist()`, mined and sent in the
background. `list({"name": "Ana's room", "max": 4})` lists a room with new values (also `players`, `password`, `pow`),
whether it was listed before or never. It returns `ERR_INVALID_PARAMETER` for a value out of range,
`ERR_ALREADY_EXISTS` when the room is listed already (use `set_listing`, or `unlist` first), `ERR_DOES_NOT_EXIST` for
`list()` on a room that never had a listing, and `ERR_UNCONFIGURED` when the host is not open or is closed. While the
room is not listed, `set_listing` publishes nothing: the change is kept for the next `list()`. `is_listed()` tells
whether the room is listed, or will be once it opens. The multiplayer node has the same `list`, `unlist` and
`is_listed` for the room of `host_game` (its `list` takes `{name, max}`).
Every directory event received is checked: its id, its proof of work and its BIP-340 signature.

= Speed <godot:speed>

GDScript ints are 64-bit, so field elements are 16 limbs of 16 bits for both curves. On an M-series Mac: a CPace
side about 150 ms, a BIP-340 signature or verification about 100 ms, mining about 2 µs per hash (18 bits: about
0.5 s). It all runs on the `WorkerThreadPool`, mining in slices; a web export without threads runs the same jobs on
the main thread. A join takes 2 to 4 s.

= Tests <godot:tests>

`godot/tests/run.sh` checks every primitive and the protocol against `vectors/atyha-v1.json` (the exchange and the
directory), RFC 8439, RFC 9496 and the BIP-340 vectors. Checked on 2026-12-03 (macOS arm64, Godot 4.7.2, real
public relays):

#table(
  columns: (1fr, auto),
  table.header([test], [result]),
  [every vector of the exchange and of the directory (16 lister scenarios), BIP-340 signing and 19 verification vectors], [pass],
  [signalling with the TS reference both ways: no password, non-ASCII and numeric passwords, a wrong password], [pass],
  [WebRTC echo contract with `ts/tools/peer.ts` both ways, and Godot with Godot], [pass],
  [RPCs: two joiners, joiner to joiner, room full, other protocol, leaving, the host closing], [pass],
  [directory: a Godot host seen by a TS lister and the reverse (listed, updated, gone)], [pass],
  [a web export joining a TS host], [pass],
)
