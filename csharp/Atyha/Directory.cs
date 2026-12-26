// The directory (spec section 11): rooms that list themselves on a public
// topic per application, so that people can see the open rooms without a code.
//   * Directory: the topic, the messages (strict parse and writers), List().
//   * Pow: NIP-13 leading zero bits, the NIP-01 event id, and the miner.
//   * Lister: what List() returns, the table of rooms and its rules (11.5).
//   * Announcer: what a listed Host runs (11.4).
// Every callback runs on the AtyhaLoop the list or the host was made with.

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Text;
using Atyha.Crypto;
using Atyha.Json;
using Atyha.Transport;

namespace Atyha
{
    /// <summary>Proof of work (NIP-13) and the event id (NIP-01) the directory uses.</summary>
    public static class Pow
    {
        /// <summary>the largest target the miner accepts (2^40 hashes is never reached; keeps a typo from hanging a host)</summary>
        public const int MaxBits = 40;

        /// <summary>the number of leading zero bits of a hex id (0 for text that is not hex)</summary>
        public static int LeadingZeroBits(string idHex)
        {
            if (idHex == null) return 0;
            int bits = 0;
            foreach (char c in idHex)
            {
                int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
                if (v < 0) return 0;
                if (v == 0) { bits += 4; continue; }
                return bits + (v < 2 ? 3 : v < 4 ? 2 : v < 8 ? 1 : 0);
            }
            return bits;
        }

        /// <summary>the number of leading zero bits of a 32-byte id</summary>
        public static int LeadingZeroBits(byte[] id)
        {
            int bits = 0;
            foreach (byte b in id)
            {
                if (b == 0) { bits += 8; continue; }
                for (int m = 0x80; m != 0 && (b & m) == 0; m >>= 1) bits++;
                return bits;
            }
            return bits;
        }

        /// <summary>the NIP-01 event id of an event, lower-case hex</summary>
        public static string EventId(string pubkey, long createdAt, int kind, JsonArray tags, string content)
        {
            return Nostr.EventId(pubkey, createdAt, kind, tags, content);
        }

        /// <summary>
        /// Mines a NIP-13 proof for the event [pubkey, createdAt, kind 21490, [["x", topic], ["nonce", n, bits]], content]:
        /// the smallest nonce n from 0 whose id has `bits` leading zero bits. Synchronous (a few hundred thousand hashes
        /// at 18 bits); the bus mines in slices instead.
        /// </summary>
        public static string Mine(string pubkey, long createdAt, string topic, string content, int bits, out long nonce)
        {
            var m = new PowMiner(pubkey, createdAt, topic, content, bits);
            var sw = Stopwatch.StartNew();
            while (!m.Search(sw, long.MaxValue)) { }
            nonce = m.Nonce;
            return m.Id;
        }
    }

    /// <summary>
    /// Searches the nonce of one event. The serialization is split around the nonce's digits once, so each try
    /// is one SHA-256 over three byte arrays. Not thread-safe: the bus drives it from its loop.
    /// </summary>
    internal sealed class PowMiner
    {
        const string Marker = "zzNONCEzz";
        readonly byte[] head, tail;
        readonly int bits;
        long counter;
        public string Id;
        public long Nonce;

        public PowMiner(string pubkey, long createdAt, string topic, string content, int bits)
        {
            this.bits = bits;
            var tags = new JsonArray { new JsonArray { "x", topic }, new JsonArray { "nonce", Marker, bits.ToString(CultureInfo.InvariantCulture) } };
            var text = JsonWriter.Write(new JsonArray { 0, pubkey, createdAt, Protocol.Kind, tags, content });
            // the marker is in the tags, before the content: its first occurrence is the nonce tag's
            int at = text.IndexOf("\"" + Marker + "\"", StringComparison.Ordinal);
            if (at < 0) throw new InvalidOperationException("atyha: the nonce marker is missing");
            head = Encoding.UTF8.GetBytes(text.Substring(0, at + 1));                 // up to the opening quote
            tail = Encoding.UTF8.GetBytes(text.Substring(at + 1 + Marker.Length));    // from the closing quote
        }

