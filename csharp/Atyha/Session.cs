// The exchange (spec section 7), over any bus: a Host that answers offers,
// and Joiner.JoinAsync, which turns a code and a password into the host's
// answer SDP. Nothing here knows WebRTC: the caller makes the offer and uses
// the answer. Every callback runs on the session's AtyhaLoop (see there).

using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using Atyha.Crypto;
using Atyha.Json;
using Atyha.Transport;

namespace Atyha
{
    /// <summary>An RTCIceServer: urls, and an optional username and credential (TURN).</summary>
    public sealed class IceServer
    {
        public string[] Urls;
        public string Username;
        public string Credential;

        public IceServer() { }
        public IceServer(string url, string username = null, string credential = null)
        {
            Urls = new[] { url };
            Username = username;
            Credential = credential;
        }

        public JsonObject ToJson()
        {
            var o = new JsonObject();
            if (Urls != null && Urls.Length == 1) o["urls"] = Urls[0];
            else
            {
                var a = new JsonArray();
                if (Urls != null) foreach (var u in Urls) a.Add(u);
                o["urls"] = a;
            }
            if (Username != null) o["username"] = Username;
            if (Credential != null) o["credential"] = Credential;
            return o;
        }

        /// <summary>the server, or null when the object is not one</summary>
        public static IceServer FromJson(JsonValue v)
        {
            var o = v as JsonObject;
            if (o == null) return null;
            var s = new IceServer();
            var urls = o["urls"];
            if (urls != null && urls.AsString != null) s.Urls = new[] { urls.AsString };
            else if (urls is JsonArray a)
            {
                var list = new List<string>();
                foreach (var u in a) if (u.AsString != null) list.Add(u.AsString);
                if (list.Count == 0) return null;
                s.Urls = list.ToArray();
            }
            else return null;
            if (o["username"] != null) s.Username = o["username"].AsString;
            if (o["credential"] != null) s.Credential = o["credential"].AsString;
            return s;
        }

        public override string ToString() { return JsonWriter.Write(ToJson()); }
    }

    // ------------------------------------------------------------------ host

    public sealed class OfferInfo
    {
        public string Sdp;
        /// <summary>the joiner's meta, or null</summary>
        public JsonObject Meta;
        /// <summary>the joiner's peer id for this attempt</summary>
        public string Joiner;
    }

    /// <summary>an answer SDP, or a refusal the joiner is shown</summary>
    public sealed class OfferReply
    {
        public readonly string Sdp;
        public readonly string RejectReason;

        OfferReply(string sdp, string reject) { Sdp = sdp; RejectReason = reject; }

        public static OfferReply Answer(string sdp) { return new OfferReply(sdp ?? throw new ArgumentNullException(nameof(sdp)), null); }
        public static OfferReply Reject(string reason) { return new OfferReply(null, reason ?? "refused"); }
    }

    public sealed class HostOptions
    {
        /// <summary>the application id (required)</summary>
        public string App;
        /// <summary>canonical or typed; a fresh one when null</summary>
        public string Code;
        /// <summary>"" or null: the code alone opens the room</summary>
        public string Password;
        /// <summary>sent to joiners so they use the same STUN/TURN</summary>
        public IList<IceServer> Ice;
        /// <summary>sent to every joiner whose password was right (a server name, a version)</summary>
        public JsonObject Meta;
        /// <summary>the application's answer to an offer (required); runs on the loop</summary>
        public Func<OfferInfo, Task<OfferReply>> OnOffer;
        /// <summary>the room is reachable (a relay confirmed the subscription)</summary>
        public Action OnOpen;
        /// <summary>hellos answered per minute (spec 7.4)</summary>
        public int HelloBudget = 20;
        /// <summary>Nostr.Bus() when null</summary>
        public BusFactory Bus;
        public Action<string> Log;
        /// <summary>AtyhaLoop.Default when null</summary>
        public AtyhaLoop Loop;
        /// <summary>list the room in the directory (spec 11); null: not listed (Host.List can list it later)</summary>
        public ListingOptions Listed;
    }

