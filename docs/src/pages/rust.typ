#import "../template.typ": *

Host a room, give a friend the code and exchange messages over WebRTC.
The #repo("rust/")[Rust crate] implements #xref("protocol")[Atyha v1]
on Tokio. It uses public Nostr relays for signalling. Game packets travel on
the peer connection, not through the relays.

= Add the crate <rust:install>

Use a current stable Rust toolchain (edition 2024) and a native build
environment with a C compiler and CMake. Add this to your game's `Cargo.toml`.
Cargo finds the `atyha` package in `rust/`. This is a Git dependency, not
a release on crates.io.

```toml
[dependencies.atyha]
git = "https://github.com/ngspades/atyha"
features = ["rtc"]

[dependencies.tokio]
version = "1"
features = ["rt", "macros", "time"]
```

Keep `rtc` for the two ready-made DataChannels. Omit it if your engine
already handles WebRTC and only needs #xref("rust", anchor: "signalling")[signalling].
From a local clone you can use `path = "../atyha/rust"` instead of `git`,
adjusting the path relative to your manifest.

= Host and join <rust:host-and-join>

Save this as `src/main.rs`. Run `cargo run` in the first terminal.
Once a relay confirms the subscription, the host prints a code.
In a second terminal run `cargo run -- HK4M-7TRW` with the *actual* code.
The joiner sends `ready`, reads `welcome` and closes. Set `ROOM_PASSWORD`
to the same value on both sides to require a password. To test with a relay
on this computer, set `LOCAL_RELAY=ws://127.0.0.1:7777` on both sides.

#raw(read("../../../rust/examples/room.rs"), lang: "rust", block: true)

The example accepts a single peer. In a game, keep calling `server.accept()`
and service each peer in its own task. Reject a join before allocating a connection
by returning `Err("room full".into())` from the admission callback. It receives
the joiner's `Option<&Meta>`. A closed room stops new joins; it does not close
peers already handed to your game.

#note[Generate a long random application ID *once*, then keep it in every build.
The example ID is public. Neither the ID nor the room code replaces a
#xref("security")[password].]

= Send and receive <rust:messages>

#table(
  columns: (auto, 1fr),
  table.header([Channel], [Use it for]),
  [`Channel::Reliable`], [Ordered messages such as chat, a lobby choice or the start of a round.],
  [`Channel::Unreliable`], [Unordered snapshots such as positions. No retransmits; a newer update supersedes a lost one.],
)

```rust
use atyha::rtc::Channel::{Reliable, Unreliable};

peer.send_text(Reliable, "start").await?;
peer.send(Unreliable, [1, 2, 3]).await?;
while let Some(packet) = peer.recv().await {
    // Check packet.channel, packet.text and packet.data before use.
}
```

An open channel does not mean another engine has installed its message
handlers. For interoperability, exchange an idempotent ready message before
sending one-off game actions. Keep reading while connected; incoming packets
are queued with bounded capacity.

= List a room <rust:directory>

Listing is optional. It makes the code *public*, even if the room has a
password. The directory is a hint, not a reservation: a room can be gone
or full by the time someone joins it.

```rust
use atyha::{Directory, Listing};

// Host: list the open room, then change the listing.
let mut listing = Listing::new(4);
listing.name = "Friday match".into();
server.room.list(Some(listing.clone()))?;
listing.players = 2;
server.room.set_listing(listing)?;

// Full: off the list, the room stays open. Then listed again.
server.room.unlist();
server.room.list(None)?;

// Browser: keep this handle and read rooms() on each refresh.
let directory = Directory::open(&config, 16).await?;
for room in directory.rooms() {
    println!("{} {}/{}", room.code, room.players, room.max);
}
```

For a listing from the start, set `config.listed` before opening the host.
`Listing::new(max)` defaults to one player, an empty name, the room's password
flag and 18 bits of work. `set_listing` changes only the name and counts; on a
room that never had a listing it starts the first one, as before. After
`unlist()` it publishes nothing: the change is kept for the next `list(None)`.

After `unlist()`, joining by code still works. `list(None)` repeats the last
listing; `list(Some(listing))` replaces every value. On a room that is already
listed, `Some` is an error (use `set_listing`, or `unlist` first) and `None`
does nothing. `is_listed()` tells whether the room is listed. Proof of work runs off the Tokio executor. See
#xref("protocol", anchor: "11-directory")[section 11] for the refresh, proof
and expiry rules.

= Bring your own WebRTC <rust:signalling>

Without the `rtc` feature the library still provides the complete room
exchange, including CPace, signed relay events, retries and the directory.
Your callbacks implement these two steps:

+ `atyha::host(config, callback).await?` passes a verified `Offer` with
  `sdp`, `meta` and `joiner` to an async callback. Set the remote offer, gather
  candidates and return `Reply::Answer(sdp)` or `Reply::Reject(reason)`.
+ `atyha::join(config, &code, callback).await?` calls the async callback with
  a `Challenge` containing `ice` and the host's `meta`. Use non-empty host ICE
  in preference to your own. Return `Ok(offer_sdp)`, then install the returned
  `Joined.sdp` as the answer on the same connection.

Exchange complete SDP only. Gather ICE for at most five seconds. The native
helper uses Google's public STUN when neither side supplies a server.
Set `config.ice` to a list of `IceServer` values for custom STUN or TURN.
Use short-lived TURN credentials: authenticated joiners receive them.

= Errors and cancellation <rust:errors>

Translate `Error::code()` values `bad_code`, `no_relay`, `no_room`,
`wrong_password`, `rejected`, `no_answer` and `cancelled` in your UI.
`Error::Rejected(reason)` includes untrusted text from the host. Local setup
may also fail with `invalid_config`, `random` or `rtc`.

Clone `config.cancel` before passing the configuration to `join`, then call
`cancel()` on the token to stop waiting. Cloned configurations share the same
token. Use a fresh configuration for an independent retry.

= Try the echo example <rust:tests>

From #repo("rust/")[`rust/`], in two terminals:

```sh
cargo run --features rtc --example echo -- host
cargo run --features rtc --example echo -- join HK4M-7TRW
```

Replace the code with the printed one. Expect `CONNECTED`, `RELIABLE echo hi`
and `UNRELIABLE 1,2,3`. Add `--relays ws://127.0.0.1:7777 --loopback` to
both commands if you run a local relay. `--loopback` by itself restricts ICE,
not signalling.

```sh
cargo test --locked --all-features
sh tests/interop.sh  # also needs Go 1.25 or newer
```

The tests use the #repo("vectors/atyha-v1.json")[shared vectors] and a
loopback relay. The second command runs both echo programs, swapping Rust and
Go as host, with and without a password. These are local checks, not tests of
public relay availability or NAT traversal.
