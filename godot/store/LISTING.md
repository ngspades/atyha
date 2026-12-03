# Asset Store / Asset Library listing

What to paste into the Godot Asset Store (store.godotengine.org) and the Asset Library (godotengine.org/asset-library).
The images are in this folder; `thumbnail.html` and `icon.html` are their sources (render at 1280x720 and 512x512).

## Fields

| field | value |
| --- | --- |
| Title | Atyha: online multiplayer by room code |
| Category | Scripts (Asset Library) / Networking or Scripts (Asset Store, whichever it offers) |
| Godot version | 4.3 (works on 4.3 and later; tested on 4.7.2) |
| Version | 0.1.0 |
| License | MIT |
| Repository | https://github.com/ngspades/atyha |
| Download | branch `godot-asset`, tag `godot-v0.1.0` (the addon at `addons/atyha/` from the root) |
| Issues | https://github.com/ngspades/atyha/issues |
| Icon (Asset Library, square) | `icon.png` (raw URL: https://raw.githubusercontent.com/ngspades/atyha/main/godot/store/icon.png) |
| Thumbnail (Asset Store, 16:9) | `thumbnail.png` |
| Screenshots | `screenshot-two-players.png`, `thumbnail.png` |
| Tags | multiplayer, networking, webrtc, p2p, online, lobby, rpc |

## Short description

Online multiplayer by room code for Godot 4: one player hosts and gets a code, friends type it and join. No server of
your own. Pure GDScript, works with @rpc and MultiplayerSynchronizer, on desktop, mobile and the web.

## Description

Atyha lets your players meet by a short room code like `HK4M-7TRW`. One player hosts, sends the code to a friend,
and the friend joins: no dedicated server, no signalling server, no accounts, nothing to deploy. The two games find
each other through public Nostr relays (the connection details travel encrypted), then talk directly over WebRTC.

**Use Godot's own multiplayer API.** `atyha_multiplayer.gd` puts a `WebRTCMultiplayerPeer` behind a room code, so
`@rpc`, `MultiplayerSpawner`, `MultiplayerSynchronizer` and `multiplayer.peer_connected` work as they do with ENet.
Porting an ENet game means replacing `create_server(port)` and `create_client(ip, port)` with two calls:

```gdscript
const AtyhaMultiplayer := preload("res://addons/atyha/atyha_multiplayer.gd")
var net := AtyhaMultiplayer.new()
add_child(net)
net.room_opened.connect(func(code): $Code.text = code)
net.host_game("my-game-<random id>", {"max_players": 4})   # or net.join_game("my-game-<random id>", code)
```

Features:

- Room codes of 8 characters, without look-alike letters; typing is forgiving (case, spaces, dash).
- Optional password, checked with a PAKE (CPace): it never travels, and nobody watching the relays can guess it
  offline.
- A public lobby, if you want one: list your room and browse the open rooms of your game.
- Room size limit, version check (players with another build are refused with a clear message), host leaving and
  players leaving reported through the usual signals.
- Raw `reliable` and `unreliable` channels (`atyha_peers.gd`) that interoperate with the other Atyha libraries
  (browser JavaScript, Unity/C#, C, Go), so a Godot game can talk to clients written in those.
- Pure GDScript: nothing to compile, every export platform, the web included.

**Requirements:** Godot 4.3 or later. On desktop and mobile, also install the **WebRTC plugin** (webrtc-native) from
the Asset Library; web exports use the browser's WebRTC and need nothing else.

**Good to know:** the host's game is the server, so the room ends when the host leaves. Some strict networks
(corporate, some mobile carriers) block direct connections and need a TURN server, which you can pass as `ice`.
Joining takes 2 to 4 seconds. Documentation: https://ngspades.github.io/atyha/ and `README.md` in the addon.

## AI usage disclosure

The GDScript implementation in this addon (its cryptography, the protocol, the relay transport and the multiplayer
helpers) was written with an AI coding assistant (Claude, by Anthropic), working from the project's protocol
specification and its existing TypeScript, C, Go and C# implementations, under the maintainer's direction and
review. It is checked by the project's test vectors (every case of `vectors/atyha-v1.json`, RFC 8439, RFC 9496 and
the BIP-340 vectors) and by interoperability tests with the reference implementation over the public relays. No
AI-generated images, audio or other media are included; the icon and thumbnail use the project's own artwork.
