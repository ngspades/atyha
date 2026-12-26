#import "../template.typ": *

Every implementation has the same two sides. The *host* opens a room and
answers every joiner whose code (and password) is right; the *joiner* turns a
code into an open connection. The examples below use the recommended
DataChannel profile: `reliable` (ordered, reliable) and `unreliable`
(unordered, no retransmits), both made by the joiner before its offer.

Adding Atyha to a game with a coding agent instead? The agent skill in
#repo("skills/atyha/SKILL.md") teaches the lobby flow, what to send, and the
pitfalls, with a tested drop-in module for JavaScript games — installing it
and what it contains is #xref("agents")[For AI coding agents].

Pick an *application id* (`app`) of your own, such as `"my-game"`: rooms of
another application are never seen.

= TypeScript <start:typescript>

```ts
import { hostPeers, joinPeer, displayCode } from 'atyha';

// the host
const host = hostPeers({
  app: 'my-game-3f9a6c1e7b2d4a80',    // your own long random id, not just 'my-game' (see below)
  password: '',                       // optional; any length
  onOpen: () => console.log('code', displayCode(host.code)),
  onPeer: (peer) => {
    peer.reliable.onmessage = (e) => peer.reliable.send('echo ' + e.data);
  },
});

// the joiner
const peer = await joinPeer({ app: 'my-game', code: 'hk4m 7trw', password: '' });
peer.reliable.send('hi');
```

*Pick a long random `app` id once and keep it.* It separates your rooms, and your lobby if you list rooms, from every
other program that uses Atyha: a short id such as `my-game` is shared with whoever else chose it. In Node pass
`RTCPeerConnection` from `node-datachannel/polyfill`. Errors are
`JoinError` with a `code`: `bad_code`, `no_relay`, `no_room`,
`wrong_password`, `rejected`, `no_answer`, `cancelled`.

Optional: list the room so people can see it without a code (the other languages have the same, see their pages):

```ts
const host = hostPeers({ app: 'my-game', listed: { name: 'Sala do Gustavo', max: 4 }, onPeer: /* ... */ });
host.setListing({ players: 2 });                      // keep the list in step with the room
host.unlist();                                        // full: off the list, the room stays open
host.list();                                          // a player left: listed again

const list = listRooms({ app: 'my-game', onChange: (rooms) => show(rooms) });
list.rooms();   // [{ code, name, players, max, password, pow, seen }]
```

= C <start:c>

The C library is signalling only and never blocks: call the poll every frame.

```c
#include <atyha.h>
#include <atyha_libdatachannel.h>

atyha_ws_backend* ws = atyha_libdatachannel_backend_create(NULL);
atyha_join_config jc = { .app = "my-game", .code = "HK4M-7TRW", .password = "" };
jc.transport.ws = ws;
atyha_joiner* j = atyha_joiner_create(&jc);

atyha_event ev;
while (atyha_joiner_poll(j, atyha_now_ms(), &ev)) {
    if (ev.type == ATYHA_EV_NEED_OFFER) {
        /* make the peer connection with ev.ice (ev.ice_count servers),
           wait for ICE gathering, then: */
        atyha_joiner_set_offer(j, my_offer_sdp);
    } else if (ev.type == ATYHA_EV_ANSWER) {
        /* set ev.sdp as the remote description */
    } else if (ev.type == ATYHA_EV_ERROR) {
        printf("failed: %s\n", atyha_error_name(ev.error));
    }
}
```

The host side is `atyha_host_create`, `atyha_host_poll` (events
`ATYHA_EV_OPEN` and `ATYHA_EV_OFFER`) and `atyha_host_answer` /
`atyha_host_reject`, which may be called on any later tick.

= Go <start:go>

```go
import (
    atyha "github.com/ngspades/atyha/go"
    "github.com/ngspades/atyha/go/rtc"
)

// the host
host, err := rtc.HostPeers(rtc.HostPeersOptions{
    HostOptions: atyha.HostOptions{App: "my-game", Password: ""},
    OnPeer: func(p *rtc.Peer) { /* p.Reliable, p.Unreliable */ },
})
<-host.Opened()
fmt.Println("code:", atyha.DisplayCode(host.Code()))

// the joiner
peer, err := rtc.JoinPeer(ctx, rtc.JoinPeerOptions{JoinOptions: atyha.JoinOptions{
    App: "my-game", Code: "hk4m 7trw", Password: "",
}})
if errors.Is(err, atyha.ErrWrongPassword) { /* ask for it */ }
peer.Reliable.SendText("hi")
```

= Rust <start:rust>

Use the #xref("rust")[Rust crate] with its `rtc` feature on Tokio. In the
repository, run these in separate terminals, replacing `HK4M-7TRW` with
the code printed by the first:

```sh
cd rust
cargo run --features rtc --example room
cargo run --features rtc --example room -- HK4M-7TRW
```

The client sends `ready`, reads `welcome` and disconnects.
#xref("rust", anchor: "host-and-join")[Copy the complete example] to
use it from your own Cargo application.

= C\# and Unity <start:csharp>

```cs
using Atyha;

var host = new Host(new HostOptions {
    App = "my-game",
    OnOpen = () => Debug.Log("code " + host.DisplayCode),
    OnOffer = async offer => OfferReply.Answer(await MakeAnswer(offer.Sdp)),
});

try {
    var joined = await Joiner.JoinAsync(new JoinOptions {
        App = "my-game", Code = "HK4M-7TRW", Password = "",
        MakeOffer = async (ice, hostMeta) => await MakeOffer(ice),
    });
    // joined.Sdp is the host's answer
} catch (JoinException e) when (e.Code == JoinErrorCode.WrongPassword) { }
```

In Unity, `UnityPeers.HostPeers` and `UnityPeers.JoinPeerAsync` do the WebRTC
part with com.unity.webrtc.

= Godot <start:godot>

```gdscript
const AtyhaMultiplayer := preload("res://addons/atyha/atyha_multiplayer.gd")
var net := AtyhaMultiplayer.new()
add_child(net)
net.room_opened.connect(func(code): print(code))     # host
net.join_failed.connect(func(error, reason): print(error, " ", reason))
net.host_game("my-game", {})                          # or net.join_game("my-game", "HK4M-7TRW")
# then @rpc and the rest of Godot's multiplayer API, as with ENet
```

The addon is pure GDScript (the WebRTC plugin on desktop and mobile, nothing on the web); see #xref("godot")[Godot].

= Try it <start:try>

The repository's reference peer hosts or joins from a terminal, and every
implementation's example prints the same lines, so any two can be tried
together:

```sh
cd ts && pnpm install
node tools/peer.ts host --password 123           # prints CODE XXXX-XXXX
node tools/peer.ts join XXXX-XXXX --password 123 # CONNECTED, RELIABLE echo hi
```
