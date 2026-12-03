# Atyha in pure GDScript

The Godot 4 implementation of [Atyha v1](../spec/atyha-v1.md) with no native code: the signalling (codes, CPace,
sealing, the Nostr relays) is GDScript, and the peer connections are Godot's `WebRTCPeerConnection` (the
webrtc-native plugin on desktop and mobile, the browser's on the web). It replaces the GDExtension in
[`../godot`](../godot) for games: nothing to compile, every export platform, the web included.

| path | what |
| --- | --- |
| `addons/atyha/` | the addon a game copies (or installs from the Asset Library); usage in its [README](addons/atyha/README.md) |
| `addons/atyha/crypto/` | SHA-512, ChaCha20-Poly1305, HKDF, ristretto255 (RFC 9496), secp256k1 and BIP-340 |
| `addons/atyha/protocol.gd`, `nostr.gd`, `host.gd`, `joiner.gd` | codes, CPace, messages; the relay transport; the two sides of the exchange (the GDExtension's `AtyhaHost`/`AtyhaJoiner` API) |
| `addons/atyha/atyha_peers.gd` | open `reliable`/`unreliable` channels, interoperable with every Atyha client |
| `addons/atyha/atyha_multiplayer.gd` | Godot's high-level multiplayer (RPCs) behind a room code |
| `tests/` | vectors, interop peers and the multiplayer check |
| `tools/` | `fetch_webrtc.sh` (webrtc-native for the tests), `package.sh` (the addon zip) |

## Tests

```sh
tests/run.sh          # offline: vectors/atyha-v1.json, RFC 8439, RFC 9496 A.1, BIP-340 signing vectors
tools/fetch_webrtc.sh # once, for the WebRTC tests below
```

Checked on 2026-12-03 (macOS arm64, Godot 4.7.2, real public relays):

| test | result |
| --- | --- |
| every case of `vectors/atyha-v1.json` (topic, PRS, CI, generator, Ya, Yb, K, ISK, keys, sealing), code parsing | pass |
| BIP-340 signing vectors (`tests/bip340.txt`, from the C# tests) | pass |
| signalling: TS host / GDScript joiner and back, no password, `senha ✓`, `123`, a wrong password both ways (`wrong_password`) | pass (`tests/peer.gd`, `ts/tools/sigpeer.ts`) |
| WebRTC echo contract: TS `peer.ts` host / GDScript joiner, GDScript host / TS joiner (password), GDScript / GDScript | pass (`tests/echo.tscn`) |
| RPCs over `atyha_multiplayer.gd`: host and two joiners, joiner to joiner, unreliable, room full, other protocol refused, host closing | pass (`tests/mp_test.tscn`) |
| a **web export** (no threads) joining a TS host, echo over the browser's WebRTC | pass |

Not done yet: the directory (spec section 11), other desktop/mobile platforms (the code is the same GDScript),
NAT across networks.

```sh
godot --headless --path . -s tests/peer.gd -- host|join <code> [--app A] [--password P]   # signalling only
godot --headless --audio-driver Dummy --path . res://tests/echo.tscn -- host|join <code>    # echo contract
godot --headless --audio-driver Dummy --path . res://tests/mp_test.tscn -- host|join <code> # RPCs
```

## Speed

GDScript ints are 64-bit, so field elements are 16 limbs of 16 bits (TweetNaCl's layout) for both curves. On an
M-series Mac: a ristretto255 scalar multiplication about 70 ms, a CPace side about 150 ms, a BIP-340 signature
about 100 ms (one per relay event). It all runs on the `WorkerThreadPool` (`jobs.gd`), one job at a time per
object; a join takes 2 to 4 s, mostly relay round trips and ICE gathering. Nothing here is constant time: keys
are drawn per room or attempt and thrown away, and the password is protected by CPace, not by timing.

## Packaging

```sh
tools/package.sh 0.1.0   # dist/atyha-godot-0.1.0.zip with addons/atyha/
```
