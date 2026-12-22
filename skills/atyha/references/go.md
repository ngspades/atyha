# Atyha in Go

Go 1.25+. Two packages; read `go/README.md` in the repository for the full API.

```bash
go get github.com/ngspades/atyha/go
```

| import | what |
| --- | --- |
| `atyha "github.com/ngspades/atyha/go"` | signalling only: codes, `NewHost`, `Join`, the directory |
| `"github.com/ngspades/atyha/go/rtc"` | data channels on Pion WebRTC: `HostPeers`, `JoinPeer` |

Good for Ebitengine games, bots, test clients and headless hosts.

## Host

```go
host, err := rtc.HostPeers(rtc.HostPeersOptions{
	HostOptions: atyha.HostOptions{
		App:  appID, // your own long random id
		Meta: atyha.Meta{"name": "Ana's room"},
	},
	Admit: func(meta atyha.Meta) string { return "" }, // or "room full"
	OnPeer: func(p *rtc.Peer) { // p.Reliable, p.Unreliable (*webrtc.DataChannel), p.Meta, p.PC
		p.Reliable.OnMessage(func(m webrtc.DataChannelMessage) { /* m.IsString, m.Data */ })
	},
})
if err != nil { /* ... */ }
<-host.Opened()
fmt.Println("code:", atyha.DisplayCode(host.Code()))
defer host.Close()
```

## Join

```go
peer, err := rtc.JoinPeer(ctx, rtc.JoinPeerOptions{JoinOptions: atyha.JoinOptions{
	App: appID, Code: typed, Password: "", Meta: atyha.Meta{"player": "p1"},
}})
switch {
case errors.Is(err, atyha.ErrNoRoom):        // no open room with that code
case errors.Is(err, atyha.ErrWrongPassword): // ask again
case err != nil:                             // other *atyha.JoinError codes, or a WebRTC failure
}
defer peer.Close()
peer.Reliable.SendText("hello")
peer.Unreliable.Send([]byte{1, 2, 3})
```

- Callbacks from Pion run on its goroutines: hand messages to the game loop through a channel or a mutex-guarded
  queue (Ebitengine's `Update` must not race with them).
- Cancelling `ctx` gives `cancelled`. `ICE` on the host options adds STUN/TURN and is forwarded to joiners.
- macOS: an unsigned, freshly built binary gets no incoming UDP while the application firewall is on, so two such
  binaries on one Mac may not connect over the LAN address. Allow or sign the binary, or test against the browser.
- Directory: `HostOptions.Listed = &atyha.Listing{Name: "Ana", Max: 4}`, `host.SetListing(...)` (name, players, max;
  on a host never listed it starts the first listing),
  `host.Unlist()` (off the list, the room stays open), `host.List(nil)` (back on it with the same values) or
  `host.List(&atyha.Listing{...})` (new values, also on a host never listed), `host.Listed()`;
  `atyha.ListRooms(ctx, atyha.ListOptions{App: appID, OnChange: redraw})` then `lister.Rooms()`.
