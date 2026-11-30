// SHA-256 and SHA-512 (FIPS 180-4) in managed code, so that the library runs
// the same on every Unity target (System.Security.Cryptography is unreliable
// on WebGL). The round constants are computed at start-up from their
// definition (cube and square roots of the first primes) rather than typed in.

using System;
using System.Numerics;

namespace Atyha.Crypto
{
    internal static class Sha2Constants
    {
        internal static readonly uint[] K256 = new uint[64];
        internal static readonly uint[] H256 = new uint[8];
        internal static readonly ulong[] K512 = new ulong[80];
        internal static readonly ulong[] H512 = new ulong[8];

        static Sha2Constants()
        {
            var primes = new int[80];
            int n = 0;
            for (int c = 2; n < 80; c++)
            {
                bool prime = true;
                for (int d = 2; d * d <= c; d++) if (c % d == 0) { prime = false; break; }
                if (prime) primes[n++] = c;
            }
            BigInteger m32 = (BigInteger.One << 32) - 1, m64 = (BigInteger.One << 64) - 1;
            for (int i = 0; i < 64; i++) K256[i] = (uint)(Cbrt(new BigInteger(primes[i]) << 96) & m32);
            for (int i = 0; i < 8; i++) H256[i] = (uint)(Sqrt(new BigInteger(primes[i]) << 64) & m32);
            for (int i = 0; i < 80; i++) K512[i] = (ulong)(Cbrt(new BigInteger(primes[i]) << 192) & m64);
            for (int i = 0; i < 8; i++) H512[i] = (ulong)(Sqrt(new BigInteger(primes[i]) << 128) & m64);
        }

        // floor(sqrt(x)) and floor(cbrt(x)) by Newton's method from above
        static BigInteger Sqrt(BigInteger x)
        {
            BigInteger r = BigInteger.One << ((int)(Bytes.BitLength(x) / 2) + 1);
            for (;;)
            {
                BigInteger next = (r + x / r) >> 1;
                if (next >= r) return r;
                r = next;
            }
        }

        static BigInteger Cbrt(BigInteger x)
        {
            BigInteger r = BigInteger.One << ((int)(Bytes.BitLength(x) / 3) + 1);
            for (;;)
            {
                BigInteger next = (2 * r + x / (r * r)) / 3;
                if (next >= r) return r;
                r = next;
            }
        }
    }

    /// <summary>SHA-256, incremental or one-shot.</summary>
    public sealed class Sha256
    {
        readonly uint[] h = new uint[8];
        readonly uint[] w = new uint[64];
        readonly byte[] buf = new byte[64];
        int bufLen;
        long total;

        public Sha256() { Reset(); }

        public void Reset()
        {
            Array.Copy(Sha2Constants.H256, h, 8);
            bufLen = 0;
            total = 0;
        }

        public void Update(byte[] data) { Update(data, 0, data.Length); }

        public void Update(byte[] data, int offset, int count)
        {
            total += count;
            while (count > 0)
            {
                int take = Math.Min(64 - bufLen, count);
                Buffer.BlockCopy(data, offset, buf, bufLen, take);
                bufLen += take;
                offset += take;
                count -= take;
                if (bufLen == 64) { Block(); bufLen = 0; }
            }
        }

        public byte[] Final()
        {
            long bits = total * 8;
            buf[bufLen++] = 0x80;
            if (bufLen > 56) { while (bufLen < 64) buf[bufLen++] = 0; Block(); bufLen = 0; }
            while (bufLen < 56) buf[bufLen++] = 0;
            for (int i = 0; i < 8; i++) buf[56 + i] = (byte)(bits >> (56 - 8 * i));
            Block();
            var out_ = new byte[32];
            for (int i = 0; i < 8; i++)
            {
                out_[4 * i] = (byte)(h[i] >> 24);
                out_[4 * i + 1] = (byte)(h[i] >> 16);
                out_[4 * i + 2] = (byte)(h[i] >> 8);
                out_[4 * i + 3] = (byte)h[i];
            }
            Reset();
            return out_;
        }

        static uint Rotr(uint x, int n) { return (x >> n) | (x << (32 - n)); }

        void Block()
        {
            var K = Sha2Constants.K256;
            for (int i = 0; i < 16; i++)
                w[i] = (uint)(buf[4 * i] << 24 | buf[4 * i + 1] << 16 | buf[4 * i + 2] << 8 | buf[4 * i + 3]);
            for (int i = 16; i < 64; i++)
            {
                uint s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
                uint s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }
            uint a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
            for (int i = 0; i < 64; i++)
            {
                uint S1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
                uint ch = (e & f) ^ (~e & g);
                uint t1 = hh + S1 + ch + K[i] + w[i];
                uint S0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
                uint maj = (a & b) ^ (a & c) ^ (b & c);
                uint t2 = S0 + maj;
                hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
            }
            h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
        }

