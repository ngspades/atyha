# Atyha in Godot 4

Use the **pure GDScript addon** in `gdscript/addons/atyha/` of the repository (read `gdscript/README.md` and
`gdscript/addons/atyha/README.md` there). No native code of its own: it runs on every platform Godot exports to,
**web exports included**, with nothing to compile.

- `atyha_multiplayer.gd`: Godot's high-level multiplayer (`@rpc`, `MultiplayerSpawner`,
  `MultiplayerSynchronizer`) behind a room code. Use it for Godot-only games.
- `atyha_peers.gd`: open `reliable`/`unreliable` WebRTCDataChannels that interoperate with every Atyha client
  (browser, Unity, C, Go).
- `host.gd` / `joiner.gd`: the signalling alone, with the same signals and methods as the GDExtension's
  `AtyhaHost` / `AtyhaJoiner` (below).

Tested on macOS arm64 with Godot 4.7.2 (vectors, interop with the TS reference over the real relays, real WebRTC
echo both ways, RPCs, and a web export joining a TS host). The public room directory (listing open rooms) is not
in the GDScript addon yet; the GDExtension in `godot/` has it but must be compiled per platform.

## Install

1. Copy `gdscript/addons/atyha/` from the repository into the game's `addons/` (or the zip that
   `gdscript/tools/package.sh` makes, or the Asset Library entry when it exists).
2. Desktop and mobile need WebRTC: install the **WebRTC plugin** (`webrtc-native`) from the Asset Library or
   https://github.com/godotengine/webrtc-native/releases (it unpacks to `addons/webrtc_native/`). Web exports use
   the browser's WebRTC and need nothing.
3. Reopen the project (or `godot --headless --path <project> --import`).

The scripts have no `class_name`: `preload("res://addons/atyha/atyha_multiplayer.gd")` and friends, so they
never clash with the GDExtension's classes.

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
- `join_failed` errors: the atyha names, plus `webrtc` and `timeout` (direct connection failed: TURN needed).
- `net.close()` leaves; joiners of a closed room get `multiplayer.server_disconnected`.
- These connections talk to Godot games only. To exchange raw messages with browser, Unity, C or Go atyha
  clients, use `atyha_peers.gd` (above) instead.

## Signalling classes directly

`host.gd` and `joiner.gd` (pure GDScript) and the GDExtension's `AtyhaHost` / `AtyhaJoiner` share this API:

```gdscript
var host := preload("res://addons/atyha/host.gd").new()   # or AtyhaHost.new() with the GDExtension
host.opened.connect(func(): print(host.get_display_code()))
host.offer_received.connect(func(attempt: String, sdp: String, meta: Dictionary):
    host.answer(attempt, make_answer(sdp)))         # or host.reject(attempt, "room full")
host.open(APP_ID, "", password, ice_servers, {"name": "srv"})
# every frame: host.poll(); host.close() closes the room

var j := preload("res://addons/atyha/joiner.gd").new()   # or AtyhaJoiner.new()
j.need_offer.connect(func(ice_servers: Array, host_meta: Dictionary): j.set_offer(make_offer(ice_servers)))
j.answered.connect(func(sdp: String): pc.set_remote_description("answer", sdp))
j.failed.connect(func(error_name: String, reason: String): pass)
j.join(APP_ID, code, password, {"player": "p1"})
# every frame: j.poll()
```

Offers and answers must be complete (no trickle): `atyha_peers.gd` shows how to collect candidates from Godot's
trickle-style API and write them into the SDP.

## Directory (GDExtension only for now)

The GDScript addon does not list rooms yet. With the GDExtension in `godot/`:

```gdscript
host.opened.connect(func(): host.set_listing("Ana's room", 1, 4, false))  # name, players, max, password
var lister := AtyhaLister.new()
lister.open(APP_ID)
# every frame: lister.poll()
for r in lister.rooms():   # {code, name, players, max, password, pow, seen_ms}
    print(Atyha.display_code(r.code), " ", r.name, " ", r.players, "/", r.max)
```
