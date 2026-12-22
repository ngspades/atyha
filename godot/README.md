# Atyha for Godot 4 (pure GDScript)

**Multiplayer for Godot with no server to host, run or pay for:** players join by room code and connect directly.
This is the Godot 4 implementation of [Atyha v1](../spec/atyha-v1.md), with no native code: the signalling (codes, CPace,
sealing, the Nostr relays, the directory) is GDScript, and the peer connections are Godot's `WebRTCPeerConnection`
(the webrtc-native plugin on desktop and mobile, the browser's on the web). Nothing to compile, every export
platform, the web included. It replaced a GDExtension over the C library (in the git history); the C library itself
stays in [`../c`](../c).

| path | what |
| --- | --- |
| `addons/atyha/` | the addon a game copies (or installs from the Asset Library); usage in its [README](addons/atyha/README.md) |
| `addons/atyha/atyha_multiplayer.gd` | Godot's high-level multiplayer (`@rpc`, `MultiplayerSpawner`, `MultiplayerSynchronizer`) behind a room code |
| `addons/atyha/atyha_peers.gd` | open `reliable`/`unreliable` channels, interoperable with every Atyha client |
| `addons/atyha/host.gd`, `joiner.gd` | the two sides of the exchange (spec 7), signalling only |
| `addons/atyha/lister.gd`, `directory.gd`, `dir_book.gd` | the directory of open rooms (spec 11): listing, messages, the lister's rules |
| `addons/atyha/protocol.gd`, `nostr.gd`, `jobs.gd` | codes, CPace, messages; the relay transport; the worker queue |
| `addons/atyha/crypto/` | SHA-512, ChaCha20-Poly1305, HKDF, ristretto255 (RFC 9496), secp256k1 and BIP-340 |
| `demo/` | a small demo: host, join by code, players as circles moving over `@rpc` (desktop and web) |
| `store/` | the Asset Store / Asset Library listing: text, AI disclosure, icon, thumbnail, screenshot |
| `tests/` | vectors, interop peers, the WebRTC echo and the multiplayer check |
| `tools/` | `fetch_webrtc.sh` (webrtc-native for the tests), `package.sh` (the addon zip), `asset_branch.sh` (the `godot-asset` branch) |

## Signalling API

```gdscript
const Host := preload("res://addons/atyha/host.gd")
const Joiner := preload("res://addons/atyha/joiner.gd")
const Lister := preload("res://addons/atyha/lister.gd")

var host := Host.new()
host.opened.connect(func(): print(host.get_display_code()))          # "HK4M-7TRW"
host.offer_received.connect(func(attempt: String, sdp: String, meta: Dictionary):
    host.answer(attempt, make_answer(sdp)))                          # or host.reject(attempt, "room full")
host.open(APP_ID, "", password, ice_servers, {"name": "my room"})   # -> Error; code "" draws one
# every frame: host.poll();  host.close() ends the room

var j := Joiner.new()
j.need_offer.connect(func(ice: Array, host_meta: Dictionary): j.set_offer(make_offer(ice)))
j.answered.connect(func(sdp: String): pc.set_remote_description("answer", sdp))
j.failed.connect(func(error_name: String, reason: String): pass)
j.join(APP_ID, "hk4m 7trw", password, {"player": "p1"})            # timeout_ms: optional 5th
# every frame: j.poll();  j.cancel() -> failed("cancelled", ...)
```

- Error names: `bad_code`, `no_relay`, `no_room`, `wrong_password`, `rejected` (reason = the host's text),
  `no_answer`, `cancelled`. Both classes emit `log_line(text)` and take `relays` (a PackedStringArray) before
  `open` / `join`.
- Offers and answers are complete SDPs (no trickle ICE); `atyha_peers.gd` shows how to get one from Godot's
  trickle-style `WebRTCPeerConnection` (`with_candidates`).

## Directory

```gdscript
# host: any time after open(); max is required, the rest has defaults ("", 1, whether the room has a password, 18)
host.list({"name": "Ana's room", "max": 4})    # also: players, password, pow -> Error
host.set_listing("Ana's room", 2, 4, false)    # when the players change: name, players, max, password -> Error
host.unlist()                                  # off the list, the room stays open: joining by code still works
host.list()                                    # listed again, with the last values; host.is_listed()
# lister
var lister := Lister.new()
lister.changed.connect(func(): print(lister.rooms()))   # [{code, name, players, max, password, pow, seen_ms}]
lister.open(APP_ID)                            # min_pow = 16
# every frame: lister.poll();  lister.close()
```

`list` returns `ERR_INVALID_PARAMETER` out of range (nothing changes), `ERR_ALREADY_EXISTS` for new values while
listed (use `set_listing`, or `unlist` first), `ERR_DOES_NOT_EXIST` for no values and no earlier listing, and
`ERR_UNCONFIGURED` before `open()` or after `close()`. Each listing is a new directory subscription with a new key and
may set `password` and `pow` again; its first announcement waits for the `gone` of the one before. `set_listing`
changes name, players and max; while the room is unlisted the change is kept for the next `list()` and nothing is
sent. On a room that never had a listing it makes the first one, and returns `ERR_UNCONFIGURED` before `opened`.
The host announces every 30 s, answers `ls`, and sends `gone` after `unlist()` or `close()` (mined and sent in the
background). Listings are
mined (18 bits, about 0.5 s on a worker) and every directory event received is checked: its id, its proof of work
and its BIP-340 signature. `atyha_multiplayer.gd` takes `listed: {name, max}`,
has the same `list({name, max})`, `unlist()` and `is_listed()`, and keeps the player count right.

## Tests

```sh
tests/run.sh          # offline: vectors/atyha-v1.json (exchange and directory), RFC 8439, RFC 9496 A.1, BIP-340,
                      # listing and unlisting a room (over a relay on 127.0.0.1)
tools/fetch_webrtc.sh # once, for the WebRTC tests below
```

Checked on 2026-12-03 (macOS arm64, Godot 4.7.2, real public relays):

| test | result |
| --- | --- |
| every case of `vectors/atyha-v1.json`: topic, PRS, CI, generator, Ya, Yb, K, ISK, keys, sealing, code parsing | pass |
| the directory vectors: topic, messages, every parse case, listing ranges, event id, mining (nonce 16868), the 16 lister scenarios | pass |
| BIP-340: the signing vectors and all 19 verification vectors (`tests/bip340.txt`) | pass |
| signalling with the TS reference both ways (`ts/tools/sigpeer.ts`): no password, `senha ✓`, `123`, a wrong password both ways | pass |
| WebRTC echo contract (`tests/echo.tscn` and `ts/tools/peer.ts`): TS host / Godot joiner, Godot host / TS joiner (password), Godot / Godot | pass |
| RPCs over `atyha_multiplayer.gd`: host and two joiners, joiner to joiner, unreliable RPCs, room full, other protocol, a joiner leaving, the host closing | pass |
| directory: a Godot host listed, seen by a TS lister (and the reverse): listed, players updated, `gone` removes it; a listed `atyha_multiplayer.gd` room counted 1, 2, 3, 2, gone | pass |
| a **web export** (no threads) joining a TS host, echo over the browser's WebRTC | pass |

Checked on 2026-12-22 (macOS arm64, Godot 4.8): the offline tests, `tests/test_listing.gd` (unlist and list) included.

Not tried: other desktop and mobile platforms (the same GDScript; webrtc-native has to load there) and NAT across
networks.

```sh
godot --headless --path . -s tests/peer.gd -- host|join <code>|list [--app A] [--password P] [--list NAME]   # signalling, directory
godot --headless --audio-driver Dummy --path . res://tests/echo.tscn -- host|join <code>                      # echo contract
godot --headless --audio-driver Dummy --path . res://tests/mp_test.tscn -- host|join <code>                   # RPCs
```

## Speed

GDScript ints are 64-bit, so field elements are 16 limbs of 16 bits (TweetNaCl's layout) for both curves. On an
M-series Mac: a ristretto255 scalar multiplication about 70 ms, a CPace side about 150 ms, a BIP-340 signature or
verification about 100 ms, SHA-256 mining about 2 µs per hash. All of it runs on the `WorkerThreadPool`
(`jobs.gd`), one job at a time per object, and mining in slices; a web export without threads runs the same jobs on
the main thread (short hitches while joining or listing). A join takes 2 to 4 s, mostly relay round trips and ICE
gathering. Nothing here is constant time: keys are drawn per room or attempt and thrown away, and the password is
protected by CPace, not by timing.

## Packaging and the Asset Store

The stores download a repository zip and install what is inside its top folder, so the addon has to sit at
`addons/atyha/` from the root. The `godot-asset` branch of this repository holds exactly that (`addons/atyha/`,
`LICENSE`, `README.md`) with a history of its own; point the Asset Store / Asset Library entry at it.

```sh
tools/asset_branch.sh --version 0.1.0 --push   # rebuild godot-asset from HEAD's godot/addons/atyha, tag godot-v0.1.0
tools/package.sh 0.1.0                         # or a plain zip: dist/atyha-godot-0.1.0.zip
```

`asset_branch.sh` takes committed content (`--from <commit>`, default `HEAD`) and leaves the working tree alone.
