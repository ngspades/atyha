// The Nostr transport (spec section 8): one room's topic on several public
// relays at once. Publishes atyha messages as ephemeral events signed by a
// key drawn for this bus, and hands every new message of the topic over.

using System;
using System.Collections.Generic;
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

    sealed class NostrBus : IBus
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
            public NostrBus Bus;
            public Relay Relay;
            public IWebSocket Ws;
            public void OnOpen() { Bus.loop.Post(() => Bus.OnOpen(Relay, Ws)); }
            public void OnMessage(string text) { Bus.loop.Post(() => Bus.OnText(Relay, Ws, text)); }
            public void OnClose(string reason) { Bus.loop.Post(() => Bus.OnClose(Relay, Ws, reason)); }
        }

        readonly string topic;
        readonly BusHandlers handlers;
        readonly AtyhaLoop loop;
        readonly IWebSocketFactory factory;
        readonly byte[] sk = Schnorr.NewSecretKey();
        readonly string pubkey;
        readonly string sub = Bytes.ToHex(SecureRandom.Bytes(8));
        readonly Dictionary<string, Relay> relays = new Dictionary<string, Relay>();
        readonly HashSet<string> seen = new HashSet<string>();
        readonly Queue<string> seenOrder = new Queue<string>();
        bool closed;
        bool ready;

        public NostrBus(string topic, BusHandlers handlers, AtyhaLoop loop, NostrOptions options)
        {
            this.topic = topic;
            this.handlers = handlers;
            this.loop = loop;
            factory = options.WebSockets ?? Transport.WebSockets.Default;
            pubkey = Bytes.ToHex(Schnorr.PublicKey(sk));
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

        void Log(string url, string what) { handlers.Log?.Invoke(url, what); }

        void Connect(Relay r)
        {
            if (closed) return;
            r.Wait = Math.Min(30_000, 2_000L << Math.Min(r.Attempt, 4));
            var h = new Handler { Bus = this, Relay = r };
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
                if (!ready)
                {
                    ready = true;
                    handlers.Ready?.Invoke();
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
            var pk = ev["pubkey"] == null ? null : ev["pubkey"].AsString;
            if (pk == pubkey) return; // our own, echoed back
            var message = Message.Parse(content);
            if (message != null) handlers.Message?.Invoke(message);
        }

        public void Publish(Message message)
        {
            // callers are on the loop already; post anyway so Publish is safe from anywhere
            if (closed) return;
            var content = message.ToString();
            long createdAt = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            var tags = new JsonArray { new JsonArray { "x", topic } };
            var ev = Nostr.SignEvent(sk, pubkey, createdAt, Protocol.Kind, tags, content);
            var text = JsonWriter.Write(new JsonArray { "EVENT", ev });
            loop.Post(() =>
            {
                if (closed) return;
                foreach (var r in relays.Values)
                    if (r.Ws != null && r.Ws.IsOpen) r.Ws.Send(text);
            });
        }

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
    }
}