        /// <summary>tries nonces until one reaches the target or the stopwatch passes budgetMs; true when found</summary>
        public bool Search(Stopwatch sw, long budgetMs)
        {
            for (int i = 0; ; i++)
            {
                var digits = Encoding.ASCII.GetBytes(counter.ToString(CultureInfo.InvariantCulture));
                var h = Sha256.Hash(head, digits, tail);
                if (Pow.LeadingZeroBits(h) >= bits)
                {
                    Nonce = counter;
                    Id = Bytes.ToHex(h);
                    return true;
                }
                counter++;
                if ((i & 1023) == 1023 && sw.ElapsedMilliseconds >= budgetMs) return false;
            }
        }

        /// <summary>mines on the loop in slices of about 4 ms, so no frame waits long; done runs on the loop when found</summary>
        public static void Run(AtyhaLoop loop, PowMiner miner, Action done)
        {
            Action step = null;
            step = () =>
            {
                if (miner.Search(Stopwatch.StartNew(), 4)) done();
                else loop.Post(step);
            };
            loop.Post(step);
        }
    }

    /// <summary>A parsed directory message (spec 11.2): t is "room", "gone" or "ls".</summary>
    public sealed class DirMessage
    {
        public string T;
        public string Code;
        public string Name;
        public int N;
        public int Max;
        public bool Pw;
    }

    /// <summary>What a host lists about its room (HostOptions.Listed, Host.List).</summary>
    public sealed class ListingOptions
    {
        /// <summary>at most 32 code points, no control characters; "" when empty</summary>
        public string Name = "";
        /// <summary>1 to 255 (required: the default 0 is refused by CheckListing)</summary>
        public int Max;
        /// <summary>players now, 0 to Max (default 1)</summary>
        public int Players = 1;
        /// <summary>the room's pw flag; null: true when HostOptions.Password is not empty</summary>
        public bool? Password;
        /// <summary>proof of work in bits for room events, 18 by default (1 to 40)</summary>
        public int Pow = 18;
        /// <summary>the directory transport; Nostr.DirBus() when null</summary>
        public DirBusFactory DirBus;
    }

    /// <summary>Options for Directory.List.</summary>
    public sealed class ListOptions
    {
        /// <summary>the application id (required)</summary>
        public string App;
        /// <summary>the least proof of work accepted, 1 to 40 bits, 16 by default</summary>
        public int MinPow = 16;
        /// <summary>Nostr.DirBus(new NostrOptions { Relays = Relays }) when null</summary>
        public DirBusFactory Bus;
        /// <summary>the relays of the default bus; Nostr.DefaultRelays when null</summary>
        public IList<string> Relays;
        public Action<string> Log;
        /// <summary>called on the loop when the list changes (an entry added, changed, removed or expired)</summary>
        public Action OnChange;
        /// <summary>AtyhaLoop.Default when null</summary>
        public AtyhaLoop Loop;
        /// <summary>the clock: DateTimeOffset.UtcNow when null (tests inject one)</summary>
        public Func<DateTimeOffset> Clock;
    }

    /// <summary>One listed room, as the lister knows it (a hint: the room may be gone or full).</summary>
    public sealed class RoomEntry
    {
        public string Code;
        public string Name;
        public int Players;
        public int Max;
        public bool Password;
        /// <summary>leading zero bits of the room event's id</summary>
        public int Pow;
        /// <summary>when the last room event of this code arrived (lister clock)</summary>
        public DateTimeOffset Seen;
        internal string Pubkey;
    }

    public static class Directory
    {
        /// <summary>the label the directory topic is derived from (spec 11.1)</summary>
        public const string Label = "atyha/1 directory";
        /// <summary>a room's entry lives this long without a new room event (spec 11.5)</summary>
        public static readonly TimeSpan Lifetime = TimeSpan.FromSeconds(75);
        /// <summary>the most entries a lister keeps (spec 11.5)</summary>
        public const int MaxEntries = 256;
        /// <summary>the most entries one pubkey may hold (spec 11.5)</summary>
        public const int MaxPerPubkey = 4;
        /// <summary>the skew allowed on created_at (spec 2, 7.3)</summary>
        public const int SkewSeconds = 60;
        /// <summary>the most tombstones (accepted gones) a lister keeps (spec 11.5)</summary>
        public const int MaxTombstones = 256;

