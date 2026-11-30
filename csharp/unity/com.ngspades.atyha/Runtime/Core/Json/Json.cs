// A small JSON model, reader and writer: no reflection, so it is safe under
// IL2CPP stripping and on every Unity target. The writer produces what
// JavaScript's JSON.stringify produces (compact, same string escaping), which
// is also the escaping NIP-01 asks for when computing an event id.

using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

namespace Atyha.Json
{
    public enum JsonKind { Null, Bool, Number, String, Array, Object }

    public abstract class JsonValue
    {
        public abstract JsonKind Kind { get; }

        public static readonly JsonValue Null = new JsonNull();
        public static readonly JsonValue True = new JsonBool(true);
        public static readonly JsonValue False = new JsonBool(false);

        public static implicit operator JsonValue(string s) { return s == null ? Null : new JsonString(s); }
        public static implicit operator JsonValue(double d) { return new JsonNumber(d); }
        public static implicit operator JsonValue(int i) { return new JsonNumber(i); }
        public static implicit operator JsonValue(long l) { return new JsonNumber(l); }
        public static implicit operator JsonValue(bool b) { return b ? True : False; }

        /// <summary>the string, or null when this is not a string</summary>
        public string AsString { get { var s = this as JsonString; return s == null ? null : s.Value; } }
        public JsonObject AsObject { get { return this as JsonObject; } }
        public JsonArray AsArray { get { return this as JsonArray; } }
        public bool IsNumber { get { return Kind == JsonKind.Number; } }
        public double AsNumber { get { var n = this as JsonNumber; return n == null ? double.NaN : n.Value; } }

        public override string ToString() { return JsonWriter.Write(this); }

        public static JsonValue Parse(string text) { return JsonReader.Parse(text); }
    }

    public sealed class JsonNull : JsonValue
    {
        internal JsonNull() { }
        public override JsonKind Kind { get { return JsonKind.Null; } }
    }

    public sealed class JsonBool : JsonValue
    {
        public readonly bool Value;
        internal JsonBool(bool v) { Value = v; }
        public override JsonKind Kind { get { return JsonKind.Bool; } }
    }

    public sealed class JsonNumber : JsonValue
    {
        public readonly double Value;
        public JsonNumber(double v) { Value = v; }
        public override JsonKind Kind { get { return JsonKind.Number; } }
    }

    public sealed class JsonString : JsonValue
    {
        public readonly string Value;
        public JsonString(string v) { Value = v ?? throw new ArgumentNullException(nameof(v)); }
        public override JsonKind Kind { get { return JsonKind.String; } }
    }

    public sealed class JsonArray : JsonValue, IEnumerable<JsonValue>
    {
        readonly List<JsonValue> items = new List<JsonValue>();
        public override JsonKind Kind { get { return JsonKind.Array; } }
        public int Count { get { return items.Count; } }
        public JsonValue this[int i] { get { return items[i]; } set { items[i] = value ?? Null; } }
        public void Add(JsonValue v) { items.Add(v ?? Null); }
        public IEnumerator<JsonValue> GetEnumerator() { return items.GetEnumerator(); }
        IEnumerator IEnumerable.GetEnumerator() { return items.GetEnumerator(); }
    }

    /// <summary>A JSON object; keys keep the order they were first set in.</summary>
    public sealed class JsonObject : JsonValue, IEnumerable<KeyValuePair<string, JsonValue>>
    {
        readonly List<string> order = new List<string>();
        readonly Dictionary<string, JsonValue> map = new Dictionary<string, JsonValue>(StringComparer.Ordinal);
        public override JsonKind Kind { get { return JsonKind.Object; } }
        public int Count { get { return order.Count; } }

        /// <summary>the member, or null when absent (a JSON null is JsonValue.Null)</summary>
        public JsonValue this[string key]
        {
            get { JsonValue v; return map.TryGetValue(key, out v) ? v : null; }
            set
            {
                if (value == null) { Remove(key); return; }
                if (!map.ContainsKey(key)) order.Add(key);
                map[key] = value;
            }
        }

        public void Add(string key, JsonValue value) { this[key] = value ?? Null; }
        public bool ContainsKey(string key) { return map.ContainsKey(key); }
        public bool Remove(string key) { if (!map.Remove(key)) return false; order.Remove(key); return true; }
        public IEnumerable<string> Keys { get { return order; } }

