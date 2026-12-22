# Atyha for Go

Join a host by a short room code (`HK4M-7TRW`) over WebRTC, signalled through public Nostr relays, with an
optional password (CPace). Go implementation of [Atyha v1](../spec/atyha-v1.md); it reproduces
[the test vectors](../vectors/atyha-v1.json) and interoperates with the TypeScript reference.

Licence: MIT. Go 1.25 or newer.

```
go get github.com/ngspades/atyha/go
```

Two packages:

| import | what |
| --- | --- |
| `atyha "github.com/ngspades/atyha/go"` | signalling only, no WebRTC dependency: codes, topic, CPace, keys, sealing, messages, the `Bus` (Nostr, in-memory), `Host`, `Join` |
| `"github.com/ngspades/atyha/go/rtc"` | the recommended DataChannel profile (spec section 9) on Pion WebRTC: `HostPeers`, `JoinPeer` |

## Quick start (with WebRTC)

Host:

```go
host, err := rtc.HostPeers(rtc.HostPeersOptions{
	HostOptions: atyha.HostOptions{
		App:      "my-game",
		Password: "", // or a password
		Meta:     atyha.Meta{"name": "Gustavo's room"},
		OnOpen:   func() { /* reachable */ },
	},
	Admit: func(meta atyha.Meta) string { return "" }, // or a refusal reason ("room full")
	OnPeer: func(p *rtc.Peer) {
		p.Reliable.OnMessage(func(m webrtc.DataChannelMessage) { /* ... */ })
	},
})
<-host.Opened()
fmt.Println("code:", atyha.DisplayCode(host.Code()))
defer host.Close()
```

Joiner:

```go
peer, err := rtc.JoinPeer(ctx, rtc.JoinPeerOptions{JoinOptions: atyha.JoinOptions{
	App: "my-game", Code: "hk4m 7trw", Password: "",
	Meta: atyha.Meta{"player": "p1"},
}})
switch {
case errors.Is(err, atyha.ErrWrongPassword): // ...
case errors.Is(err, atyha.ErrNoRoom):        // ...
}
defer peer.Close()
peer.Reliable.SendText("hello")
```

`Peer` is `{PC, Reliable, Unreliable, Meta}`: `reliable` is ordered and reliable, `unreliable` is unordered with
no retransmits; `Meta` is the other side's meta. No trickle ICE: each side waits for gathering to complete (at
most 5 s). `JoinPeerOptions.ICE` and `HostOptions.ICE` set STUN/TURN (default `stun:stun.l.google.com:19302`); a
host's ICE list is sent to its joiners, who use it. `API` takes a `*webrtc.API` for custom Pion settings.

## Signalling only (bring your own WebRTC)

```go
host, err := atyha.NewHost(atyha.HostOptions{
	App: "my-game",
	OnOffer: func(ctx context.Context, o atyha.OfferInfo) (atyha.OfferReply, error) {
		answer := makeAnswer(o.SDP) // complete SDP, no trickle
		return atyha.OfferReply{SDP: answer}, nil // or OfferReply{Reject: "room full"}
	},
})

joined, err := atyha.Join(ctx, atyha.JoinOptions{
	App: "my-game", Code: code, Password: pw,
	MakeOffer: func(ctx context.Context, ice []atyha.IceServer, hostMeta atyha.Meta) (string, error) {
		return makeOffer(ice) // complete offer SDP
	},
})
// joined.SDP is the host's answer, joined.HostMeta its meta
```

### API summary

- Codes: `GenerateCode()`, `ParseCode(text) (string, bool)`, `DisplayCode(code)`, `Alphabet`, `CodeLength`.
- Protocol: `TopicOf`, `PrsOf`, `CiOf`, `KeysOf`, `Seal`/`SealBytes`, `OpenBytes`, `Message`, `ParseMessage`,
  `B64u`/`Unb64u`, `JoinerStart`/`HostRespond`/`JoinerFinish`.
- CPace: `LvCat`, `GeneratorString`, `Generator`, `NewShare`, `ScalarMultVfy`, `ISK`, `SampleScalar`.
- Nostr: `NostrBus(NostrOptions{Relays, VerifySignatures, DialTimeout})`, `DefaultRelays`, `Event`, `EventID`,
  `EventSerialization`, `NewSigner`, `VerifyEvent`.
- Transport interface: `Bus`, `BusHandlers`, `BusFactory`; `MemoryHub()` for tests.
- Directory: `DirTopicOf`, `DirMessage` (`Encode`, `ParseDirMessage`), `LeadingZeroBits`, `EventInfo`, `DirBus`,
  `DirBusHandlers`, `DirBusFactory`, `DirBusFlusher`, `NostrDirBus(NostrOptions)`, `DirMemoryHub()`; `Listing`, `HostOptions.Listed`,
  `(*Host).List/Unlist/Listed/SetListing` (errors `ErrNoListing`, `ErrListed`, `ErrHostClosed`); `ListRooms(ctx, ListOptions) (*Lister, error)`, `(*Lister).Rooms/Close`, `RoomEntry`.
- Host: `NewHost(HostOptions)`, `(*Host).Code/Opened/IsOpen/Close`. Options: `App, Code, Password, ICE, Meta,
  OnOffer, OnOpen, HelloBudget (20/min), Bus, Log`.