        /// <summary>hex(SHA-256(lv_cat("atyha/1 directory", app))), spec 11.1</summary>
        public static string TopicOf(string app)
        {
            Protocol.CheckApp(app);
            return Bytes.ToHex(Sha256.Hash(Lv.Cat(Lv.Utf8(Label), Lv.Utf8(app))));
        }

        /// <summary>{"v":1,"t":"room","code":..,"name":..,"n":..,"max":..,"pw":..} (compact, this field order)</summary>
        public static string RoomJson(string code, string name, int n, int max, bool pw)
        {
            return JsonWriter.Write(new JsonObject
            {
                { "v", 1 }, { "t", "room" }, { "code", code }, { "name", name ?? "" }, { "n", n }, { "max", max }, { "pw", pw },
            });
        }

        /// <summary>{"v":1,"t":"gone","code":..}</summary>
        public static string GoneJson(string code)
        {
            return JsonWriter.Write(new JsonObject { { "v", 1 }, { "t", "gone" }, { "code", code } });
        }

        /// <summary>{"v":1,"t":"ls"}</summary>
        public static string LsJson()
        {
            return JsonWriter.Write(new JsonObject { { "v", 1 }, { "t", "ls" } });
        }

        /// <summary>the message, or null when the text is not a valid directory message (strict: wrong types or values are refused)</summary>
        public static DirMessage ParseMessage(string text)
        {
            var o = JsonReader.Parse(text) as JsonObject;
            if (o == null) return null;
            var v = o["v"];
            if (v == null || !v.IsNumber || v.AsNumber != 1) return null;
            var t = o["t"] == null ? null : o["t"].AsString;
            switch (t)
            {
                case "ls":
                    return new DirMessage { T = t };
                case "gone":
                {
                    var code = CodeOf(o["code"]);
                    return code == null ? null : new DirMessage { T = t, Code = code };
                }
                case "room":
                {
                    var code = CodeOf(o["code"]);
                    var name = o["name"] == null ? null : o["name"].AsString;
                    if (code == null || name == null || !IsValidName(name)) return null;
                    int max = Count(o["max"], 1);
                    int n = Count(o["n"], 0);
                    if (max < 0 || n < 0 || n > max) return null;
                    var pw = o["pw"] as JsonBool;
                    if (pw == null) return null;
                    return new DirMessage { T = t, Code = code, Name = name, N = n, Max = max, Pw = pw.Value };
                }
                default:
                    return null;
            }
        }

        /// <summary>a name: at most 32 Unicode code points, no control characters, no lone surrogates</summary>
        public static bool IsValidName(string s)
        {
            if (s == null) return false;
            int points = 0;
            for (int i = 0; i < s.Length; i++)
            {
                char c = s[i];
                if (char.IsHighSurrogate(c))
                {
                    if (i + 1 >= s.Length || !char.IsLowSurrogate(s[i + 1])) return false;
                    i++;
                }
                else if (char.IsLowSurrogate(c) || char.IsControl(c)) return false;
                if (++points > 32) return false;
            }
            return true;
        }

        /// <summary>throws ArgumentException when a listing is not one (name, max, players, pow)</summary>
        public static void CheckListing(string name, int players, int max, int pow)
        {
            if (!IsValidName(name ?? "")) throw new ArgumentException("atyha: the listed name is at most 32 code points, with no control characters");
            if (max < 1 || max > 255) throw new ArgumentException("atyha: the listed max is 1 to 255");
            if (players < 0 || players > max) throw new ArgumentException("atyha: the listed players are 0 to max");
            if (pow < 1 || pow > Pow.MaxBits) throw new ArgumentException("atyha: the listed pow is 1 to " + Pow.MaxBits + " bits");
        }

        /// <summary>
        /// Lists the open rooms of an application. The directory is read until the returned Lister is disposed;
        /// Rooms is the current list.
        /// </summary>
        public static Lister List(ListOptions options)
        {
            if (options == null) throw new ArgumentNullException(nameof(options));
            Protocol.CheckApp(options.App);
            if (options.MinPow < 1 || options.MinPow > Pow.MaxBits) throw new ArgumentException("atyha: MinPow is 1 to " + Pow.MaxBits + " bits");
            return new Lister(options);
        }