    public sealed class Host : IDisposable
    {
        sealed class Attempt
        {
            public string Joiner;
            public SessionKeys Keys;
            public Message Pake;
            public Message Reply;
            public bool Busy;
            public long At;
        }

        readonly HostOptions options;
        readonly string id = B64u.Encode(SecureRandom.Bytes(16));
        readonly AtyhaLoop loop;
        readonly IBus bus;
        readonly Dictionary<string, Attempt> attempts = new Dictionary<string, Attempt>();
        readonly List<long> hellos = new List<long>();
        readonly LoopTimer sweeper;
        readonly string password;
        readonly object listGate = new object(); // guards the three below
        ListingOptions listing; // our copy of the last listing, kept while unlisted; null: never had one
        Announcer announcer; // null: not listed
        int leaving; // listings that ended and whose gone is not out yet: a new one starts after them
        volatile bool opened;
        volatile bool closed;

        /// <summary>the canonical code, "HK4M7TRW"</summary>
        public readonly string Code;

        /// <summary>"HK4M-7TRW"</summary>
        public string DisplayCode { get { return RoomCode.Display(Code); } }

        /// <summary>a relay confirmed the subscription</summary>
        public bool IsOpen { get { return opened; } }

        /// <summary>whether the room is listed in the directory now (or will be, once it opens)</summary>
        public bool IsListed { get { lock (listGate) return announcer != null; } }

        /// <summary>starts hosting; throws ArgumentException when options.Code is not a code</summary>
        public Host(HostOptions options)
        {
            if (options == null) throw new ArgumentNullException(nameof(options));
            Protocol.CheckApp(options.App);
            if (options.OnOffer == null) throw new ArgumentException("atyha: options.OnOffer is required");
            this.options = options;
            Code = options.Code == null ? RoomCode.Generate() : RoomCode.Parse(options.Code);
            if (Code == null) throw new ArgumentException("atyha: not a room code");
            password = options.Password ?? "";
            loop = options.Loop ?? AtyhaLoop.Default;
            if (options.Listed != null) List(options.Listed);
            var factory = options.Bus ?? Nostr.Bus();
            bus = factory(Protocol.Topic(options.App, Code), new BusHandlers
            {
                Message = OnMessage,
                Ready = () =>
                {
                    if (opened || closed) return;
                    opened = true;
                    StartListing();
                    options.OnOpen?.Invoke();
                },
                Log = (relay, what) => options.Log?.Invoke(relay + ": " + what),
            }, loop);
            sweeper = loop.SetInterval(10_000, () =>
            {
                long old = loop.NowMs - 60_000;
                var drop = new List<string>();
                foreach (var kv in attempts) if (kv.Value.At < old) drop.Add(kv.Key);
                foreach (var k in drop) attempts.Remove(k);
            });
        }

        /// <summary>
        /// Lists the room in the directory (spec 11.4): now when the room is open, else when it opens. With null it
        /// lists again what was listed before Unlist, with the changes SetListing made meanwhile. Each listing is a
        /// new directory subscription with a new key, started once the gone of the one before went out (List does not
        /// wait for it). Throws ArgumentException when the listing is out of range, and
        /// InvalidOperationException when there is nothing to list again, when the room is listed already and a
        /// listing is passed (use SetListing, or Unlist first), and after Close. Safe from any thread.
        /// </summary>
        public void List(ListingOptions listed = null)
        {
            lock (listGate)
            {
                if (closed) throw new InvalidOperationException("atyha: the room is closed");
                if (announcer != null)
                {
                    if (listed != null) throw new InvalidOperationException("atyha: the room is listed already (use SetListing, or Unlist first)");
                    return;
                }
                if (listed != null)
                {
                    Directory.CheckListing(listed.Name, listed.Players, listed.Max, listed.Pow);
                    listing = new ListingOptions
                    {
                        Name = listed.Name ?? "", Players = listed.Players, Max = listed.Max,
                        Password = listed.Password ?? (password.Length > 0), Pow = listed.Pow, DirBus = listed.DirBus,
                    };
                }
                else if (listing == null) throw new InvalidOperationException("atyha: nothing to list (pass a listing)");
                announcer = new Announcer(loop, options.App, Code, listing.DirBus ?? Nostr.DirBus(), listing.Pow,
                    listing.Password.Value, listing.Name, listing.Players, listing.Max, options.Log);
                loop.Post(StartListing);
            }
        }

