#import "../template.typ": *

#if is-html {
  el("p", class: "banner", el("img", src: up + "banner.png", alt: "Atyha"))
}

*Multiplayer with no server.* No game server, no signalling server, no
accounts: nothing to host, run, scale or pay for. *Atyha* lets one program (the
*joiner*) reach another (the *host*) by a short *room code* a person reads aloud
or pastes, `HK4M-7TRW`, and opens a direct WebRTC connection between them. The
two sides find each other through free *public Nostr relays*, and an optional
*password* protects
the room with a PAKE (CPace), so the relays and anyone watching them learn
nothing that lets them join a password room or tamper with the connection.

It was written for #link("https://github.com/ngspades")[Nexgen Spades], whose
players host matches on their own machines and invite friends by code, and it
is a transport layer any application can use: a game, a file transfer, a
whiteboard, anything two peers do over DataChannels.

New to this? #xref("eli5")[Explain like I'm 5] tells the whole thing as a
story first.

= The name <index:name>

_Atyha_ is Guarani: _aty_ is a gathering, an assembly (as in _Aty Guasu_, the
great assembly), and the suffix _-ha_ makes it a place. Atyha is _the meeting
place_: where players find each other.

= How it works <index:how>

#sequence(
  ("Joiner", "Nostr relays", "Host"),
  (
    (note: "both subscribe to the room's topic, derived from the code", at: (0, 2)),
    (from: 0, to: 1, text: "hello: CPace share Ya"),
    (from: 1, to: 2, text: "hello"),
    (from: 2, to: 1, text: "pake: Yb + sealed {ICE servers, meta}"),
    (from: 1, to: 0, text: "pake"),
    (note: "the password is right: both hold the same key", at: (0, 2)),
    (from: 0, to: 1, text: "offer: sealed SDP"),
    (from: 1, to: 2, text: "offer"),
    (from: 2, to: 1, text: "answer: sealed SDP"),
    (from: 1, to: 0, text: "answer"),
    (note: "ICE and DTLS, peer to peer: the relays are done", at: (0, 2)),
  ),
  caption: [Two relay round trips, then a direct WebRTC connection.],
)

+ The host draws a code (or is given one) and subscribes to the room's
  *topic* on several relays at once.
+ The joiner, given the code (and the password, if the room has one), runs
  CPace with the host through the relays. Both sides end with the same key
  only if the code and the password match; nobody else can compute it, and
  each attempt lets a guesser test a single password, online.
+ With that key the joiner sends its SDP offer and the host its answer,
  sealed (ChaCha20-Poly1305): the relays carry them but cannot read or change
  them, so the DTLS fingerprints inside are authentic.
+ WebRTC connects the two directly (STUN, or the host's TURN server, whose
  address and credentials travel sealed too). The relays are no longer used.

A join takes about two relay round trips plus ICE: around two seconds in our
tests, between Brazil and the public relays.

= What it is not <index:not>

- It is *signalling only*. It carries one complete offer and one complete
  answer (no trickle ICE); what runs on the connection is the application's.
  The libraries add the recommended DataChannel profile (a reliable and an
  unreliable channel) for convenience.
- It does not relay traffic. Two peers that cannot reach each other (both
  behind symmetric NATs) need a TURN server, as with any WebRTC application.
- It is not a lobby by default: a room is found by its code. A host that wants to be seen can *opt in* to an
  optional per-app #xref("protocol", anchor: "11-directory")[directory], so a game can show a list of open rooms
  (see below).

= Listing open rooms (optional) <index:directory>

A host can list its room in a *directory* of its application, so that people see the open rooms without knowing a
code: `listed: { name, max }` on the host, `listRooms({ app })` on the other side. The directory is a second
topic of the same relays and does not touch the exchange above. Listing makes the code public, which is why it
is opt-in; a password room is listed too and the password still decides who gets in. A host can take its room off the
list while it stays open (when it is full, for example) and list it again later.

On public relays nothing can stop spam, so each announcement carries a *proof of work* (NIP-13: the host mines 18
bits by default, a lister ignores anything under 16), entries expire 75 s after their last announcement, and a
lister keeps at most 256 entries and 4 per key. Use a long random application id of your own (not `chess` or `my-game`): the directory is shared with
every program that uses the same id, so an obvious one puts strangers in your lobby. All six implementations
behave the same way and run the same test vectors. Details: #xref("protocol", anchor: "11-directory")[section 11], and #xref("security", anchor: "directory")[Security].

= Implementations <index:implementations>

#table(
  columns: (auto, 1fr, auto),
  table.header([Language], [Where], [WebRTC helpers]),
  [TypeScript], [#xref("typescript")[`ts/`]: browsers and Node; the reference], [the browser's `RTCPeerConnection`, or node-datachannel],
  [C], [#xref("c")[`c/`]: native and Emscripten, poll driven, no threads], [any stack; the example uses libdatachannel],
  [Go], [#xref("go")[`go/`]], [pion/webrtc],
  [Rust], [#xref("rust")[`rust/`]: native Tokio], [webrtc-rs, optional],
  [C\# / Unity], [#xref("csharp")[`csharp/`]: pure managed, a UPM package], [com.unity.webrtc],
  [Godot 4], [#xref("godot")[`godot/`]: pure GDScript, every export platform (web included)], [webrtc-native, or the browser's],
)

Every implementation reproduces the same
#link(repo-url + "/blob/main/vectors/atyha-v1.json")[test vectors] including directory scenarios. The original five
libraries have been tested over public relays. Rust has been tested with Go on
loopback in both directions, with and without a password. #xref("start")[Getting started] shows the same host and join in each.

In the ngspades organization this is the room layer under the games:
#link(u-ngnet)[ngnet] carries Atyha's C library (`deps/atyha`) for the game
server and the desktop client, and the browser client loads the TypeScript
bundle — so in #link(u-site)[Nexgen Spades] a friend joins a hosted match by
the code above, with the transport explained in
#link(u-ngnet-manual)[the ngnet manual] and the server side in
#link(u-server-manual)[the server manual]. The sources are
`ts/`, `c/`, `go/`, `rust/`, `csharp/` and `godot/` in #link(repo-url)[this repository].

= Licence <index:licence>

MIT. The protocol is described in full in #xref("protocol")[Protocol]
(#repo("spec/atyha-v1.md") in this repository)\; anyone may implement it.
