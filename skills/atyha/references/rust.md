# Atyha in native Rust

Use Cargo and a Tokio runtime. The crate lives in `rust/`, not on crates.io.
Read [the Rust README](../../../rust/README.md) and start from the
[complete host/join example](../../../rust/examples/room.rs).

```toml
[dependencies]
atyha = { git = "https://github.com/ngspades/atyha", features = ["rtc"] }
tokio = { version = "1", features = ["rt", "macros", "time"] }
```

- Generate an application ID once per game, not once per peer. Set
  `Config::password` before opening or joining. Never log it or TURN credentials.
- Start `rtc::host(config, admit)` outside the rendering thread; show
  `server.room.code()` when the future succeeds. Use `admit` to check the
  joiner's protocol version and room capacity. Poll `server.accept()`
  continuously, then move each accepted `Peer` to its own task.
- Start `rtc::join(config, &typed)` for the client. Retain a clone of
  `config.cancel` for cancellation. Translate `Error::code()` in the lobby UI.
- Hand packets from `peer.recv()` to the game via a bounded queue. Use
  `Channel::Reliable` for ordered actions, `Channel::Unreliable` for fresh
  snapshots. Negotiate readiness before sending game actions.
- Public listing is opt-in (`Listing`, `Directory`); the code becomes visible.
  `room.unlist()` takes a full room off the list and keeps it open;
  `room.list(None)` lists it again.
  Close host and peers separately when leaving a match.
- For an existing WebRTC engine omit the `rtc` feature. Adapt `atyha::host`
  and `atyha::join` callbacks to exchange non-trickle SDP.
- Run `cargo test --locked --all-features` in `rust/`; with Go installed, also
  run `sh tests/interop.sh`. These are loopback checks, not public relay tests.