- Join: `Join(ctx, JoinOptions) (Joined, error)`. Options: `App, Code, Password, Meta, MakeOffer, Timeout (25 s),
  Bus, Log`. Errors are `*JoinError{Code, Message}` with codes `bad_code no_relay no_room wrong_password rejected
  no_answer cancelled`; match with `errors.Is(err, atyha.ErrNoRoom)` etc. Cancelling `ctx` gives `cancelled`.

Behaviour follows the TS reference: hello and offer re-sent every 2 s; 25 s for the pake and again for the
answer; an unopenable pake gives `wrong_password` after 4 s more; the host answers 20 hellos per sliding minute,
keeps attempts 60 s and re-sends its pake/answer for repeated hellos/offers; events outside ±60 s, own events and
already-seen event ids are dropped; a relay answering `rate-limited:` waits 60 s before reconnecting, one answering
`blocked:`/`restricted:`/`auth-required:`/`pow:` is dropped for the session; reconnects back off 2 s to 30 s.

## Example: echo

```
go run ./examples/echo host [--app A] [--password P]
go run ./examples/echo join <code> [--app A] [--password P]
```

The host prints `CODE XXXX-XXXX` then `PEER <meta>` per joiner, answers text `x` on reliable with `echo x` and
sends other messages back on their channel. The joiner sends `hi` and 3 bytes and prints `CONNECTED`, `RELIABLE`,
`UNRELIABLE` (exit 0), or `FAILED <code> <message>` (exit 2). Same contract as `ts/tools/peer.ts`, so the two
interoperate. `--relays a,b` replaces the relay list, `-v` logs relay events to stderr, `--loopback` keeps WebRTC
on 127.0.0.1.

**macOS firewall:** with the application firewall on, a freshly built (unsigned) Go binary gets no incoming UDP,
so two such binaries on one Mac cannot connect over the LAN address (Go to an allowed program, like Node, works).
Allow the binary in the firewall, sign it, or use `--loopback` for a same-machine test.

## Directory (listing open rooms)

A host can list its room in a per-application directory (spec section 11), so people can see the rooms of an
application without knowing a code. Listing makes the code public: anyone who reads the directory can join, and a
password room is listed too (with `pw` set; the password still decides who gets in). Listed events carry a
proof of work (NIP-13): hosts mine 18 bits by default, listers accept 16 or more, and the mining runs in the
background so it never blocks a call.

Host (listing is optional; `Max` is required, the other fields default; `SetListing` changes name, players and
max, and closing the host sends `gone`):

```go
one, two := 1, 2
host, err := atyha.NewHost(atyha.HostOptions{
	App:      "my-game",
	Password: pw,
	OnOffer:  onOffer,
	Listed:   &atyha.Listing{Name: "Sala do Gustavo", Max: 4, Players: &one}, // Pow nil: 18 bits
})
// when the room fills up or someone leaves:
host.SetListing(atyha.Listing{Name: "Sala do Gustavo", Max: 4, Players: &two})
// when the match starts: off the list, still open to whoever has the code
host.Unlist()
// and back on it, with the same values:
host.List(nil)
```

`Unlist` sends `gone` and stops announcing; the room stays open. `List(nil)` lists again what was listed before,
with what `SetListing` changed meanwhile (while unlisted it publishes nothing); `List(&atyha.Listing{...})` starts a
listing with new values, `Password` and `Pow` included, also on a host opened without `Listed` (as
`SetListing` does there, for the first listing). Each `List` is a new directory subscription with a new key; its
first announcement waits, in the background, until the `gone` of the listing before was sent. `List` with values on a
listed room is `ErrListed`; `List(nil)` on a host that never had a listing is `ErrNoListing`; after `Close`, `List`
and `SetListing` are `ErrHostClosed`. `Listed()` tells whether the room is listed. These methods may be called from any goroutine.

Lister:

```go
lister, err := atyha.ListRooms(ctx, atyha.ListOptions{
	App:      "my-game",
	OnChange: func() { redraw() }, // called when the list changes, expiry included
})
if err != nil { /* ... */ }
defer lister.Close()

for _, r := range lister.Rooms() { // sorted by code
	fmt.Println(r.Code, r.Name, r.Players, r.Max, r.Password)
	// then atyha.Join(ctx, atyha.JoinOptions{App: "my-game", Code: r.Code, ...}); the list is a hint
}
```

A listing lasts 75 s without a new announcement (hosts announce every 30 s). A lister keeps one entry per code (the
first pubkey wins), at most 256 entries and 4 per pubkey, and drops the weakest entry only for one with more
proof-of-work bits. Each `gone` leaves a tombstone for 75 s (at most 256) so that older `room`s of the same code and
pubkey, replayed by relays newest first, stay out. `Listing.DirBus` and `ListOptions.Bus` take the transport (`DirMemoryHub()` in tests).
`Listing.Players`, `Password` and `Pow` are pointers: nil means the default (1 player, a password when the host has
one, 18 bits); an explicit value is checked, never clamped.

## Tests

```
go test ./...
```

Runs the directory tests (the vectors of section 11, message parsing, the lister rules with an injected clock, and a
host and a lister over the in-memory hub; proof of work at 8 bits for speed). Runs the whole vectors file (`../vectors/atyha-v1.json`, or `$ATYHA_VECTORS`), event id/escaping and BIP-340
sign/verify (including an event made by the TS reference), message parsing, the session over the in-memory bus
(right, empty and wrong password, another app, rejection, hello budget, cancel, no relay, repeats) and a real
Pion connection on loopback.
