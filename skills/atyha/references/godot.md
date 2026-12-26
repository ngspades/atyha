# Atyha in Godot 4

Use the **pure GDScript addon** in `godot/addons/atyha/` of the repository (read `godot/README.md` and
`godot/addons/atyha/README.md` there). No native code of its own: it runs on every platform Godot exports to,
**web exports included**, with nothing to compile.

- `atyha_multiplayer.gd`: Godot's high-level multiplayer (`@rpc`, `MultiplayerSpawner`,
  `MultiplayerSynchronizer`) behind a room code. Use it for Godot-only games.
- `atyha_peers.gd`: open `reliable`/`unreliable` WebRTCDataChannels that interoperate with every Atyha client
  (browser, Unity, C, Go).
- `host.gd` / `joiner.gd`: the signalling alone (below); `lister.gd`: the public directory of open rooms.

Tested on macOS arm64 with Godot 4.7.2 (vectors, interop with the TS reference over the real relays, real WebRTC
echo both ways, RPCs, the directory both ways, and a web export joining a TS host).

## Install

1. Copy `godot/addons/atyha/` from the repository into the game's `addons/` (or the zip that
   `godot/tools/package.sh` makes, or the Asset Library entry when it exists).
2. Desktop and mobile need WebRTC: install the **WebRTC plugin** (`webrtc-native`) from the Asset Library or
   https://github.com/godotengine/webrtc-native/releases (it unpacks to `addons/webrtc_native/`). Web exports use
   the browser's WebRTC and need nothing.
3. Reopen the project (or `godot --headless --path <project> --import`).

The scripts have no `class_name`: use `preload("res://addons/atyha/atyha_multiplayer.gd")` and friends.

The cryptography of the handshake runs on the `WorkerThreadPool` (0.1 to 0.3 s per step), so frames do not
stall; a web export without threads runs it on the main thread (a short hitch while joining).

## Using atyha_peers.gd

```gdscript
const AtyhaPeers := preload("res://addons/atyha/atyha_peers.gd")
const APP_ID := "my-game-3f9a6c1e7b2d4a80"  # generate your own once

var peers := AtyhaPeers.new()

func _ready() -> void:
    add_child(peers)                                # it polls itself in _process
    peers.opened.connect(func(code): $Code.text = code)          # host: "HK4M-7TRW"
    peers.peer_connected.connect(_on_peer)                       # p.reliable, p.unreliable, p.meta, p.pc
    peers.failed.connect(func(error, reason): $Status.text = error + " " + reason)  # joiner

func host_game() -> void:
    peers.host(APP_ID, "", $Password.text, {"name": "Ana's room"})

func join_game() -> void:
    peers.join(APP_ID, $CodeField.text, $Password.text, {"player": "Bia", "version": 1})

func _on_peer(p) -> void:
    AtyhaPeers.Peer.send_text(p.reliable, "hello")
    AtyhaPeers.Peer.send_bytes(p.unreliable, PackedByteArray([1, 2, 3]))
```

- Read incoming packets from `p.reliable` and `p.unreliable` (`WebRTCDataChannel`: `get_available_packet_count()`,
  `get_packet()`, `was_string_packet()`) every frame. Connected peers stay in `peers.peers` and keep being polled.
- `failed` error names: `bad_code`, `no_relay`, `no_room`, `wrong_password`, `rejected` (reason = the host's
  text), `no_answer`, `cancelled`.
- Pitfall: lambdas connected to a `WebRTCPeerConnection`'s signals that capture the connection make a reference
  cycle and Godot hangs on exit. `Peer.unhook()` disconnects the script's own; do the same for yours.

## Godot's high-level multiplayer (recommended for Godot-only games)

`addons/atyha/atyha_multiplayer.gd` puts a `WebRTCMultiplayerPeer` behind a room code, so the game uses
Godot's own API: `@rpc`, `MultiplayerSpawner`, `MultiplayerSynchronizer`, `multiplayer.peer_connected`,
`server_disconnected`. Port an ENet game by replacing `create_server(port)` / `create_client(ip, port)`
with these calls; nothing else changes.

