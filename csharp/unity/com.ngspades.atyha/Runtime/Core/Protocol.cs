// atyha v1 (spec/atyha-v1.md): the topic, CPace inputs, keys, sealing and
// the message format. Pure functions; no I/O.

using System;
using System.Text;
using Atyha.Crypto;
using Atyha.Json;

namespace Atyha
{
    /// <summary>The two session keys (spec section 5).</summary>
    public sealed class SessionKeys
    {
        /// <summary>host to joiner</summary>
        public readonly byte[] HostToJoiner;
        /// <summary>joiner to host</summary>
        public readonly byte[] JoinerToHost;

        public SessionKeys(byte[] hj, byte[] jh) { HostToJoiner = hj; JoinerToHost = jh; }
    }

    public static class Protocol
    {
        public const string Label = "atyha/1";
        public const int Kind = 21490;

        static readonly UTF8Encoding StrictUtf8 = new UTF8Encoding(false, true);

        /// <summary>throws ArgumentException unless app is 1 to 64 UTF-8 bytes (spec section 2)</summary>
        public static void CheckApp(string app)
        {
            int n = app == null ? 0 : Encoding.UTF8.GetByteCount(app);
            if (n < 1 || n > 64) throw new ArgumentException("atyha: the application id must be 1 to 64 UTF-8 bytes");
        }

        public static string Topic(string app, string code)
        {
            return Bytes.ToHex(Sha256.Hash(Lv.Cat(Lv.Utf8("atyha/1 topic"), Lv.Utf8(app), Lv.Utf8(code))));
        }

        public static byte[] Prs(string code, string password)
        {
            return Lv.Cat(Lv.Utf8(code), Lv.Utf8(password ?? ""));
        }

        public static byte[] Ci(string app) { return Lv.Cat(Lv.Utf8(Label), Lv.Utf8(app)); }

        public static SessionKeys Keys(byte[] isk, byte[] sid)
        {
            return new SessionKeys(
                Hkdf.DeriveKey(isk, sid, Lv.Utf8("atyha/1 host to joiner"), 32),
                Hkdf.DeriveKey(isk, sid, Lv.Utf8("atyha/1 joiner to host"), 32));
        }

        static byte[] Nonce(int n)
        {
            var out_ = new byte[12];
            out_[11] = (byte)n;
            return out_;
        }

        static byte[] Aad(string t, byte[] sid) { return Lv.Cat(Lv.Utf8(Label), Lv.Utf8(t), sid); }

        /// <summary>c = b64u(ChaCha20-Poly1305(key, number n, aad(t, sid), payload JSON))</summary>
        public static string Seal(byte[] key, int n, string t, byte[] sid, JsonObject payload)
        {
            return SealText(key, n, t, sid, JsonWriter.Write(payload));
        }

        public static string SealText(byte[] key, int n, string t, byte[] sid, string plaintext)
        {
            return B64u.Encode(ChaCha20Poly1305.Seal(key, Nonce(n), Aad(t, sid), Encoding.UTF8.GetBytes(plaintext)));
        }

        /// <summary>the payload object, or null when it does not open or is not a JSON object</summary>
        public static JsonObject Open(byte[] key, int n, string t, byte[] sid, string c)
        {
            var bytes = B64u.Decode(c);
            if (bytes == null || bytes.Length < 16) return null;
            var plain = ChaCha20Poly1305.Open(key, Nonce(n), Aad(t, sid), bytes);
            if (plain == null) return null;
            string text;
            try { text = StrictUtf8.GetString(plain); }
            catch (ArgumentException) { return null; }
            return JsonReader.Parse(text) as JsonObject;
        }

        // ---- the two CPace sides

        public static CPaceShare JoinerStart(string app, string code, string password, byte[] sid, byte[] ya = null)
        {
            return CPace.Share(Prs(code, password), Ci(app), sid, ya);
        }

        /// <summary>host: its share Yb and the keys for a hello's Ya; false when Ya is no point</summary>
        public static bool HostRespond(string app, string code, string password, byte[] sid, byte[] Ya,
            out byte[] Yb, out SessionKeys keys, byte[] yb = null)
        {
            var B = CPace.Share(Prs(code, password), Ci(app), sid, yb);
            Yb = B.Y;
            keys = null;
            var K = CPace.ScalarMultVfy(B.y, Ya);
            if (K == null) return false;
            keys = Keys(CPace.Isk(sid, K, Ya, new byte[0], B.Y, new byte[0]), sid);
            return true;
        }