        /// <summary>
        /// On the loop, whenever something the current listing waits for happened: it starts when the room is open and
        /// no gone is on its way (a lister that got the new room first would keep the old entry, spec 11.4).
        /// </summary>
        void StartListing()
        {
            Announcer a;
            lock (listGate) a = opened && leaving == 0 ? announcer : null;
            a?.Start();
        }

        /// <summary>
        /// Stops listing the room and keeps it open (spec 11.4): publishes a gone (best effort) and closes the
        /// directory subscription. Joining by code still works. Nothing happens when the room is not listed.
        /// Safe from any thread.
        /// </summary>
        public void Unlist()
        {
            lock (listGate)
            {
                if (announcer == null) return;
                var a = announcer;
                announcer = null;
                leaving++;
                loop.Post(() => a.Close(() =>
                {
                    lock (listGate) leaving--;
                    StartListing();
                }));
            }
        }

        /// <summary>
        /// Changes what the directory shows for this room: the name, the players, the max (spec 11.4; password and
        /// pow stay). Announces at once when a value changed and the room is open and listed; while it is not listed
        /// the change is kept for the next List(). Throws InvalidOperationException when the host never had a
        /// listing, ArgumentException when a value is out of range. Safe from any thread.
        /// </summary>
        public void SetListing(string name, int players, int max)
        {
            name = name ?? "";
            lock (listGate)
            {
                if (listing == null) throw new InvalidOperationException("atyha: this host has no listing (pass Listed, or call List)");
                Directory.CheckListing(name, players, max, listing.Pow);
                listing.Name = name;
                listing.Players = players;
                listing.Max = max;
                var a = announcer;
                if (a != null) loop.Post(() => a.SetState(name, players, max));
            }
        }

        /// <summary>ends the room (closes the subscription; a listed room says gone first). Safe from any thread.</summary>
        public void Close()
        {
            closed = true;
            sweeper.Cancel();
            Unlist();
            bus.Close();
        }

        public void Dispose() { Close(); }

        void OnMessage(Message m)
        {
            if (closed) return;
            if (m.T == MessageType.Hello) OnHello(m);
            else if (m.T == MessageType.Offer && m.To == id) OnOfferMessage(m);
        }

        void OnHello(Message m)
        {
            Attempt known;
            if (attempts.TryGetValue(m.Sid, out known))
            {
                if (known.Joiner == m.From) bus.Publish(known.Pake);
                return;
            }
            long now = loop.NowMs;
            hellos.RemoveAll(t => t <= now - 60_000);
            if (hellos.Count >= options.HelloBudget)
            {
                options.Log?.Invoke("hello ignored: over the budget");
                return;
            }
            hellos.Add(now);
            var sid = B64u.Decode(m.Sid);
            byte[] Yb;
            SessionKeys keys;
            if (!Protocol.HostRespond(options.App, Code, password, sid, B64u.Decode(m.Y), out Yb, out keys)) return;
            var payload = new JsonObject();
            if (options.Ice != null && options.Ice.Count > 0)
            {
                var ice = new JsonArray();
                foreach (var s in options.Ice) ice.Add(s.ToJson());
                payload["ice"] = ice;
            }
            if (options.Meta != null) payload["meta"] = options.Meta;
            var pake = new Message
            {
                T = MessageType.Pake, Sid = m.Sid, From = id, To = m.From, Y = B64u.Encode(Yb),
                C = Protocol.Seal(keys.HostToJoiner, 0, MessageType.Pake, sid, payload),
            };
            attempts[m.Sid] = new Attempt { Joiner = m.From, Keys = keys, Pake = pake, At = now };
            bus.Publish(pake);
        }