        public static byte[] Hash(params byte[][] parts)
        {
            var s = new Sha256();
            foreach (var p in parts) s.Update(p);
            return s.Final();
        }
    }

    /// <summary>SHA-512, incremental or one-shot.</summary>
    public sealed class Sha512
    {
        readonly ulong[] h = new ulong[8];
        readonly ulong[] w = new ulong[80];
        readonly byte[] buf = new byte[128];
        int bufLen;
        long total;

        public Sha512() { Reset(); }

        public void Reset()
        {
            Array.Copy(Sha2Constants.H512, h, 8);
            bufLen = 0;
            total = 0;
        }

        public void Update(byte[] data) { Update(data, 0, data.Length); }

        public void Update(byte[] data, int offset, int count)
        {
            total += count;
            while (count > 0)
            {
                int take = Math.Min(128 - bufLen, count);
                Buffer.BlockCopy(data, offset, buf, bufLen, take);
                bufLen += take;
                offset += take;
                count -= take;
                if (bufLen == 128) { Block(); bufLen = 0; }
            }
        }

        public byte[] Final()
        {
            long bits = total * 8;
            buf[bufLen++] = 0x80;
            if (bufLen > 112) { while (bufLen < 128) buf[bufLen++] = 0; Block(); bufLen = 0; }
            while (bufLen < 120) buf[bufLen++] = 0; // the high 64 bits of the 128-bit length are zero
            for (int i = 0; i < 8; i++) buf[120 + i] = (byte)(bits >> (56 - 8 * i));
            Block();
            var out_ = new byte[64];
            for (int i = 0; i < 8; i++)
                for (int j = 0; j < 8; j++) out_[8 * i + j] = (byte)(h[i] >> (56 - 8 * j));
            Reset();
            return out_;
        }

        static ulong Rotr(ulong x, int n) { return (x >> n) | (x << (64 - n)); }

        void Block()
        {
            var K = Sha2Constants.K512;
            for (int i = 0; i < 16; i++)
            {
                ulong v = 0;
                for (int j = 0; j < 8; j++) v = (v << 8) | buf[8 * i + j];
                w[i] = v;
            }
            for (int i = 16; i < 80; i++)
            {
                ulong s0 = Rotr(w[i - 15], 1) ^ Rotr(w[i - 15], 8) ^ (w[i - 15] >> 7);
                ulong s1 = Rotr(w[i - 2], 19) ^ Rotr(w[i - 2], 61) ^ (w[i - 2] >> 6);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }
            ulong a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
            for (int i = 0; i < 80; i++)
            {
                ulong S1 = Rotr(e, 14) ^ Rotr(e, 18) ^ Rotr(e, 41);
                ulong ch = (e & f) ^ (~e & g);
                ulong t1 = hh + S1 + ch + K[i] + w[i];
                ulong S0 = Rotr(a, 28) ^ Rotr(a, 34) ^ Rotr(a, 39);
                ulong maj = (a & b) ^ (a & c) ^ (b & c);
                ulong t2 = S0 + maj;
                hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
            }
            h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
        }

        public static byte[] Hash(params byte[][] parts)
        {
            var s = new Sha512();
            foreach (var p in parts) s.Update(p);
            return s.Final();
        }
    }

    /// <summary>HMAC-SHA-256 (RFC 2104) and HKDF-SHA-256 (RFC 5869).</summary>
    public static class Hkdf
    {
        public static byte[] HmacSha256(byte[] key, params byte[][] parts)
        {
            if (key.Length > 64) key = Sha256.Hash(key);
            var ipad = new byte[64];
            var opad = new byte[64];
            for (int i = 0; i < 64; i++)
            {
                byte k = i < key.Length ? key[i] : (byte)0;
                ipad[i] = (byte)(k ^ 0x36);
                opad[i] = (byte)(k ^ 0x5c);
            }
            var inner = new Sha256();
            inner.Update(ipad);
            foreach (var p in parts) inner.Update(p);
            return Sha256.Hash(opad, inner.Final());
        }

        public static byte[] Extract(byte[] salt, byte[] ikm)
        {
            return HmacSha256(salt == null || salt.Length == 0 ? new byte[32] : salt, ikm);
        }

        public static byte[] Expand(byte[] prk, byte[] info, int length)
        {
            if (length > 255 * 32) throw new ArgumentOutOfRangeException(nameof(length));
            var okm = new byte[length];
            var t = new byte[0];
            int at = 0;
            for (byte i = 1; at < length; i++)
            {
                t = HmacSha256(prk, t, info, new[] { i });
                int take = Math.Min(32, length - at);
                Buffer.BlockCopy(t, 0, okm, at, take);
                at += take;
            }
            return okm;
        }

        public static byte[] DeriveKey(byte[] ikm, byte[] salt, byte[] info, int length)
        {
            return Expand(Extract(salt, ikm), info, length);
        }
    }
}
