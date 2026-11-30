// The echo example (same contract and output lines as ts/tools/peer.ts):
//   dotnet run --project Atyha.Echo -- host [--app A] [--password P]       prints "CODE XXXX-XXXX", then "PEER <meta>" per joiner
//   dotnet run --project Atyha.Echo -- join <code> [--app A] [--password P] sends "hi" (reliable) and 3 bytes (unreliable),
//                                                                            exits 0 on success, prints "FAILED <code>" otherwise
// The host answers a text "x" on reliable with "echo x" and sends any binary
// message back on the channel it came by. WebRTC is SIPSorcery's (managed).

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Atyha;
using Atyha.Json;
using SIPSorcery.Net;
using IceServer = Atyha.IceServer;

static class Program
{
    static readonly IceServer[] DefaultIce = { new IceServer("stun:stun.l.google.com:19302") };

    static async Task<int> Main(string[] args)
    {
        string Opt(string name, string d) { int i = Array.IndexOf(args, "--" + name); return i >= 0 && i + 1 < args.Length ? args[i + 1] : d; }
        string app = Opt("app", "atyha-example"), password = Opt("password", "");
        bool verbose = args.Contains("--verbose");
        Action<string> log = verbose ? (s => Console.Error.WriteLine("log " + s)) : null;

        if (args.Length >= 1 && args[0] == "host")
        {
            Host host = null;
            host = SipPeers.HostPeers(new HostOptions
            {
                App = app,
                Password = password,
                Meta = new JsonObject { { "name", "csharp echo host" } },
                Ice = DefaultIce,
                OnOpen = () => Console.WriteLine("CODE " + host.DisplayCode),
                Log = log,
            }, peer =>
            {
                Console.WriteLine("PEER " + (peer.Meta != null ? peer.Meta.ToString() : "null"));
                peer.Reliable.onmessage += (dc, proto, data) =>
                {
                    if (proto == DataChannelPayloadProtocols.WebRTC_String || proto == DataChannelPayloadProtocols.WebRTC_String_Empty)
                        dc.send("echo " + Encoding.UTF8.GetString(data ?? new byte[0]));
                    else dc.send(data);
                };
                peer.Unreliable.onmessage += (dc, proto, data) =>
                {
                    if (proto == DataChannelPayloadProtocols.WebRTC_String || proto == DataChannelPayloadProtocols.WebRTC_String_Empty) dc.send(Encoding.UTF8.GetString(data ?? new byte[0]));
                    else dc.send(data);
                };
            });
            var done = new TaskCompletionSource<bool>();
            Console.CancelKeyPress += (s, e) => { e.Cancel = true; done.TrySetResult(true); };
            AppDomain.CurrentDomain.ProcessExit += (s, e) => host.Close();
            await done.Task;
            host.Close();
            await Task.Delay(300);
            return 0;
        }
        if (args.Length >= 2 && args[0] == "join")
        {
            try
            {
                var peer = await SipPeers.JoinPeerAsync(new JoinOptions
                {
                    App = app,
                    Code = args[1],
                    Password = password,
                    Meta = new JsonObject { { "player", "csharp echo joiner" } },
                    Log = log,
                }, DefaultIce);
                Console.WriteLine("CONNECTED " + (peer.Meta != null ? peer.Meta.ToString() : "null"));
                var text = new TaskCompletionSource<string>(TaskCreationOptions.RunContinuationsAsynchronously);
                var bin = new TaskCompletionSource<byte[]>(TaskCreationOptions.RunContinuationsAsynchronously);
                peer.Reliable.onmessage += (dc, proto, data) => text.TrySetResult(Encoding.UTF8.GetString(data ?? new byte[0]));
                peer.Unreliable.onmessage += (dc, proto, data) => bin.TrySetResult(data);
                peer.Reliable.send("hi");
                var t = await WithTimeout(text.Task, 10_000);
                // unreliable: send again until something comes back (it may be lost)
                byte[] b = null;
                for (int i = 0; i < 10 && b == null; i++)
                {
                    peer.Unreliable.send(new byte[] { 1, 2, 3 });
                    try { b = await WithTimeout(bin.Task, 1000); } catch (TimeoutException) { }
                }
                Console.WriteLine("RELIABLE " + t);
                Console.WriteLine("UNRELIABLE " + (b == null ? "(nothing)" : string.Join(",", b)));
                peer.Pc.close();
                await Task.Delay(200);
                return t == "echo hi" && b != null && b.SequenceEqual(new byte[] { 1, 2, 3 }) ? 0 : 1;
            }
            catch (JoinException e)
            {
                Console.WriteLine("FAILED " + e.CodeName + " " + e.Message);
                return 2;
            }
            catch (Exception e)
            {
                Console.WriteLine("FAILED  " + e.Message);
                return 2;
            }
        }
        Console.Error.WriteLine("usage: Atyha.Echo host|join <code> [--app A] [--password P] [--verbose]");
        return 64;
    }

    static async Task<T> WithTimeout<T>(Task<T> task, int ms)
    {
        if (await Task.WhenAny(task, Task.Delay(ms)) != task) throw new TimeoutException("no reply in " + ms + " ms");
        return await task;
    }
}