        /// <summary>joiner: the keys once Yb arrived; null when Yb is no point</summary>
        public static SessionKeys JoinerFinish(CPaceShare A, byte[] sid, byte[] Yb)
        {
            var K = CPace.ScalarMultVfy(A.y, Yb);
            if (K == null) return null;
            return Keys(CPace.Isk(sid, K, A.Y, new byte[0], Yb, new byte[0]), sid);
        }
    }

    /// <summary>base64url without padding (RFC 4648 section 5); the decoder refuses padding, other characters and non-canonical trailing bits.</summary>
    public static class B64u
    {
        const string Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

        public static string Encode(byte[] bytes)
        {
            var sb = new StringBuilder((bytes.Length * 4 + 2) / 3);
            int i = 0;
            for (; i + 3 <= bytes.Length; i += 3)
            {
                int v = bytes[i] << 16 | bytes[i + 1] << 8 | bytes[i + 2];
                sb.Append(Alphabet[v >> 18]).Append(Alphabet[(v >> 12) & 63]).Append(Alphabet[(v >> 6) & 63]).Append(Alphabet[v & 63]);
            }
            int rest = bytes.Length - i;
            if (rest == 1)
            {
                int v = bytes[i] << 16;
                sb.Append(Alphabet[v >> 18]).Append(Alphabet[(v >> 12) & 63]);
            }
            else if (rest == 2)
            {
                int v = bytes[i] << 16 | bytes[i + 1] << 8;
                sb.Append(Alphabet[v >> 18]).Append(Alphabet[(v >> 12) & 63]).Append(Alphabet[(v >> 6) & 63]);
            }
            return sb.ToString();
        }

        /// <summary>the bytes, or null when the text is not canonical unpadded base64url</summary>
        public static byte[] Decode(string s)
        {
            if (s == null || s.Length % 4 == 1) return null;
            var out_ = new byte[s.Length * 3 / 4];
            int acc = 0, bits = 0, at = 0;
            foreach (char c in s)
            {
                int v = c < 128 ? Alphabet.IndexOf(c) : -1;
                if (v < 0) return null;
                acc = (acc << 6) | v;
                bits += 6;
                if (bits >= 8)
                {
                    bits -= 8;
                    out_[at++] = (byte)(acc >> bits);
                    acc &= (1 << bits) - 1;
                }
            }
            if (acc != 0) return null; // the trailing bits must be zero
            return out_;
        }
    }

    public static class MessageType
    {
        public const string Hello = "hello", Pake = "pake", Offer = "offer", Answer = "answer", Reject = "reject";
    }

    /// <summary>An atyha message (spec section 6), as it travels in a Nostr event's content.</summary>
    public sealed class Message
    {
        public string T, Sid, From, To, Y, C;

        public JsonObject ToJson()
        {
            var o = new JsonObject { { "v", 1 }, { "t", T }, { "sid", Sid }, { "from", From } };
            if (To != null) o["to"] = To;
            if (Y != null) o["Y"] = Y;
            if (C != null) o["c"] = C;
            return o;
        }

        public override string ToString() { return JsonWriter.Write(ToJson()); }

        static bool Id16(JsonValue v)
        {
            var s = v == null ? null : v.AsString;
            var b = s == null ? null : B64u.Decode(s);
            return b != null && b.Length == 16;
        }

        /// <summary>a received message, checked field by field; null when it is not one</summary>
        public static Message Parse(string text)
        {
            var m = JsonReader.Parse(text) as JsonObject;
            if (m == null) return null;
            var v = m["v"];
            if (v == null || !v.IsNumber || v.AsNumber != 1) return null;
            var t = m["t"] == null ? null : m["t"].AsString;
            if (t != MessageType.Hello && t != MessageType.Pake && t != MessageType.Offer && t != MessageType.Answer && t != MessageType.Reject) return null;
            if (!Id16(m["sid"]) || !Id16(m["from"])) return null;
            if (t != MessageType.Hello && !Id16(m["to"])) return null;
            if (t == MessageType.Hello || t == MessageType.Pake)
            {
                var y = m["Y"] == null ? null : m["Y"].AsString;
                var yb = y == null ? null : B64u.Decode(y);
                if (yb == null || yb.Length != 32) return null;
            }
            if (t != MessageType.Hello)
            {
                var c = m["c"] == null ? null : m["c"].AsString;
                if (c == null || B64u.Decode(c) == null) return null;
            }
            var to = m["to"];
            var Y = m["Y"];
            var C = m["c"];
            // like the reference: an optional field of the wrong type in a message that does not need it is dropped
            return new Message
            {
                T = t,
                Sid = m["sid"].AsString,
                From = m["from"].AsString,
                To = to == null ? null : to.AsString,
                Y = Y == null ? null : Y.AsString,
                C = C == null ? null : C.AsString,
            };
        }
    }
}