        static string CodeOf(JsonValue v)
        {
            var s = v == null ? null : v.AsString;
            if (s == null || s.Length != RoomCode.Length) return null;
            foreach (char c in s) if (RoomCode.Alphabet.IndexOf(c) < 0) return null;
            return s;
        }

        /// <summary>an integer from min to 255 (as a JSON number), or -1</summary>
        static int Count(JsonValue v, int min)
        {
            if (v == null || !v.IsNumber) return -1;
            double d = v.AsNumber;
            if (d != Math.Floor(d) || d < min || d > 255) return -1;
            return (int)d;
        }
    }

    /// <summary>
    /// The lister (spec 11.5): subscribes to the directory, asks with ls, keeps one entry per code.
    /// An accepted gone leaves a tombstone for 75 s, so that older room events of the same key stay out.
    /// Rooms is safe to read from any thread; OnChange runs on the loop.
    /// </summary>
    public sealed class Lister : IDisposable
    {
        /// <summary>spec 11.5: an accepted gone, kept 75 s so that older rooms of the same key (replayed newest first) stay out</summary>
        sealed class Tombstone
        {
            public string Code;
            public string Pubkey;
            public long CreatedAt;
            public DateTimeOffset Seen;
        }

        readonly object gate = new object();
        readonly List<RoomEntry> entries = new List<RoomEntry>();
        /// <summary>keyed by code + " " + pubkey</summary>
        readonly Dictionary<string, Tombstone> tombstones = new Dictionary<string, Tombstone>(StringComparer.Ordinal);
        readonly ListOptions options;
        readonly AtyhaLoop loop;
        readonly Func<DateTimeOffset> clock;
        readonly string topic;
        readonly DirBusFactory factory;
        readonly Action<string> log;
        IDirBus bus;
        LoopTimer lsTimer, sweepTimer;
        bool started;
        volatile bool closed;

        internal Lister(ListOptions options)
        {
            this.options = options;
            topic = Directory.TopicOf(options.App);
            loop = options.Loop ?? AtyhaLoop.Default;
            clock = options.Clock ?? (() => DateTimeOffset.UtcNow);
            factory = options.Bus ?? Nostr.DirBus(new NostrOptions { Relays = options.Relays });
            log = options.Log;
            // subscribe on the loop, so that the handlers never run before the bus exists
            loop.Post(Start);
        }

        /// <summary>the rooms now (expired entries are left out); a copy, safe to keep</summary>
        public IReadOnlyList<RoomEntry> Rooms
        {
            get
            {
                lock (gate)
                {
                    Sweep(clock());
                    var list = new RoomEntry[entries.Count];
                    for (int i = 0; i < list.Length; i++)
                    {
                        var e = entries[i];
                        list[i] = new RoomEntry { Code = e.Code, Name = e.Name, Players = e.Players, Max = e.Max, Password = e.Password, Pow = e.Pow, Seen = e.Seen, Pubkey = e.Pubkey };
                    }
                    Array.Sort(list, (a, b) => string.CompareOrdinal(a.Code, b.Code)); // byte order of the ASCII codes (11.5.5)
                    return list;
                }
            }
        }

        /// <summary>stops listing: the subscription closes and the timers stop. Safe from any thread.</summary>
        public void Close()
        {
            closed = true;
            loop.Post(() =>
            {
                if (lsTimer != null) lsTimer.Cancel();
                if (sweepTimer != null) sweepTimer.Cancel();
                if (bus != null) bus.Close();
                bus = null;
            });
        }

        public void Dispose() { Close(); }

        void Start()
        {
            if (closed) return;
            bus = factory(topic, new DirHandlers
            {
                Message = OnMessage,
                Ready = OnReady,
                Log = (relay, what) => log?.Invoke(relay + ": " + what),
            }, loop);
            sweepTimer = loop.SetInterval(1000, () => { if (Sweep(clock())) Notify(); });
        }

        void OnReady()
        {
            if (started || closed) return;
            started = true;
            Ask();
            lsTimer = loop.SetInterval(20_000, Ask);
        }

        void Ask()
        {
            if (bus != null && !closed) bus.Publish(Directory.LsJson(), 0);
        }