        void OnOfferMessage(Message m)
        {
            Attempt a;
            if (!attempts.TryGetValue(m.Sid, out a) || a.Joiner != m.From) return;
            if (a.Reply != null)
            {
                bus.Publish(a.Reply);
                return;
            }
            if (a.Busy) return;
            var sid = B64u.Decode(m.Sid);
            var p = Protocol.Open(a.Keys.JoinerToHost, 0, MessageType.Offer, sid, m.C);
            var sdp = p == null || p["sdp"] == null ? null : p["sdp"].AsString;
            if (sdp == null) return; // wrong password, or forged
            a.Busy = true;
            var info = new OfferInfo { Sdp = sdp, Meta = p["meta"] as JsonObject, Joiner = m.From };
            Task<OfferReply> task;
            try
            {
                task = options.OnOffer(info) ?? Task.FromResult<OfferReply>(null);
            }
            catch (Exception e)
            {
                task = Task.FromException<OfferReply>(e);
            }
            task.ContinueWith(t => loop.Post(() =>
            {
                OfferReply reply;
                if (t.Status == TaskStatus.RanToCompletion && t.Result != null) reply = t.Result;
                else
                {
                    reply = OfferReply.Reject("the host could not answer");
                    options.Log?.Invoke("OnOffer failed: " + (t.Exception != null ? t.Exception.GetBaseException().Message : "no reply"));
                }
                var msg = new Message { Sid = m.Sid, From = id, To = m.From };
                if (reply.Sdp != null)
                {
                    msg.T = MessageType.Answer;
                    msg.C = Protocol.Seal(a.Keys.HostToJoiner, 1, MessageType.Answer, sid, new JsonObject { { "sdp", reply.Sdp } });
                }
                else
                {
                    msg.T = MessageType.Reject;
                    msg.C = Protocol.Seal(a.Keys.HostToJoiner, 1, MessageType.Reject, sid, new JsonObject { { "reason", reply.RejectReason } });
                }
                a.Reply = msg;
                a.At = loop.NowMs;
                if (!closed) bus.Publish(msg);
            }), TaskContinuationOptions.ExecuteSynchronously);
        }
    }

    // ------------------------------------------------------------------ joiner

    public enum JoinErrorCode { BadCode, NoRelay, NoRoom, WrongPassword, Rejected, NoAnswer, Cancelled }

    public sealed class JoinException : Exception
    {
        public readonly JoinErrorCode Code;

        public JoinException(JoinErrorCode code, string message) : base(message) { Code = code; }

        /// <summary>the spec's name: bad_code, no_relay, no_room, wrong_password, rejected, no_answer, cancelled</summary>
        public string CodeName { get { return Name(Code); } }

        public static string Name(JoinErrorCode c)
        {
            switch (c)
            {
                case JoinErrorCode.BadCode: return "bad_code";
                case JoinErrorCode.NoRelay: return "no_relay";
                case JoinErrorCode.NoRoom: return "no_room";
                case JoinErrorCode.WrongPassword: return "wrong_password";
                case JoinErrorCode.Rejected: return "rejected";
                case JoinErrorCode.NoAnswer: return "no_answer";
                default: return "cancelled";
            }
        }
    }

    public sealed class JoinOptions
    {
        public string App;
        public string Code;
        public string Password;
        /// <summary>sent to the host with the offer (a player name, a version)</summary>
        public JsonObject Meta;
        /// <summary>makes the peer connection with the host's ICE servers (null: none sent) and returns its complete offer SDP; runs on the loop</summary>
        public Func<IList<IceServer>, JsonObject, Task<string>> MakeOffer;
        public int TimeoutMs = 25_000;
        public BusFactory Bus;
        public Action<string> Log;
        public AtyhaLoop Loop;
    }