```gdscript
const AtyhaMultiplayer := preload("res://addons/atyha/atyha_multiplayer.gd")
var net := AtyhaMultiplayer.new()

func _ready() -> void:
    add_child(net)
    net.room_opened.connect(func(code): $Code.text = code)               # host
    net.joined.connect(func(): $Status.text = "connected")               # joiner
    net.join_failed.connect(func(error, reason): $Status.text = error + ": " + reason)

func host() -> void:
    net.host_game(APP_ID, {"max_players": 4, "protocol": "1", "password": ""})

func join(code: String) -> void:
    net.join_game(APP_ID, code, {"protocol": "1", "password": ""})
```

- The host is peer 1; Godot relays between joiners (`server_relay`). `max_players` counts the host.
- `protocol` is the game's network version: mismatches are refused with "different game version".
- `listed: {"name": "Ana's room", "max": 4}` lists the room in the public directory; the player count follows
  the connected peers. `net.unlist()` takes it off (the room stays open), `net.list()` puts it back.
- `join_failed` errors: the atyha names, plus `webrtc` and `timeout` (direct connection failed: TURN needed).
- `net.close()` leaves; joiners of a closed room get `multiplayer.server_disconnected`.
- These connections talk to Godot games only. To exchange raw messages with browser, Unity, C or Go atyha
  clients, use `atyha_peers.gd` (above) instead.

## Signalling classes directly

`host.gd` and `joiner.gd`:

```gdscript
var host := preload("res://addons/atyha/host.gd").new()
host.opened.connect(func(): print(host.get_display_code()))
host.offer_received.connect(func(attempt: String, sdp: String, meta: Dictionary):
    host.answer(attempt, make_answer(sdp)))         # or host.reject(attempt, "room full")
host.open(APP_ID, "", password, ice_servers, {"name": "srv"})
# every frame: host.poll(); host.close() closes the room

var j := preload("res://addons/atyha/joiner.gd").new()
j.need_offer.connect(func(ice_servers: Array, host_meta: Dictionary): j.set_offer(make_offer(ice_servers)))
j.answered.connect(func(sdp: String): pc.set_remote_description("answer", sdp))
j.failed.connect(func(error_name: String, reason: String): pass)
j.join(APP_ID, code, password, {"player": "p1"})
# every frame: j.poll()
```

Offers and answers must be complete (no trickle): `atyha_peers.gd` shows how to collect candidates from Godot's
trickle-style API and write them into the SDP.

## Directory

```gdscript
host.list({"name": "Ana's room", "max": 4})               # any time after open(); also players, password, pow -> Error
host.set_listing("Ana's room", 2, 4, false)               # players changed: name, players, max, password -> Error
host.unlist()                                             # off the list; the room stays open, joinable by code
host.list()                                               # listed again with the last values; host.is_listed()
var lister := preload("res://addons/atyha/lister.gd").new()
lister.changed.connect(func(): render(lister.rooms()))   # [{code, name, players, max, password, pow, seen_ms}]
lister.open(APP_ID)                                       # min_pow: 16 bits by default
# every frame: lister.poll() (and host.poll()); join a room with its code as usual
```

Listing makes the code public (a password room still needs the password). The host re-announces every 30 s and
sends `gone` after `unlist()` or `close()`. An entry expires 75 s after its last announcement; a listing is a hint, so the
join may still fail with `no_room` or `rejected`.

- `list` errors: `ERR_INVALID_PARAMETER` (out of range), `ERR_ALREADY_EXISTS` (new values while listed: use
  `set_listing`, or `unlist` first), `ERR_DOES_NOT_EXIST` (no values and never listed), `ERR_UNCONFIGURED` (before
  `open()` or after `close()`).
- While unlisted, `set_listing` keeps the change for the next `list()` and sends nothing. On a room that never had a
  listing it makes the first one (after `opened`).
- `atyha_multiplayer.gd` has `net.list({name, max})`, `net.unlist()`, `net.is_listed()` and counts the players itself:
  use these there, not `net.room`'s.