        public IEnumerator<KeyValuePair<string, JsonValue>> GetEnumerator()
        {
            foreach (var k in order) yield return new KeyValuePair<string, JsonValue>(k, map[k]);
        }

        IEnumerator IEnumerable.GetEnumerator() { return GetEnumerator(); }

        public new static JsonObject Parse(string text) { return JsonReader.Parse(text) as JsonObject; }
    }

    public static class JsonWriter
    {
        public static string Write(JsonValue v)
        {
            var sb = new StringBuilder();
            Write(sb, v);
            return sb.ToString();
        }

        public static void Write(StringBuilder sb, JsonValue v)
        {
            switch (v == null ? JsonKind.Null : v.Kind)
            {
                case JsonKind.Null: sb.Append("null"); break;
                case JsonKind.Bool: sb.Append(((JsonBool)v).Value ? "true" : "false"); break;
                case JsonKind.Number: WriteNumber(sb, ((JsonNumber)v).Value); break;
                case JsonKind.String: WriteString(sb, ((JsonString)v).Value); break;
                case JsonKind.Array:
                    sb.Append('[');
                    bool first = true;
                    foreach (var item in (JsonArray)v)
                    {
                        if (!first) sb.Append(',');
                        first = false;
                        Write(sb, item);
                    }
                    sb.Append(']');
                    break;
                case JsonKind.Object:
                    sb.Append('{');
                    bool firstMember = true;
                    foreach (var kv in (JsonObject)v)
                    {
                        if (!firstMember) sb.Append(',');
                        firstMember = false;
                        WriteString(sb, kv.Key);
                        sb.Append(':');
                        Write(sb, kv.Value);
                    }
                    sb.Append('}');
                    break;
            }
        }

        public static void WriteNumber(StringBuilder sb, double d)
        {
            if (double.IsNaN(d) || double.IsInfinity(d)) { sb.Append("null"); return; }
            if (d == Math.Floor(d) && Math.Abs(d) < 9007199254740992.0)
            {
                sb.Append(((long)d).ToString(CultureInfo.InvariantCulture));
                return;
            }
            // JavaScript style exponent: 1e-7, 1.5e+300
            string r = d.ToString("R", CultureInfo.InvariantCulture);
            int e = r.IndexOf('E');
            if (e < 0) { sb.Append(r); return; }
            string mant = r.Substring(0, e), exp = r.Substring(e + 1);
            bool neg = exp.StartsWith("-");
            exp = exp.TrimStart('+', '-').TrimStart('0');
            if (exp.Length == 0) exp = "0";
            sb.Append(mant).Append('e').Append(neg ? '-' : '+').Append(exp);
        }

        /// <summary>JSON.stringify's string escaping; NIP-01's for well-formed strings</summary>
        public static void WriteString(StringBuilder sb, string s)
        {
            const string hex = "0123456789abcdef";
            sb.Append('"');
            for (int i = 0; i < s.Length; i++)
            {
                char c = s[i];
                switch (c)
                {
                    case '"': sb.Append("\\\""); break;
                    case '\\': sb.Append("\\\\"); break;
                    case '\b': sb.Append("\\b"); break;
                    case '\f': sb.Append("\\f"); break;
                    case '\n': sb.Append("\\n"); break;
                    case '\r': sb.Append("\\r"); break;
                    case '\t': sb.Append("\\t"); break;
                    default:
                        bool lone = false;
                        if (char.IsHighSurrogate(c)) lone = i + 1 >= s.Length || !char.IsLowSurrogate(s[i + 1]);
                        else if (char.IsLowSurrogate(c)) lone = i == 0 || !char.IsHighSurrogate(s[i - 1]);
                        if (c < 0x20 || lone)
                        {
                            sb.Append("\\u");
                            sb.Append(hex[c >> 12]).Append(hex[(c >> 8) & 15]).Append(hex[(c >> 4) & 15]).Append(hex[c & 15]);
                        }
                        else sb.Append(c);
                        break;
                }
            }
            sb.Append('"');
        }
    }

    /// <summary>A strict RFC 8259 reader. Parse returns null when the text is not JSON.</summary>
    public sealed class JsonReader
    {
        const int MaxDepth = 64;
        readonly string s;
        int i;

        JsonReader(string text) { s = text; }