        void OnMessage(string content, EventInfo info)
        {
            if (closed) return;
            var m = Directory.ParseMessage(content);
            if (m == null) return;
            bool changed;
            if (m.T == "room") lock (gate) changed = Room(m, info, clock());
            else if (m.T == "gone") lock (gate) changed = Gone(m, info, clock());
            else return;
            if (changed) Notify();
        }

        void Notify()
        {
            var h = options.OnChange;
            if (h != null) h();
        }

        /// <summary>the rules of 11.5 for a room event; true when the visible list changed. Called under the gate.</summary>
        bool Room(DirMessage m, EventInfo info, DateTimeOffset now)
        {
            bool changed = Sweep(now);
            if (!Accepts(info, now)) return changed;
            // the room closed after this was sent: its gone came first (a relay replays newest first), or in the same second
            if (tombstones.TryGetValue(m.Code + " " + info.Pubkey, out var dead) && info.CreatedAt <= dead.CreatedAt) return changed;
            var e = Find(m.Code);
            if (e != null)
            {
                if (e.Pubkey != info.Pubkey) return changed; // first seen wins
                changed |= e.Name != m.Name || e.Players != m.N || e.Max != m.Max || e.Password != m.Pw || e.Pow != info.Pow;
                e.Name = m.Name;
                e.Players = m.N;
                e.Max = m.Max;
                e.Password = m.Pw;
                e.Pow = info.Pow;
                e.Seen = now;
                return changed;
            }
            int mine = 0;
            foreach (var x in entries) if (x.Pubkey == info.Pubkey) mine++;
            if (mine >= Directory.MaxPerPubkey) return changed;
            if (entries.Count >= Directory.MaxEntries)
            {
                // evict the lowest pow (among equals, the smallest seen: the oldest), and only for a higher pow
                RoomEntry low = entries[0];
                foreach (var x in entries) if (x.Pow < low.Pow || (x.Pow == low.Pow && (x.Seen < low.Seen || (x.Seen == low.Seen && string.CompareOrdinal(x.Code, low.Code) < 0)))) low = x;
                if (info.Pow <= low.Pow) return changed;
                entries.Remove(low);
            }
            entries.Add(new RoomEntry
            {
                Code = m.Code, Name = m.Name, Players = m.N, Max = m.Max, Password = m.Pw,
                Pow = info.Pow, Seen = now, Pubkey = info.Pubkey,
            });
            return true;
        }

        bool Gone(DirMessage m, EventInfo info, DateTimeOffset now)
        {
            bool changed = Sweep(now);
            if (!Accepts(info, now)) return changed;
            Bury(m.Code, info.Pubkey, info.CreatedAt, now);
            var e = Find(m.Code);
            if (e != null && e.Pubkey == info.Pubkey)
            {
                entries.Remove(e);
                changed = true;
            }
            return changed;
        }

        /// <summary>records a tombstone for a gone; at most 256, the one received first (then smallest code, pubkey) goes. Under the gate.</summary>
        void Bury(string code, string pubkey, long createdAt, DateTimeOffset now)
        {
            var key = code + " " + pubkey;
            if (tombstones.TryGetValue(key, out var old))
            {
                old.CreatedAt = Math.Max(old.CreatedAt, createdAt);
                old.Seen = now;
                return;
            }
            if (tombstones.Count >= Directory.MaxTombstones)
            {
                Tombstone low = null;
                foreach (var d in tombstones.Values)
                {
                    if (low == null || d.Seen < low.Seen || (d.Seen == low.Seen && (string.CompareOrdinal(d.Code, low.Code) < 0
                        || (d.Code == low.Code && string.CompareOrdinal(d.Pubkey, low.Pubkey) < 0)))) low = d;
                }
                tombstones.Remove(low.Code + " " + low.Pubkey);
            }
            tombstones[key] = new Tombstone { Code = code, Pubkey = pubkey, CreatedAt = createdAt, Seen = now };
        }

        bool Accepts(EventInfo info, DateTimeOffset now)
        {
            if (info.Pow < options.MinPow) return false;
            return Math.Abs(info.CreatedAt - now.ToUnixTimeSeconds()) <= Directory.SkewSeconds;
        }

