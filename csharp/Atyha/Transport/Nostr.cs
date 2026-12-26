// The Nostr transport (spec sections 8 and 11): a topic on several public
// relays at once. The room bus publishes atyha messages as ephemeral events
// signed by a key drawn for the bus; the directory bus publishes raw content
// with a proof of work (NIP-13). Both share one relay core.

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Text;
using Atyha.Crypto;
using Atyha.Json;

namespace Atyha.Transport
{
    public sealed class NostrOptions
    {
        /// <summary>relay URLs; DefaultRelays when null</summary>
        public IList<string> Relays;
        /// <summary>WebSockets.Default when null</summary>
        public IWebSocketFactory WebSockets;
    }

    public static class Nostr
    {
        public static readonly string[] DefaultRelays =
        {
            "wss://nos.lol",
            "wss://relay.primal.net",
            "wss://relay.nostr.net",
            "wss://relay.snort.social",
            "wss://nostr.mom",
            "wss://nostr.overmind.lol",
            "wss://bucket.coracle.social",
        };

        public static BusFactory Bus(NostrOptions options = null)
        {
            options = options ?? new NostrOptions();
            return (topic, handlers, loop) => new NostrBus(topic, handlers, loop, options);
        }

        /// <summary>the directory bus (spec section 11), over the same relays</summary>
        public static DirBusFactory DirBus(NostrOptions options = null)
        {
            options = options ?? new NostrOptions();
            return (topic, handlers, loop) => new NostrDirBus(topic, handlers, loop, options);
        }

        /// <summary>the NIP-01 event id: sha256 of [0,pubkey,created_at,kind,tags,content]</summary>
        public static string EventId(string pubkey, long createdAt, int kind, JsonArray tags, string content)
        {
            var arr = new JsonArray { 0, pubkey, createdAt, kind, tags, content };
            return Bytes.ToHex(Sha256.Hash(Encoding.UTF8.GetBytes(JsonWriter.Write(arr))));
        }

        /// <summary>a signed event (NIP-01) as a JSON object</summary>
        public static JsonObject SignEvent(byte[] secretKey, string pubkey, long createdAt, int kind, JsonArray tags, string content)
        {
            var id = EventId(pubkey, createdAt, kind, tags, content);
            var sig = Bytes.ToHex(Schnorr.Sign(secretKey, Bytes.FromHex(id)));
            return new JsonObject
            {
                { "id", id }, { "pubkey", pubkey }, { "created_at", createdAt }, { "kind", kind },
                { "tags", tags }, { "content", content }, { "sig", sig },
            };
        }
    }

    /// <summary>
    /// The relay side shared by both buses: connections with backoff, the REQ for one topic, EOSE, OK and CLOSED
    /// handling, and the filter of events (kind, topic tag, skew, duplicates). Everything runs on the loop.
    /// </summary>
    sealed class NostrCore
    {
        const int SkewS = 60;

        sealed class Relay
        {
            public string Url;
            public IWebSocket Ws;
            public int Attempt;
            public bool Retired;
            public long Wait;
        }

        sealed class Handler : IWebSocketHandler
        {
            public NostrCore Core;
            public Relay Relay;
            public IWebSocket Ws;
            public void OnOpen() { Core.loop.Post(() => Core.OnOpen(Relay, Ws)); }
            public void OnMessage(string text) { Core.loop.Post(() => Core.OnText(Relay, Ws, text)); }
            public void OnClose(string reason) { Core.loop.Post(() => Core.OnClose(Relay, Ws, reason)); }
        }

        readonly string topic;
        readonly AtyhaLoop loop;
        readonly IWebSocketFactory factory;
        readonly Action ready;
        readonly Action<JsonObject> onEvent;
        readonly Action<string, string> log;
        readonly byte[] sk = Schnorr.NewSecretKey();
        readonly string sub = Bytes.ToHex(SecureRandom.Bytes(8));
        readonly Dictionary<string, Relay> relays = new Dictionary<string, Relay>();
        readonly HashSet<string> seen = new HashSet<string>();
        readonly Queue<string> seenOrder = new Queue<string>();
        bool closed;
        bool isReady;

