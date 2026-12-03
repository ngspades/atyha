# Atyha in Godot 4

Two layers, both in `godot/` in the repository (read `godot/README.md` there for everything):

- a **GDExtension** wrapping the C library: the classes `Atyha`, `AtyhaHost`, `AtyhaJoiner`, `AtyhaLister`;
- **`addons/atyha/atyha_peers.gd`**: a Node that runs the signalling and Godot's `WebRTCPeerConnection` and
  hands over open channels.
- **`addons/atyha/atyha_multiplayer.gd`**: the same behind Godot's high-level multiplayer (`@rpc`,
  `MultiplayerSpawner`, `MultiplayerSynchronizer`). Use it for Godot-only games.

WebRTC comes from `godotengine/webrtc-native` 1.2.2-stable. Tested on macOS arm64 with Godot 4.7.2 (built against
the 4.3 API, so 4.3+ loads it), with interop against the TS, C, Go and C# builds over the real relays.

## Install (built from source for now)

There is no prebuilt release of the extension yet. On macOS:

```bash
git clone https://github.com/ngspades/atyha && cd atyha/godot
brew install cmake libsodium curl            # libcurl 8.11+ with WebSockets (macOS's own has none)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$(brew --prefix curl);$(brew --prefix)"
cmake --build build
tools/fetch_webrtc.sh
```

Then copy `example/addons/atyha/` and `example/addons/webrtc_native/` into the game's `addons/` and reopen the
project (or run `godot --headless --path <project> --import`). Linux and Windows build the same way with their
own libcurl and libsodium (see `godot/README.md`); Android and iOS need cross-compiled libcurl and libsodium.
**Web exports are not supported** by the extension; for a web build, use the JS package in the page instead.
Shipping on macOS: bundle Homebrew's `libcurl.4.dylib` (and its dependencies) next to the extension or link a
static libcurl, then sign.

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

```gdscript
var host := AtyhaHost.new()
host.opened.connect(func(): print(host.get_display_code()))
host.offer_received.connect(func(attempt: String, sdp: String, meta: Dictionary):
    host.answer(attempt, make_answer(sdp)))         # or host.reject(attempt, "room full")
host.open(APP_ID, "", password, ice_servers, {"name": "srv"})
# every frame: host.poll(); host.close() closes the room

var j := AtyhaJoiner.new()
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
host.opened.connect(func(): host.set_listing("Ana's room", 1, 4, false))  # name, players, max, password
var lister := AtyhaLister.new()
lister.open(APP_ID)
# every frame: lister.poll()
for r in lister.rooms():   # {code, name, players, max, password, pow, seen_ms}
    print(Atyha.display_code(r.code), " ", r.name, " ", r.players, "/", r.max)
```