        RoomEntry Find(string code)
        {
            foreach (var e in entries) if (e.Code == code) return e;
            return null;
        }

        /// <summary>removes the entries whose last room is 75 s old or more (and the tombstones as old); true when an entry went. Under the gate.</summary>
        bool Sweep(DateTimeOffset now)
        {
            if (tombstones.Count > 0)
            {
                List<string> dead = null;
                foreach (var kv in tombstones) if (now - kv.Value.Seen >= Directory.Lifetime) (dead ??= new List<string>()).Add(kv.Key);
                if (dead != null) foreach (var k in dead) tombstones.Remove(k);
            }
            int before = entries.Count;
            entries.RemoveAll(e => now - e.Seen >= Directory.Lifetime);
            return entries.Count != before;
        }
    }

    /// <summary>
    /// The host side (spec 11.4): publishes the room when the room opens, every 30 s and on a change; answers an ls
    /// after 0 to 2 s, at most once per 10 s; publishes gone on close or unlist. Every method runs on the loop.
    /// </summary>
    internal sealed class Announcer
    {
        const int IntervalMs = 30_000, ReplyGapMs = 10_000, ReplyDelayMaxMs = 2_000;

        readonly AtyhaLoop loop;
        readonly string topic;
        readonly string code;
        readonly DirBusFactory factory;
        readonly int pow;
        readonly bool pw;
        readonly Action<string> log;
        string name;
        int players;
        int max;
        IDirBus bus;
        LoopTimer timer, reply;
        long lastRoomMs = -1_000_000;
        bool closed;

        public Announcer(AtyhaLoop loop, string app, string code, DirBusFactory factory, int pow, bool pw, string name, int players, int max, Action<string> log)
        {
            this.loop = loop;
            topic = Directory.TopicOf(app);
            this.code = code;
            this.factory = factory;
            this.pow = pow;
            this.pw = pw;
            this.name = name;
            this.players = players;
            this.max = max;
            this.log = log;
        }

        /// <summary>the room is open: subscribe, announce, and announce every 30 s</summary>
        public void Start()
        {
            if (closed || bus != null) return;
            bus = factory(topic, new DirHandlers
            {
                Message = OnMessage,
                Ready = () => Room(),
                Log = (relay, what) => log?.Invoke(relay + ": " + what),
            }, loop);
            timer = loop.SetInterval(IntervalMs, Room);
        }

        /// <summary>a change of the listed values: announces at once when they differ</summary>
        public void SetState(string name, int players, int max)
        {
            if (closed || (name == this.name && players == this.players && max == this.max)) return;
            this.name = name;
            this.players = players;
            this.max = max;
            Room();
        }

        /// <summary>the room closed or was unlisted: gone (best effort), then the subscription closes; done runs when the gone went out or was given up</summary>
        public void Close(Action done)
        {
            bool waits = false;
            try
            {
                if (closed) return;
                closed = true;
                if (timer != null) timer.Cancel();
                if (reply != null) reply.Cancel();
                if (bus == null) return;
                bus.Publish(Directory.GoneJson(code), pow);
                if (bus is IDirBusFlush flush)
                {
                    flush.Close(done);
                    waits = true;
                }
                else bus.Close();
            }
            finally
            {
                if (!waits) done();
            }
        }

        void Room()
        {
            if (closed || bus == null) return;
            lastRoomMs = loop.NowMs;
            bus.Publish(Directory.RoomJson(code, name, players, max, pw), pow);
        }

        void OnMessage(string content, EventInfo info)
        {
            if (closed) return;
            var m = Directory.ParseMessage(content);
            if (m != null && m.T == "ls") ScheduleReply();
        }

        void ScheduleReply()
        {
            if (reply != null || closed) return;
            if (loop.NowMs - lastRoomMs < ReplyGapMs) return; // a room went out a moment ago: it counts
            var b = SecureRandom.Bytes(2);
            int delay = (b[0] << 8 | b[1]) % (ReplyDelayMaxMs + 1);
            reply = loop.SetTimeout(delay, () =>
            {
                reply = null;
                if (!closed && loop.NowMs - lastRoomMs >= ReplyGapMs) Room();
            });
        }
    }
}