        /// <summary>this bus's author key (x-only, lower-case hex)</summary>
        public readonly string Pubkey;

        /// <param name="onEvent">a new event of the topic (kind, topic tag, skew and duplicates already checked), on the loop</param>
        public NostrCore(string topic, AtyhaLoop loop, NostrOptions options, Action ready, Action<JsonObject> onEvent, Action<string, string> log)
        {
            this.topic = topic;
            this.loop = loop;
            this.ready = ready;
            this.onEvent = onEvent;
            this.log = log;
            factory = options.WebSockets ?? Transport.WebSockets.Default;
            Pubkey = Bytes.ToHex(Schnorr.PublicKey(sk));
            var urls = options.Relays ?? Nostr.DefaultRelays;
            // connect from the loop, so that every socket event is ordered after this
            loop.Post(() =>
            {
                foreach (var url in urls)
                {
                    if (relays.ContainsKey(url)) continue;
                    var r = new Relay { Url = url };
                    relays[url] = r;
                    Connect(r);
                }
            });
        }

        /// <summary>signs an event of this bus (any thread)</summary>
        public JsonObject Sign(long createdAt, JsonArray tags, string content)
        {
            return Nostr.SignEvent(sk, Pubkey, createdAt, Protocol.Kind, tags, content);
        }

        /// <summary>publishes a signed event to every connected relay (any thread; dropped once closed)</summary>
        public void Send(JsonObject ev)
        {
            var text = JsonWriter.Write(new JsonArray { "EVENT", ev });
            loop.Post(() =>
            {
                if (closed) return;
                foreach (var r in relays.Values)
                    if (r.Ws != null && r.Ws.IsOpen) r.Ws.Send(text);
            });
        }

        /// <summary>closes the subscription and the sockets (any thread)</summary>
        public void Close()
        {
            loop.Post(() =>
            {
                if (closed) return;
                closed = true;
                var close = JsonWriter.Write(new JsonArray { "CLOSE", sub });
                foreach (var r in relays.Values)
                {
                    var ws = r.Ws;
                    r.Ws = null;
                    if (ws == null) continue;
                    try
                    {
                        if (ws.IsOpen) ws.Send(close);
                        ws.Close();
                    }
                    catch (Exception) { }
                }
            });
        }

        void Log(string url, string what) { log?.Invoke(url, what); }

        void Connect(Relay r)
        {
            if (closed) return;
            r.Wait = Math.Min(30_000, 2_000L << Math.Min(r.Attempt, 4));
            var h = new Handler { Core = this, Relay = r };
            try
            {
                h.Ws = factory.Connect(r.Url, h);
                r.Ws = h.Ws;
            }
            catch (Exception e)
            {
                Log(r.Url, "cannot connect: " + e.Message);
            }
        }

        void OnOpen(Relay r, IWebSocket ws)
        {
            if (closed || r.Ws != ws) { ws.Close(); return; }
            r.Attempt = 0;
            long since = DateTimeOffset.UtcNow.ToUnixTimeSeconds() - SkewS;
            var filter = new JsonObject { { "kinds", new JsonArray { Protocol.Kind } }, { "#x", new JsonArray { topic } }, { "since", since } };
            ws.Send(JsonWriter.Write(new JsonArray { "REQ", sub, filter }));
        }

        static bool Starts(string why, params string[] prefixes)
        {
            foreach (var p in prefixes) if (why.StartsWith(p, StringComparison.Ordinal)) return true;
            return false;
        }

