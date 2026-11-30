// Small byte helpers shared by the primitives: hex, little/big endian
// integers, concatenation, constant-time comparison and the random source.

using System;
using System.Numerics;
using System.Security.Cryptography;
using System.Text;

namespace Atyha.Crypto
{
    public static class Bytes
    {
        public static byte[] Concat(params byte[][] parts)
        {
            int n = 0;
            foreach (var p in parts) n += p.Length;
            var out_ = new byte[n];
            int at = 0;
            foreach (var p in parts)
            {
                Buffer.BlockCopy(p, 0, out_, at, p.Length);
                at += p.Length;
            }
            return out_;
        }

        public static string ToHex(byte[] bytes)
        {
            var sb = new StringBuilder(bytes.Length * 2);
            const string digits = "0123456789abcdef";
            foreach (var b in bytes)
            {
                sb.Append(digits[b >> 4]);
                sb.Append(digits[b & 15]);
            }
            return sb.ToString();
        }

        /// <summary>lower or upper case hex; whitespace is not allowed. Null when it is not hex.</summary>
        public static byte[] FromHex(string hex)
        {
            if (hex == null || hex.Length % 2 != 0) return null;
            var out_ = new byte[hex.Length / 2];
            for (int i = 0; i < out_.Length; i++)
            {
                int hi = Nibble(hex[2 * i]), lo = Nibble(hex[2 * i + 1]);
                if (hi < 0 || lo < 0) return null;
                out_[i] = (byte)(hi << 4 | lo);
            }
            return out_;
        }

        static int Nibble(char c)
        {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        }

        public static bool ConstantTimeEquals(byte[] a, byte[] b)
        {
            if (a.Length != b.Length) return false;
            int d = 0;
            for (int i = 0; i < a.Length; i++) d |= a[i] ^ b[i];
            return d == 0;
        }

        public static BigInteger FromLittleEndian(byte[] b, int offset, int count)
        {
            var tmp = new byte[count + 1]; // a trailing zero keeps it non-negative
            Buffer.BlockCopy(b, offset, tmp, 0, count);
            return new BigInteger(tmp);
        }

        public static BigInteger FromLittleEndian(byte[] b) { return FromLittleEndian(b, 0, b.Length); }

        public static BigInteger FromBigEndian(byte[] b, int offset, int count)
        {
            var tmp = new byte[count + 1];
            for (int i = 0; i < count; i++) tmp[i] = b[offset + count - 1 - i];
            return new BigInteger(tmp);
        }

        public static BigInteger FromBigEndian(byte[] b) { return FromBigEndian(b, 0, b.Length); }

        /// <summary>x (0 &lt;= x &lt; 2^(8n)) as n bytes, little endian.</summary>
        public static byte[] ToLittleEndian(BigInteger x, int n)
        {
            var raw = x.ToByteArray(); // little endian, two's complement
            var out_ = new byte[n];
            Buffer.BlockCopy(raw, 0, out_, 0, Math.Min(n, raw.Length));
            return out_;
        }

        public static byte[] ToBigEndian(BigInteger x, int n)
        {
            var le = ToLittleEndian(x, n);
            Array.Reverse(le);
            return le;
        }

        public static int BitLength(BigInteger x)
        {
            if (x.Sign <= 0) return 0;
            var raw = x.ToByteArray();
            int top = raw.Length - 1;
            while (top > 0 && raw[top] == 0) top--;
            int bits = top * 8;
            for (int v = raw[top]; v != 0; v >>= 1) bits++;
            return bits;
        }
    }

    /// <summary>
    /// The cryptographically secure random source. Defaults to
    /// System.Security.Cryptography.RandomNumberGenerator; a platform where that
    /// is missing (Unity WebGL) sets <see cref="Source"/> (the Unity package does,
    /// with crypto.getRandomValues).
    /// </summary>
    public static class SecureRandom
    {
        static readonly object gate = new object();
        static RandomNumberGenerator rng;

        /// <summary>fills the array with random bytes; null to use RandomNumberGenerator</summary>
        public static Action<byte[]> Source;

        public static void Fill(byte[] buffer)
        {
            var source = Source;
            if (source != null)
            {
                source(buffer);
                return;
            }
            lock (gate)
            {
                if (rng == null) rng = RandomNumberGenerator.Create();
                rng.GetBytes(buffer);
            }
        }

        public static byte[] Bytes(int n)
        {
            var b = new byte[n];
            Fill(b);
            return b;
        }
    }
}