    public sealed class Joined
    {
        public string Sdp;
        /// <summary>the host's meta, or null</summary>
        public JsonObject HostMeta;
    }

    public static class Joiner
    {
        /// <summary>
        /// Joins a room: resolves to the host's answer SDP, or fails with a JoinException.
        /// The task's continuations run asynchronously (await captures your SynchronizationContext as usual).
        /// </summary>
        public static Task<Joined> JoinAsync(JoinOptions options, CancellationToken cancellation = default)
        {
            if (options == null) throw new ArgumentNullException(nameof(options));
            Protocol.CheckApp(options.App);
            if (options.MakeOffer == null) throw new ArgumentException("atyha: options.MakeOffer is required");
            var code = RoomCode.Parse(options.Code);
            if (code == null) return Task.FromException<Joined>(new JoinException(JoinErrorCode.BadCode, "that is not a room code"));
            if (cancellation.IsCancellationRequested) return Task.FromException<Joined>(new JoinException(JoinErrorCode.Cancelled, "cancelled"));
            var attempt = new JoinAttempt(options, code, cancellation);
            return attempt.Task;
        }
    }

    sealed class JoinAttempt
    {
        readonly JoinOptions options;
        readonly AtyhaLoop loop;
        readonly TaskCompletionSource<Joined> tcs = new TaskCompletionSource<Joined>(TaskCreationOptions.RunContinuationsAsynchronously);
        readonly byte[] sidBytes = SecureRandom.Bytes(16);
        readonly string sid;
        readonly string me = B64u.Encode(SecureRandom.Bytes(16));
        readonly string password;
        readonly CPaceShare A;
        readonly Message hello;
        readonly List<LoopTimer> timers = new List<LoopTimer>();
        CancellationTokenRegistration registration;
        IBus bus;
        LoopTimer repeat;
        string host;
        SessionKeys keys;
        Message offer;
        bool badPake;
        JsonObject hostMeta;
        bool ready;
        bool finished;

        public Task<Joined> Task { get { return tcs.Task; } }

        public JoinAttempt(JoinOptions options, string code, CancellationToken cancellation)
        {
            this.options = options;
            loop = options.Loop ?? AtyhaLoop.Default;
            password = options.Password ?? "";
            sid = B64u.Encode(sidBytes);
            A = Protocol.JoinerStart(options.App, code, password, sidBytes);
            hello = new Message { T = MessageType.Hello, Sid = sid, From = me, Y = B64u.Encode(A.Y) };
            // everything else happens on the loop
            loop.Post(() => Start(code, cancellation));
        }

        void Start(string code, CancellationToken cancellation)
        {
            var factory = options.Bus ?? Nostr.Bus();
            bus = factory(Protocol.Topic(options.App, code), new BusHandlers
            {
                Ready = OnReady,
                Message = OnMessage,
                Log = (relay, what) => options.Log?.Invoke(relay + ": " + what),
            }, loop);
            timers.Add(loop.SetTimeout(10_000, () =>
            {
                if (!ready) Finish(new JoinException(JoinErrorCode.NoRelay, "no relay could be reached"), null);
            }));
            if (cancellation.CanBeCanceled)
                registration = cancellation.Register(() => loop.Post(() => Finish(new JoinException(JoinErrorCode.Cancelled, "cancelled"), null)));
        }

        void Finish(JoinException error, Joined value)
        {
            if (finished) return;
            finished = true;
            foreach (var t in timers) t.Cancel();
            if (repeat != null) repeat.Cancel();
            if (bus != null) bus.Close();
            registration.Dispose();
            if (error != null) tcs.TrySetException(error);
            else tcs.TrySetResult(value);
        }