        void OnText(Relay r, IWebSocket ws, string text)
        {
            if (closed || r.Ws != ws) return;
            var m = JsonReader.Parse(text) as JsonArray;
            if (m == null || m.Count == 0) return;
            string kind = m[0].AsString;
            string a1 = m.Count > 1 ? m[1].AsString : null;
            if (kind == "EOSE" && a1 == sub)
            {
                Log(r.Url, "subscribed");
                if (!isReady)
                {
                    isReady = true;
                    ready?.Invoke();
                }
            }
            else if (kind == "EVENT" && a1 == sub && m.Count > 2)
            {
                OnEvent(m[2] as JsonObject);
            }
            else if (kind == "OK" && m.Count > 2 && m[2].Kind == JsonKind.Bool && !((JsonBool)m[2]).Value)
            {
                string why = m.Count > 3 && m[3].AsString != null ? m[3].AsString : "";
                Log(r.Url, "refused: " + why);
                if (Starts(why, "blocked:", "restricted:", "auth-required:", "pow:"))
                {
                    r.Retired = true;
                    ws.Close();
                }
                if (Starts(why, "rate-limited:"))
                {
                    r.Wait = 60_000;
                    ws.Close();
                }
            }
            else if (kind == "CLOSED" && a1 == sub)
            {
                string why = m.Count > 2 && m[2].AsString != null ? m[2].AsString : "";
                Log(r.Url, "subscription closed: " + why);
                if (Starts(why, "blocked:", "restricted:", "auth-required:", "pow:")) r.Retired = true;
                if (Starts(why, "rate-limited:")) r.Wait = 60_000;
                ws.Close();
            }
        }

        void OnClose(Relay r, IWebSocket ws, string reason)
        {
            if (r.Ws != ws) return;
            r.Ws = null;
            if (closed) return;
            Log(r.Url, "closed (" + reason + ")" + (r.Retired ? ", dropped" : ", again in " + r.Wait / 1000 + " s"));
            if (r.Retired) return;
            r.Attempt++;
            loop.SetTimeout(r.Wait, () => { if (!closed && r.Ws == null) Connect(r); });
        }

        void OnEvent(JsonObject ev)
        {
            if (ev == null) return;
            string id = ev["id"] == null ? null : ev["id"].AsString;
            string content = ev["content"] == null ? null : ev["content"].AsString;
            if (id == null || content == null) return;
            var kind = ev["kind"];
            if (kind == null || !kind.IsNumber || kind.AsNumber != Protocol.Kind || seen.Contains(id)) return;
            var tags = ev["tags"] as JsonArray;
            if (tags == null) return;
            bool tagged = false;
            foreach (var t in tags)
            {
                var ta = t as JsonArray;
                if (ta != null && ta.Count >= 2 && ta[0].AsString == "x" && ta[1].AsString == topic) { tagged = true; break; }
            }
            if (!tagged) return;
            var createdAt = ev["created_at"];
            double now = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() / 1000.0;
            if (createdAt == null || !createdAt.IsNumber || Math.Abs(createdAt.AsNumber - now) > SkewS) return;
            seen.Add(id);
            seenOrder.Enqueue(id);
            if (seenOrder.Count > 4096) while (seenOrder.Count > 1024) seen.Remove(seenOrder.Dequeue());
            onEvent(ev);
        }
    }

    sealed class NostrBus : IBus
    {
        readonly string topic;
        readonly BusHandlers handlers;
        readonly NostrCore core;

        public NostrBus(string topic, BusHandlers handlers, AtyhaLoop loop, NostrOptions options)
        {
            this.topic = topic;
            this.handlers = handlers;
            core = new NostrCore(topic, loop, options, () => handlers.Ready?.Invoke(), OnEvent,
                (url, what) => handlers.Log?.Invoke(url, what));
        }

        void OnEvent(JsonObject ev)
        {
            var pk = ev["pubkey"] == null ? null : ev["pubkey"].AsString;
            if (pk == core.Pubkey) return; // our own, echoed back
            var content = ev["content"].AsString;
            var message = Message.Parse(content);
            if (message != null) handlers.Message?.Invoke(message);
        }

        public void Publish(Message message)
        {
            // safe from any thread: Sign is pure, Send posts
            var tags = new JsonArray { new JsonArray { "x", topic } };
            core.Send(core.Sign(DateTimeOffset.UtcNow.ToUnixTimeSeconds(), tags, message.ToString()));
        }