/// <summary>The recommended DataChannel profile (spec section 9) on SIPSorcery. No trickle ICE.</summary>
public sealed class SipPeer
{
    public RTCPeerConnection Pc;
    /// <summary>channel 0: ordered and reliable</summary>
    public RTCDataChannel Reliable;
    /// <summary>channel 1: unordered, no retransmits</summary>
    public RTCDataChannel Unreliable;
    /// <summary>the other side's meta</summary>
    public JsonObject Meta;
}

public static class SipPeers
{
    static RTCPeerConnection NewPc(IList<IceServer> ice)
    {
        var servers = new List<RTCIceServer>();
        foreach (var s in ice)
            foreach (var u in s.Urls)
                if (u.StartsWith("stun:") || u.StartsWith("turn:")) // SIPSorcery does not take turns:
                    servers.Add(new RTCIceServer { urls = u, username = s.Username, credential = s.Credential });
        return new RTCPeerConnection(new RTCConfiguration { iceServers = servers });
    }

    static async Task Gathered(RTCPeerConnection pc, int ms)
    {
        if (pc.iceGatheringState == RTCIceGatheringState.complete) return;
        var tcs = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        pc.onicegatheringstatechange += s => { if (s == RTCIceGatheringState.complete) tcs.TrySetResult(true); };
        if (pc.iceGatheringState == RTCIceGatheringState.complete) return;
        await Task.WhenAny(tcs.Task, Task.Delay(ms));
    }

    static Task Opened(RTCPeerConnection pc, RTCDataChannel[] channels, int ms)
    {
        var tcs = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        int n = 0;
        void Ok() { if (Interlocked.Increment(ref n) == channels.Length) tcs.TrySetResult(true); }
        foreach (var ch in channels)
        {
            if (ch.readyState == RTCDataChannelState.open) Ok();
            else ch.onopen += Ok;
        }
        pc.onconnectionstatechange += s =>
        {
            if (s == RTCPeerConnectionState.failed) tcs.TrySetException(new Exception("the connection failed (no route between the two: a TURN server may be needed)"));
        };
        Task.Delay(ms).ContinueWith(_ => tcs.TrySetException(new TimeoutException("the connection did not open")));
        return tcs.Task;
    }

    /// <summary>joins a room and returns the open connection</summary>
    public static async Task<SipPeer> JoinPeerAsync(JoinOptions options, IList<IceServer> ice, CancellationToken ct = default)
    {
        RTCPeerConnection pc = null;
        RTCDataChannel reliable = null, unreliable = null;
        options.MakeOffer = async (hostIce, hostMeta) =>
        {
            pc = NewPc(hostIce ?? ice);
            reliable = await pc.createDataChannel("reliable");
            unreliable = await pc.createDataChannel("unreliable", new RTCDataChannelInit { ordered = false, maxRetransmits = 0 });
            var offer = pc.createOffer();
            await pc.setLocalDescription(offer);
            await Gathered(pc, 5_000);
            return pc.localDescription.sdp.ToString();
        };
        try
        {
            var joined = await Joiner.JoinAsync(options, ct);
            var r = pc.setRemoteDescription(new RTCSessionDescriptionInit { type = RTCSdpType.answer, sdp = joined.Sdp });
            if (r != SetDescriptionResultEnum.OK) throw new Exception("the answer was refused: " + r);
            await Opened(pc, new[] { reliable, unreliable }, 20_000);
            return new SipPeer { Pc = pc, Reliable = reliable, Unreliable = unreliable, Meta = joined.HostMeta };
        }
        catch
        {
            pc?.close();
            throw;
        }
    }

    /// <summary>hosts a room; every joiner whose code and password are right becomes a SipPeer</summary>
    public static Host HostPeers(HostOptions options, Action<SipPeer> onPeer, Func<JsonObject, string> admit = null)
    {
        var ice = options.Ice ?? new List<IceServer> { new IceServer("stun:stun.l.google.com:19302") };
        options.OnOffer = async offer =>
        {
            var refusal = admit?.Invoke(offer.Meta);
            if (refusal != null) return OfferReply.Reject(refusal);
            var pc = NewPc(ice);
            var channels = new Dictionary<string, RTCDataChannel>();
            var both = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            pc.ondatachannel += ch =>
            {
                lock (channels)
                {
                    if (ch.label == "reliable" || ch.label == "unreliable") channels[ch.label] = ch;
                    else ch.close();
                    if (channels.Count == 2) both.TrySetResult(true);
                }
            };
            var r = pc.setRemoteDescription(new RTCSessionDescriptionInit { type = RTCSdpType.offer, sdp = offer.Sdp });
            if (r != SetDescriptionResultEnum.OK) { pc.close(); return OfferReply.Reject("bad offer: " + r); }
            var answer = pc.createAnswer();
            await pc.setLocalDescription(answer);
            await Gathered(pc, 5_000);
            var sdp = pc.localDescription.sdp.ToString();
            _ = Task.Run(async () =>
            {
                try
                {
                    if (await Task.WhenAny(both.Task, Task.Delay(30_000)) != both.Task) throw new TimeoutException();
                    await Opened(pc, new[] { channels["reliable"], channels["unreliable"] }, 20_000);
                    onPeer(new SipPeer { Pc = pc, Reliable = channels["reliable"], Unreliable = channels["unreliable"], Meta = offer.Meta });
                }
                catch
                {
                    pc.close();
                }
            });
            return OfferReply.Answer(sdp);
        };
        return new Host(options);
    }
}
