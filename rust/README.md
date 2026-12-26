# Atyha for Rust

Native Tokio implementation of [Atyha v1](../spec/atyha-v1.md).
Signal a complete WebRTC offer and answer by room code, or enable `rtc` for two
DataChannels. No signalling backend to run. Public Nostr relays carry the
encrypted exchange, not game traffic. MIT.

## Install

Use stable Rust (edition 2024), a native C build toolchain and CMake.
The crate is in this repository, not on crates.io.

```toml
[dependencies.atyha]
git = "https://github.com/ngspades/atyha"
features = ["rtc"]

[dependencies.tokio]
version = "1"
features = ["rt", "macros", "time"]
```

During local development replace `git = ...` with `path = "../atyha/rust"`
(relative to your manifest). Remove `features = ["rtc"]` when bringing your own
WebRTC implementation.

## First connection

Copy [examples/room.rs](examples/room.rs) to `src/main.rs`, or use two
terminals in this directory:

```sh
cargo run --features rtc --example room
cargo run --features rtc --example room -- HK4M-7TRW
```

Use the code printed by the first terminal. The joiner sends `ready`, prints
`welcome` and closes. Set `ROOM_PASSWORD` on both sides to try a password.
The example ID is shared; for your own game generate a long random application
ID **once** and use it on every platform. `LOCAL_RELAY=ws://127.0.0.1:7777` on
both terminals selects your own local relay and loopback-only ICE.

- `rtc::host(config, admit).await?` returns a `Server` after a relay confirms
  subscription. Display `server.room.code()`. The callback receives optional
  joiner metadata; return `Ok(())` to admit or `Err(reason)` to refuse.
  Handle each successful `server.accept().await` in its own task.
- `rtc::join(config, &code).await?` returns a connected `Peer`. Use
  `peer.send_text(Channel::Reliable, "ready").await?` or
  `peer.send(Channel::Unreliable, [1, 2, 3]).await?`. Read `peer.recv().await`
  until `None`; a packet has `channel`, `text` and `data`. The inbound queue is
  bounded. An open channel is not an application-level acknowledgement. Agree
  on a repeatable ready message before sending one-off commands.
- `peer.close().await?` closes the connection. `server.close().await?` stops
  new joins without cutting off peers already accepted. Clone `config.cancel`
  before joining to explicitly cancel the attempt. Clones of a configuration
  share their cancellation token.
- `Config::ice` holds STUN/TURN servers. A host's non-empty list takes
  precedence over a joiner's. The helper otherwise defaults to Google's STUN.
  Some networks need TURN. Issue short-lived credentials only: authenticated
  joiners receive them. `Config::relays` defaults to the seven v1 relays.
- Set `config.meta` to an optional JSON object (2048 bytes maximum) for a
  player name, game version or room details. Check all application data.
  `Error::code()` exposes `bad_code`, `no_relay`, `no_room`, `wrong_password`,
  `rejected`, `no_answer` and `cancelled`. Local failures use `invalid_config`,
  `random` or `rtc`. A refusal's `Error::Rejected(reason)` is untrusted text.

## Signalling only

Pass your WebRTC code to `atyha::host` and `atyha::join`. The callbacks are
async and take complete SDP (no trickle). Gather ICE for at most five seconds.
The joiner receives the authenticated host's ICE list and metadata before
creating its offer. Retain the same connection to install the returned answer.
For a minimal callback example using synthetic SDP see [the session tests](tests/signalling.rs).

```rust
let room = atyha::host(config, |offer| async move {
    // Your stack sets offer.sdp and gathers an answer here.
    match answer_sdp(offer.sdp).await {
        Ok(sdp) => atyha::Reply::Answer(sdp),
        Err(_) => atyha::Reply::Reject("cannot accept".into()),
    }
}).await?;

let joined = atyha::join(client_config, &code, |challenge| async move {
    // Use challenge.ice if non-empty, otherwise your own ICE list.
    offer_sdp(challenge.ice).await
}).await?;
set_remote_answer(joined.sdp).await?;
```

`answer_sdp`, `offer_sdp` and `set_remote_answer` are your WebRTC adapter,
not crate functions. Public signalling uses CPace even without a password;
the password improves protection when someone learns a room code. Treat
a no-password room as open.

## Optional discovery

Listing a room **publishes its code**, even with a password. Use
`config.listed = Some(atyha::Listing::new(4))` before opening, or list the
open room later. Defaults: one player, password flag inferred from the room,
18 proof-of-work bits.

- `server.room.list(Some(listing))?` lists a room that is not listed.
- `server.room.set_listing(listing)?` updates `name`, `players` and `max`;
  the password flag and proof of work stay. On a room that never had a listing
  it starts one. After `unlist()`, the change is kept and not published.
- `server.room.unlist()` takes the room off the directory and keeps it open:
  joining by code still works. `server.room.list(None)?` lists it again with
  the last values, after the end of the earlier listing was sent;
  `list(Some(listing))` replaces them all. `list(None)` fails if the room never
  had a listing.
- `server.room.is_listed()` tells whether the room is listed. Listing a listed
  room fails with `Some` (use `set_listing`) and does nothing with `None`.

Values out of range are errors, and nothing changes. A listing also ends when
the room closes.

Keep a `Directory::open(&config, 16).await?` handle and read `rooms()` for
sorted snapshots. An entry expires after 75 seconds. A listing is a hint;
admission is decided by the normal authenticated exchange.

## Verification

```sh
cargo fmt --check
cargo clippy --locked --all-features --all-targets -- -D warnings
cargo test --locked
cargo test --locked --all-features
sh tests/interop.sh  # Go 1.25+, checks both directions with and without passwords
```

The tests reproduce the [shared vectors](../vectors/atyha-v1.json), including
all directory scenarios, and use a temporary local WebSocket relay. The
interoperability script copies the Go echo example into `target/` and disables
its public STUN fallback only for that test. No public relays are exercised.

For a manual echo test, run `cargo run --features rtc --example echo -- host`
then `cargo run --features rtc --example echo -- join CODE`. Both commands
accept `--app ID`, `--password PW`, `--relays URLS` and `--loopback`. The
last option affects only ICE. Use test passwords only in shell arguments.

[Full Rust guide](https://ngspades.github.io/atyha/rust.html) ·
[Source for website and PDF](../docs/src/pages/rust.typ)


Preview the guide on [desktop](../docs/previews/atyha-rust.png)
or [mobile](../docs/previews/atyha-rust-mobile.png).