        public void Close() { core.Close(); }
    }

    /// <summary>The directory bus (spec section 11): PoW on room and gone, none on ls; receives verified events only.</summary>
    sealed class NostrDirBus : IDirBusFlush
    {
        readonly string topic;
        readonly AtyhaLoop loop;
        readonly DirHandlers handlers;
        readonly NostrCore core;
        readonly List<Action> waiting = new List<Action>(); // told when the last events went out
        int pending;
        bool closing;
        bool ended;

        public NostrDirBus(string topic, DirHandlers handlers, AtyhaLoop loop, NostrOptions options)
        {
            this.topic = topic;
            this.loop = loop;
            this.handlers = handlers;
            core = new NostrCore(topic, loop, options, () => handlers.Ready?.Invoke(), OnEvent,
                (url, what) => handlers.Log?.Invoke(url, what));
        }

        public void Publish(string content, int powTarget)
        {
            long createdAt = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            loop.Post(() =>
            {
                if (closing) return;
                if (powTarget <= 0)
                {
                    Send(content, createdAt, 0, null);
                    return;
                }
                pending++;
                var miner = new PowMiner(core.Pubkey, createdAt, topic, content, powTarget);
                PowMiner.Run(loop, miner, () =>
                {
                    Send(content, createdAt, powTarget, miner);
                    pending--;
                    if (closing && pending == 0) End();
                });
            });
        }

        void Send(string content, long createdAt, int powTarget, PowMiner miner)
        {
            var tags = new JsonArray { new JsonArray { "x", topic } };
            if (miner != null) tags.Add(new JsonArray { "nonce", miner.Nonce.ToString(CultureInfo.InvariantCulture), powTarget.ToString(CultureInfo.InvariantCulture) });
            var ev = core.Sign(createdAt, tags, content);
            if (miner != null && ev["id"].AsString != miner.Id) return; // cannot happen: same serialization
            core.Send(ev);
        }

        public void Close() { Close(null); }

        public void Close(Action closed)
        {
            loop.Post(() =>
            {
                if (closed != null)
                {
                    if (ended) loop.Post(closed);
                    else waiting.Add(closed);
                }
                if (closing) return;
                closing = true;
                // what is being mined is still published; the sockets close after it (or after 5 s at most)
                if (pending == 0) End();
                else loop.SetTimeout(5_000, End);
            });
        }

        void End()
        {
            if (ended) return;
            ended = true;
            core.Close();
            foreach (var a in waiting) loop.Post(a); // posted: after the last Send and the Close, which are posted too
            waiting.Clear();
        }

        void OnEvent(JsonObject ev)
        {
            if (closing) return;
            var pk = Str(ev, "pubkey");
            if (pk == core.Pubkey) return; // our own, echoed back
            var id = Str(ev, "id");
            var sig = Str(ev, "sig");
            var content = Str(ev, "content");
            var tags = ev["tags"] as JsonArray;
            var created = ev["created_at"] as JsonNumber;
            if (pk == null || id == null || sig == null || content == null || tags == null || created == null) return;
            if (!IsHex(pk, 64) || !IsHex(id, 64) || !IsHex(sig, 128)) return;
            var createdAt = (long)created.Value;
            // the id must be the NIP-01 id of the event, and the signature must be the author's
            if (Nostr.EventId(pk, createdAt, Protocol.Kind, tags, content) != id) return;
            if (!Schnorr.Verify(Bytes.FromHex(pk), Bytes.FromHex(id), Bytes.FromHex(sig))) return;
            handlers.Message?.Invoke(content, new EventInfo { Id = id, Pubkey = pk, CreatedAt = createdAt, Pow = Pow.LeadingZeroBits(id) });
        }

        static string Str(JsonObject o, string key)
        {
            var v = o[key] as JsonString;
            return v == null ? null : v.Value;
        }

        static bool IsHex(string s, int len)
        {
            if (s == null || s.Length != len) return false;
            foreach (char c in s)
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
            return true;
        }
    }
}