        public static JsonValue Parse(string text)
        {
            if (text == null) return null;
            var r = new JsonReader(text);
            try
            {
                r.Ws();
                var v = r.Value(0);
                r.Ws();
                return r.i == r.s.Length ? v : null;
            }
            catch (FormatException)
            {
                return null;
            }
        }

        static FormatException Bad() { return new FormatException("not JSON"); }

        void Ws()
        {
            while (i < s.Length && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
        }

        char Peek() { if (i >= s.Length) throw Bad(); return s[i]; }

        void Expect(string word)
        {
            if (string.CompareOrdinal(s, i, word, 0, word.Length) != 0) throw Bad();
            i += word.Length;
        }

        JsonValue Value(int depth)
        {
            if (depth > MaxDepth) throw Bad();
            char c = Peek();
            switch (c)
            {
                case '{': return Object(depth);
                case '[': return Array(depth);
                case '"': return new JsonString(String());
                case 't': Expect("true"); return JsonValue.True;
                case 'f': Expect("false"); return JsonValue.False;
                case 'n': Expect("null"); return JsonValue.Null;
                default:
                    if (c == '-' || (c >= '0' && c <= '9')) return Number();
                    throw Bad();
            }
        }

        JsonObject Object(int depth)
        {
            var o = new JsonObject();
            i++;
            Ws();
            if (Peek() == '}') { i++; return o; }
            for (;;)
            {
                Ws();
                if (Peek() != '"') throw Bad();
                string key = String();
                Ws();
                if (Peek() != ':') throw Bad();
                i++;
                Ws();
                o[key] = Value(depth + 1);
                Ws();
                char c = Peek();
                i++;
                if (c == '}') return o;
                if (c != ',') throw Bad();
            }
        }

        JsonArray Array(int depth)
        {
            var a = new JsonArray();
            i++;
            Ws();
            if (Peek() == ']') { i++; return a; }
            for (;;)
            {
                Ws();
                a.Add(Value(depth + 1));
                Ws();
                char c = Peek();
                i++;
                if (c == ']') return a;
                if (c != ',') throw Bad();
            }
        }

        string String()
        {
            i++; // opening quote
            var sb = new StringBuilder();
            for (;;)
            {
                char c = Peek();
                i++;
                if (c == '"') return sb.ToString();
                if (c < 0x20) throw Bad();
                if (c != '\\') { sb.Append(c); continue; }
                char e = Peek();
                i++;
                switch (e)
                {
                    case '"': sb.Append('"'); break;
                    case '\\': sb.Append('\\'); break;
                    case '/': sb.Append('/'); break;
                    case 'b': sb.Append('\b'); break;
                    case 'f': sb.Append('\f'); break;
                    case 'n': sb.Append('\n'); break;
                    case 'r': sb.Append('\r'); break;
                    case 't': sb.Append('\t'); break;
                    case 'u':
                        if (i + 4 > s.Length) throw Bad();
                        int code = 0;
                        for (int k = 0; k < 4; k++)
                        {
                            char h = s[i + k];
                            int n = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
                            if (n < 0) throw Bad();
                            code = code * 16 + n;
                        }
                        i += 4;
                        sb.Append((char)code);
                        break;
                    default: throw Bad();
                }
            }
        }

        JsonNumber Number()
        {
            int start = i;
            if (s[i] == '-') i++;
            if (i >= s.Length) throw Bad();
            if (s[i] == '0') i++;
            else if (s[i] >= '1' && s[i] <= '9') while (i < s.Length && char.IsDigit(s[i]) && s[i] < 128) i++;
            else throw Bad();
            if (i < s.Length && s[i] == '.')
            {
                i++;
                int d = i;
                while (i < s.Length && s[i] >= '0' && s[i] <= '9') i++;
                if (i == d) throw Bad();
            }
            if (i < s.Length && (s[i] == 'e' || s[i] == 'E'))
            {
                i++;
                if (i < s.Length && (s[i] == '+' || s[i] == '-')) i++;
                int d = i;
                while (i < s.Length && s[i] >= '0' && s[i] <= '9') i++;
                if (i == d) throw Bad();
            }
            double v;
            if (!double.TryParse(s.Substring(start, i - start), NumberStyles.Float, CultureInfo.InvariantCulture, out v)) throw Bad();
            return new JsonNumber(v);
        }
    }
}