        void Every(Message m)
        {
            if (repeat != null) repeat.Cancel();
            bus.Publish(m);
            repeat = loop.SetInterval(2_000, () => bus.Publish(m));
        }

        void OnReady()
        {
            if (ready || finished) return;
            ready = true;
            Every(hello);
            timers.Add(loop.SetTimeout(options.TimeoutMs, () =>
            {
                if (host == null)
                    Finish(badPake
                        ? new JoinException(JoinErrorCode.WrongPassword, "wrong password")
                        : new JoinException(JoinErrorCode.NoRoom, "nobody is hosting that code"), null);
            }));
        }

        void OnMessage(Message m)
        {
            if (finished || m.Sid != sid || m.To != me) return;
            if (m.T == MessageType.Pake && host == null) OnPake(m);
            else if ((m.T == MessageType.Answer || m.T == MessageType.Reject) && m.From == host && keys != null) OnReply(m);
        }

        void OnPake(Message m)
        {
            var k = Protocol.JoinerFinish(A, sidBytes, B64u.Decode(m.Y));
            var p = k == null ? null : Protocol.Open(k.HostToJoiner, 0, MessageType.Pake, sidBytes, m.C);
            if (p == null)
            {
                if (!badPake)
                {
                    badPake = true;
                    timers.Add(loop.SetTimeout(4_000, () =>
                    {
                        if (host == null) Finish(new JoinException(JoinErrorCode.WrongPassword, "wrong password"), null);
                    }));
                }
                return;
            }
            host = m.From;
            keys = k;
            if (repeat != null) repeat.Cancel();
            List<IceServer> ice = null;
            if (p["ice"] is JsonArray arr && arr.Count > 0)
            {
                ice = new List<IceServer>();
                foreach (var v in arr)
                {
                    var s = IceServer.FromJson(v);
                    if (s != null) ice.Add(s);
                }
                if (ice.Count == 0) ice = null;
            }
            hostMeta = p["meta"] as JsonObject;
            Task<string> made;
            try
            {
                made = options.MakeOffer(ice, hostMeta) ?? System.Threading.Tasks.Task.FromResult<string>(null);
            }
            catch (Exception e)
            {
                made = System.Threading.Tasks.Task.FromException<string>(e);
            }
            made.ContinueWith(t => loop.Post(() =>
            {
                if (finished) return;
                if (t.Status != TaskStatus.RanToCompletion || t.Result == null)
                {
                    var why = t.Exception != null ? t.Exception.GetBaseException().Message : "no offer";
                    Finish(new JoinException(JoinErrorCode.NoAnswer, "could not make the offer: " + why), null);
                    return;
                }
                var payload = new JsonObject { { "sdp", t.Result } };
                if (options.Meta != null) payload["meta"] = options.Meta;
                offer = new Message
                {
                    T = MessageType.Offer, Sid = sid, From = me, To = host,
                    C = Protocol.Seal(keys.JoinerToHost, 0, MessageType.Offer, sidBytes, payload),
                };
                Every(offer);
                timers.Add(loop.SetTimeout(options.TimeoutMs, () =>
                    Finish(new JoinException(JoinErrorCode.NoAnswer, "the host did not answer"), null)));
            }), TaskContinuationOptions.ExecuteSynchronously);
        }

        void OnReply(Message m)
        {
            if (offer == null) return;
            var p = Protocol.Open(keys.HostToJoiner, 1, m.T, sidBytes, m.C);
            if (p == null) return;
            if (m.T == MessageType.Answer && p["sdp"] != null && p["sdp"].AsString != null)
                Finish(null, new Joined { Sdp = p["sdp"].AsString, HostMeta = hostMeta });
            else if (m.T == MessageType.Reject)
            {
                var reason = p["reason"] != null && p["reason"].AsString != null ? p["reason"].AsString : "refused";
                Finish(new JoinException(JoinErrorCode.Rejected, reason), null);
            }
        }
    }
}
