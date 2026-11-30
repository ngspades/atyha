// The recommended DataChannel profile (spec section 9) on com.unity.webrtc
// 3.x, no trickle ICE: every candidate is in the SDP (gathering is awaited,
// up to 5 s). UNTESTED: written against the com.unity.webrtc 3.x API without
// a Unity install to compile it. Compiled only when com.unity.webrtc is
// present (see Atyha.WebRtc.asmdef); not on WebGL, which that package does
// not support.
//
// Note: com.unity.webrtc's OnMessage hands over bytes and does not say
// whether a message was sent as text or binary.

using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using Atyha.Json;
using Unity.WebRTC;

namespace Atyha.WebRtc
{
    public sealed class UnityPeer
    {
        public RTCPeerConnection Pc;
        /// <summary>channel 0: ordered and reliable</summary>
        public RTCDataChannel Reliable;
        /// <summary>channel 1: unordered, no retransmits</summary>
        public RTCDataChannel Unreliable;
        /// <summary>the other side's meta (the host's, for a joiner; the joiner's, for a host)</summary>
        public JsonObject Meta;

        public void Close()
        {
            try { Reliable?.Close(); } catch (Exception) { }
            try { Unreliable?.Close(); } catch (Exception) { }
            try { Pc?.Close(); Pc?.Dispose(); } catch (Exception) { }
        }
    }

    public static class UnityPeers
    {
        public static readonly IceServer[] DefaultIce = { new IceServer("stun:stun.l.google.com:19302") };

        static RTCPeerConnection NewPc(IList<IceServer> ice)
        {
            var servers = new List<RTCIceServer>();
            foreach (var s in ice)
                servers.Add(new RTCIceServer { urls = s.Urls, username = s.Username, credential = s.Credential });
            var config = new RTCConfiguration { iceServers = servers.ToArray() };
            return new RTCPeerConnection(ref config);
        }

        // these continuations run on the main thread (the atyha loop and Unity's SynchronizationContext both live there)
        static async Task Done(AsyncOperationBase op)
        {
            while (!op.IsDone) await Task.Yield();
            if (op.IsError) throw new Exception("webrtc: " + op.Error.message);
        }

        static async Task Gathered(RTCPeerConnection pc, int ms)
        {
            var until = DateTime.UtcNow.AddMilliseconds(ms);
            while (pc.GatheringState != RTCIceGatheringState.Complete && DateTime.UtcNow < until) await Task.Yield();
        }

        static Task Opened(RTCPeerConnection pc, RTCDataChannel[] channels, int ms)
        {
            var tcs = new TaskCompletionSource<bool>();
            int n = 0;
            void Ok() { if (++n == channels.Length) tcs.TrySetResult(true); }
            foreach (var ch in channels)
            {
                if (ch.ReadyState == RTCDataChannelState.Open) Ok();
                else ch.OnOpen = Ok;
            }
            pc.OnConnectionStateChange = state =>
            {
                if (state == RTCPeerConnectionState.Failed)
                    tcs.TrySetException(new Exception("the connection failed (no route between the two: a TURN server may be needed)"));
            };
            AtyhaLoop.Default.SetTimeout(ms, () => tcs.TrySetException(new TimeoutException("the connection did not open")));
            return tcs.Task;
        }

        /// <summary>joins a room and returns the open connection. options.MakeOffer is set here.</summary>
        public static async Task<UnityPeer> JoinPeerAsync(JoinOptions options, IList<IceServer> ice = null, CancellationToken cancellation = default)
        {
            RTCPeerConnection pc = null;
            RTCDataChannel reliable = null, unreliable = null;
            options.MakeOffer = async (hostIce, hostMeta) =>
            {
                pc = NewPc(hostIce ?? ice ?? DefaultIce);
                reliable = pc.CreateDataChannel("reliable", new RTCDataChannelInit());
                unreliable = pc.CreateDataChannel("unreliable", new RTCDataChannelInit { ordered = false, maxRetransmits = 0 });
                var offerOp = pc.CreateOffer();
                await Done(offerOp);
                var desc = offerOp.Desc;
                await Done(pc.SetLocalDescription(ref desc));
                await Gathered(pc, 5_000);
                return pc.LocalDescription.sdp;
            };
            try
            {
                var joined = await Joiner.JoinAsync(options, cancellation);
                var answer = new RTCSessionDescription { type = RTCSdpType.Answer, sdp = joined.Sdp };
                await Done(pc.SetRemoteDescription(ref answer));
                await Opened(pc, new[] { reliable, unreliable }, 20_000);
                return new UnityPeer { Pc = pc, Reliable = reliable, Unreliable = unreliable, Meta = joined.HostMeta };
            }
            catch
            {
                if (pc != null) { pc.Close(); pc.Dispose(); }
                throw;
            }
        }

        /// <summary>hosts a room; every joiner whose code and password are right becomes a UnityPeer (on the main thread). options.OnOffer is set here.</summary>
        public static Host HostPeers(HostOptions options, Action<UnityPeer> onPeer, Func<JsonObject, string> admit = null)
        {
            var ice = options.Ice ?? (IList<IceServer>)DefaultIce;
            options.OnOffer = async offer =>
            {
                var refusal = admit?.Invoke(offer.Meta);
                if (refusal != null) return OfferReply.Reject(refusal);
                var pc = NewPc(ice);
                var channels = new Dictionary<string, RTCDataChannel>();
                var both = new TaskCompletionSource<bool>();
                pc.OnDataChannel = ch =>
                {
                    if (ch.Label == "reliable" || ch.Label == "unreliable") channels[ch.Label] = ch;
                    else ch.Close();
                    if (channels.Count == 2) both.TrySetResult(true);
                };
                try
                {
                    var remote = new RTCSessionDescription { type = RTCSdpType.Offer, sdp = offer.Sdp };
                    await Done(pc.SetRemoteDescription(ref remote));
                    var answerOp = pc.CreateAnswer();
                    await Done(answerOp);
                    var desc = answerOp.Desc;
                    await Done(pc.SetLocalDescription(ref desc));
                    await Gathered(pc, 5_000);
                }
                catch (Exception)
                {
                    pc.Close();
                    pc.Dispose();
                    throw;
                }
                var sdp = pc.LocalDescription.sdp;
                Watch(pc, both.Task, channels, offer.Meta, onPeer);
                return OfferReply.Answer(sdp);
            };
            return new Host(options);
        }

        static async void Watch(RTCPeerConnection pc, Task both, Dictionary<string, RTCDataChannel> channels, JsonObject meta, Action<UnityPeer> onPeer)
        {
            var timeout = new TaskCompletionSource<bool>();
            var timer = AtyhaLoop.Default.SetTimeout(30_000, () => timeout.TrySetResult(true));
            try
            {
                if (await Task.WhenAny(both, timeout.Task) != both) throw new TimeoutException();
                timer.Cancel();
                await Opened(pc, new[] { channels["reliable"], channels["unreliable"] }, 20_000);
                onPeer(new UnityPeer { Pc = pc, Reliable = channels["reliable"], Unreliable = channels["unreliable"], Meta = meta });
            }
            catch (Exception)
            {
                pc.Close();
                pc.Dispose();
            }
        }
    }
}
