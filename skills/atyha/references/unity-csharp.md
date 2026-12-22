# Atyha in Unity and C#

The C# implementation is pure managed code (netstandard2.1, C# 9, no native code, no JSON library), so the
signalling core runs everywhere Unity runs, WebGL included. Peer connections in Unity come from
`com.unity.webrtc`. Read `csharp/README.md` in the repository for the full API.

**Status, tell the user:** the core is tested (vectors, sessions, interop with the TS, C, Go and Godot builds over
the real relays). The Unity glue (main-thread pump, WebGL WebSocket, `UnityPeers`, the Echo sample) was compiled
against stand-ins and **has not been run in the Unity editor yet**. Expect to verify it in the first integration and
report issues at https://github.com/ngspades/atyha/issues.

## Install (Unity 2021.3+)

Package Manager > **Add package from git URL**:

```
https://github.com/ngspades/atyha.git?path=/csharp/unity/com.ngspades.atyha
```

or in `Packages/manifest.json`:

```json
"com.ngspades.atyha": "https://github.com/ngspades/atyha.git?path=/csharp/unity/com.ngspades.atyha"
```

For WebRTC also add `com.unity.webrtc` 3.x (3.0.0-pre.7 or later). The `Atyha.WebRtc` assembly (`UnityPeers`)
compiles only when that package is present. Import the **Echo** sample from the Package Manager to try it: put
`EchoSample` on a GameObject, press Play, **Host** shows the code, **Join** takes code and password.

## Threads

Everything runs on an `AtyhaLoop`; in Unity the package pumps `AtyhaLoop.Default` from a hidden MonoBehaviour,
so every callback (`OnOpen`, `OnOffer`, `MakeOffer`, `Log`, `onPeer`) runs on the **main thread**, and
`await UnityPeers.JoinPeerAsync(...)` resumes there. Touch GameObjects freely in them.

## Host and join with data channels

```csharp
using Atyha;
using Atyha.Json;
using Atyha.WebRtc;

const string AppId = "my-game-3f9a6c1e7b2d4a80"; // generate your own once

// Host
Host host = null;
host = UnityPeers.HostPeers(new HostOptions {
    App = AppId,
    Password = "",                                   // optional
    Meta = new JsonObject { { "name", "Ana's room" } },
    OnOpen = () => ShowCode(host.DisplayCode),       // "HK4M-7TRW"
}, peer => {                                         // a joiner, both channels open
    // peer.Meta: the joiner's JsonObject; peer.Reliable / peer.Unreliable: RTCDataChannel; peer.Pc
    peer.Reliable.OnMessage = bytes => OnMessage(peer, bytes);
    peer.Unreliable.OnMessage = bytes => OnState(peer, bytes);
}, admit: meta => players.Count >= 3 ? "room full" : null);
// host.Close() when the match ends (also in OnDestroy)

// Join
try {
    UnityPeer peer = await UnityPeers.JoinPeerAsync(new JoinOptions {
        App = AppId, Code = typedCode, Password = typedPassword,
        Meta = new JsonObject { { "player", "Bia" }, { "version", 1 } },
    });
    peer.Reliable.Send("hello");                     // string or byte[]
    peer.Unreliable.Send(new byte[] { 1, 2, 3 });
} catch (JoinException e) {
    ShowError(e.CodeName, e.Message);                // "no_room", "wrong_password", "rejected" (Message = reason)...
}
```

- `com.unity.webrtc` hands every message over as `byte[]` and does not say whether it was text. Agree on one
  encoding per channel (for example UTF-8 JSON on reliable, binary structs on unreliable).
- Detect leaves with `peer.Pc.OnConnectionStateChange` (`Failed`, `Closed`, or `Disconnected` for a few seconds).
  `peer.Close()` closes both channels and the connection.
- The host relays between joiners itself (star topology). Port the logic of `templates/atyha-net.js`: a hello from
  the joiner before the host writes to it, a roster for newcomers, join and leave announcements, and the sender
  id stamped by the host.

## Netcode libraries (Netcode for GameObjects, Mirror, FishNet)

Atyha is not a transport for those out of the box. Two options: use Atyha as the lobby only (exchange an address
or relay join code in `meta`), or write a custom transport for the library on top of the two data channels (one
reliable, one unreliable maps well to their channel model). Say which one you are doing before writing it.

## WebGL builds

The signalling core works on WebGL (browser WebSockets through `AtyhaWebSocket.jslib`), but `com.unity.webrtc`
does not support WebGL. There, write a small `.jslib` around the browser's `RTCPeerConnection` and use `Host`
(`OnOffer`) and `Joiner.JoinAsync` (`MakeOffer`) with it: the joiner creates the channels `reliable` and
`unreliable` (the second with `ordered: false, maxRetransmits: 0`) before its offer, waits for ICE gathering to
complete (no trickle), and returns the complete SDP. Alternatively, run the whole network layer in JavaScript with
the `atyha` npm package and talk to it from C# through the `.jslib`.

## Plain .NET (servers, tools, other engines)

The `Atyha` core works in any .NET 8+ program (`Host`, `Joiner.JoinAsync`, `Directory.List`). Pair it with a .NET
WebRTC stack such as SIPSorcery (`csharp/Atyha.Echo` shows how). Outside Unity, callbacks run on the loop's
background thread unless you create your own `AtyhaLoop`, pass it as `options.Loop` and call `loop.Update()` from
your game loop.

## Directory

```csharp
var host = new Host(new HostOptions { App = AppId, OnOffer = ..., Listed = new ListingOptions { Name = "Ana", Max = 4, Players = 1 } });
host.SetListing("Ana", 2, 4);
host.Unlist();   // off the directory (a match started); the room stays open, joining by code still works
host.List();     // listed again with the last values; host.List(new ListingOptions { ... }) sets new ones
var lister = Directory.List(new ListOptions { App = AppId, OnChange = () => Redraw() });
foreach (var r in lister.Rooms) Show(RoomCode.Display(r.Code), r.Name, $"{r.Players}/{r.Max}", r.Password);
lister.Dispose();
```

`List` also lists a host made without `Listed` (pass a `ListingOptions`). `SetListing` while unlisted publishes nothing
and is kept for the next `List()`. Passing a listing to a room that is listed already throws: use `SetListing`, or
`Unlist` first. `host.IsListed` tells which state it is in.

Mining the proof of work in managed SHA-256 took 1 to 7 s on a desktop; it runs in slices on the loop.
