# Atyha for Godot 4 (pure GDScript)

Online multiplayer by room code: one player hosts and gets a code like `HK4M-7TRW`, friends type it and join.
No server of your own: the WebRTC offer and answer travel through public Nostr relays, then the players talk
directly. An optional password protects the room (CPace). MIT. https://github.com/ngspades/atyha

## Install

1. Copy `addons/atyha/` into your project.
2. Desktop and mobile: install the **WebRTC plugin** (`webrtc-native`) from the Asset Library, or from
   https://github.com/godotengine/webrtc-native/releases. Web exports use the browser's WebRTC: nothing to add.

Godot 4.3 or later. No native code, so it runs wherever Godot exports, the web included.

## Godot's multiplayer API by room code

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

Then use `@rpc`, `MultiplayerSpawner`, `MultiplayerSynchronizer` and `multiplayer.peer_connected` as with ENet.
The host is peer 1. Options: `password`, `meta`, `max_players`, `protocol` (other versions are refused), `ice`
(STUN/TURN). `join_failed` errors: `bad_code`, `no_relay`, `no_room`, `wrong_password`, `rejected`,
`no_answer`, `cancelled`, plus `webrtc` and `timeout` when the direct connection does not open.

## Raw channels (talk to any Atyha client: browser, Unity, C, Go)

`atyha_peers.gd` hands over each connection's `reliable` and `unreliable` WebRTCDataChannels:

```gdscript
const AtyhaPeers := preload("res://addons/atyha/atyha_peers.gd")
var peers := AtyhaPeers.new()
add_child(peers)
peers.opened.connect(func(code): print(code))
peers.peer_connected.connect(func(p): AtyhaPeers.Peer.send_text(p.reliable, "hello"))
peers.host(APP_ID)        # or peers.join(APP_ID, "HK4M-7TRW")
```

## Notes

- The handshake's cryptography (CPace on ristretto255, BIP-340 signatures for the relays) runs on the
  WorkerThreadPool, about 0.1 to 0.3 s per step on a desktop, so frames are not blocked. Web exports built
  without threads run it on the main thread: a short hitch while joining.
- Joining takes 2 to 4 s (relays, then ICE gathering).
- Not in this addon yet: the public room directory (listing open rooms).
