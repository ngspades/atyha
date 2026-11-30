// ChaCha20, Poly1305 and the AEAD_CHACHA20_POLY1305 construction (RFC 8439),
// in managed code. Poly1305 is the 26-bit-limb poly1305-donna: no branches on
// secret data, no BigInteger.

using System;

namespace Atyha.Crypto
{
    public static class ChaCha20
    {
        static uint Rotl(uint x, int n) { return (x << n) | (x >> (32 - n)); }

        static uint Le32(byte[] b, int i)
        {
            return (uint)(b[i] | b[i + 1] << 8 | b[i + 2] << 16 | b[i + 3] << 24);
        }

        static void QuarterRound(uint[] s, int a, int b, int c, int d)
        {
            s[a] += s[b]; s[d] ^= s[a]; s[d] = Rotl(s[d], 16);
            s[c] += s[d]; s[b] ^= s[c]; s[b] = Rotl(s[b], 12);
            s[a] += s[b]; s[d] ^= s[a]; s[d] = Rotl(s[d], 8);
            s[c] += s[d]; s[b] ^= s[c]; s[b] = Rotl(s[b], 7);
        }

        /// <summary>the 64-byte keystream block for (key, counter, 12-byte nonce)</summary>
        public static byte[] Block(byte[] key, uint counter, byte[] nonce)
        {
            var output = new byte[64];
            Block(InitialState(key, nonce), counter, new uint[16], output);
            return output;
        }

        static uint[] InitialState(byte[] key, byte[] nonce)
        {
            if (key.Length != 32) throw new ArgumentException("ChaCha20 key must be 32 bytes");
            if (nonce.Length != 12) throw new ArgumentException("ChaCha20 nonce must be 12 bytes");
            var s = new uint[16];
            s[0] = 0x61707865; s[1] = 0x3320646e; s[2] = 0x79622d32; s[3] = 0x6b206574;
            for (int i = 0; i < 8; i++) s[4 + i] = Le32(key, 4 * i);
            for (int i = 0; i < 3; i++) s[13 + i] = Le32(nonce, 4 * i);
            return s;
        }

        static void Block(uint[] input, uint counter, uint[] x, byte[] output)
        {
            input[12] = counter;
            Array.Copy(input, x, 16);
            for (int i = 0; i < 10; i++)
            {
                QuarterRound(x, 0, 4, 8, 12);
                QuarterRound(x, 1, 5, 9, 13);
                QuarterRound(x, 2, 6, 10, 14);
                QuarterRound(x, 3, 7, 11, 15);
                QuarterRound(x, 0, 5, 10, 15);
                QuarterRound(x, 1, 6, 11, 12);
                QuarterRound(x, 2, 7, 8, 13);
                QuarterRound(x, 3, 4, 9, 14);
            }
            for (int i = 0; i < 16; i++)
            {
                uint v = x[i] + input[i];
                output[4 * i] = (byte)v;
                output[4 * i + 1] = (byte)(v >> 8);
                output[4 * i + 2] = (byte)(v >> 16);
                output[4 * i + 3] = (byte)(v >> 24);
            }
        }

        /// <summary>data XOR the keystream that starts at block <paramref name="counter"/></summary>
        public static byte[] Xor(byte[] key, uint counter, byte[] nonce, byte[] data)
        {
            var state = InitialState(key, nonce);
            var x = new uint[16];
            var ks = new byte[64];
            var out_ = new byte[data.Length];
            for (int at = 0; at < data.Length; at += 64, counter++)
            {
                Block(state, counter, x, ks);
                int n = Math.Min(64, data.Length - at);
                for (int i = 0; i < n; i++) out_[at + i] = (byte)(data[at + i] ^ ks[i]);
            }
            return out_;
        }
    }

    public static class Poly1305
    {
        static uint Le32(byte[] b, int i)
        {
            return (uint)(b[i] | b[i + 1] << 8 | b[i + 2] << 16 | b[i + 3] << 24);
        }

        /// <summary>the 16-byte tag of msg under a 32-byte one-time key</summary>
        public static byte[] Mac(byte[] key, byte[] msg)
        {
            if (key.Length != 32) throw new ArgumentException("Poly1305 key must be 32 bytes");
            const uint M = 0x3ffffff;
            // r, clamped, in five 26-bit limbs
            uint r0 = Le32(key, 0) & 0x3ffffff;
            uint r1 = (Le32(key, 3) >> 2) & 0x3ffff03;
            uint r2 = (Le32(key, 6) >> 4) & 0x3ffc0ff;
            uint r3 = (Le32(key, 9) >> 6) & 0x3f03fff;
            uint r4 = (Le32(key, 12) >> 8) & 0x00fffff;
            uint s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
            uint h0 = 0, h1 = 0, h2 = 0, h3 = 0, h4 = 0;
            var block = new byte[17];
            for (int at = 0; at < msg.Length; at += 16)
            {
                int n = Math.Min(16, msg.Length - at);
                Array.Clear(block, 0, 17);
                Buffer.BlockCopy(msg, at, block, 0, n);
                uint hibit;
                if (n == 16) hibit = 1u << 24;
                else { block[n] = 1; hibit = 0; }
                h0 += Le32(block, 0) & M;
                h1 += (Le32(block, 3) >> 2) & M;
                h2 += (Le32(block, 6) >> 4) & M;
                h3 += (Le32(block, 9) >> 6) & M;
                h4 += (Le32(block, 12) >> 8) | hibit;

                ulong d0 = (ulong)h0 * r0 + (ulong)h1 * s4 + (ulong)h2 * s3 + (ulong)h3 * s2 + (ulong)h4 * s1;
                ulong d1 = (ulong)h0 * r1 + (ulong)h1 * r0 + (ulong)h2 * s4 + (ulong)h3 * s3 + (ulong)h4 * s2;
                ulong d2 = (ulong)h0 * r2 + (ulong)h1 * r1 + (ulong)h2 * r0 + (ulong)h3 * s4 + (ulong)h4 * s3;
                ulong d3 = (ulong)h0 * r3 + (ulong)h1 * r2 + (ulong)h2 * r1 + (ulong)h3 * r0 + (ulong)h4 * s4;
                ulong d4 = (ulong)h0 * r4 + (ulong)h1 * r3 + (ulong)h2 * r2 + (ulong)h3 * r1 + (ulong)h4 * r0;

                ulong c = d0 >> 26; h0 = (uint)d0 & M;
                d1 += c; c = d1 >> 26; h1 = (uint)d1 & M;
                d2 += c; c = d2 >> 26; h2 = (uint)d2 & M;
                d3 += c; c = d3 >> 26; h3 = (uint)d3 & M;
                d4 += c; c = d4 >> 26; h4 = (uint)d4 & M;
                ulong t0 = h0 + c * 5;
                h0 = (uint)t0 & M;
                h1 += (uint)(t0 >> 26);
            }

            // full carry
            uint k = h1 >> 26; h1 &= M;
            h2 += k; k = h2 >> 26; h2 &= M;
            h3 += k; k = h3 >> 26; h3 &= M;
            h4 += k; k = h4 >> 26; h4 &= M;
            h0 += k * 5; k = h0 >> 26; h0 &= M;
            h1 += k;

            // g = h + 5 - 2^130; take g when it does not go negative
            uint g0 = h0 + 5; k = g0 >> 26; g0 &= M;
            uint g1 = h1 + k; k = g1 >> 26; g1 &= M;
            uint g2 = h2 + k; k = g2 >> 26; g2 &= M;
            uint g3 = h3 + k; k = g3 >> 26; g3 &= M;
            uint g4 = h4 + k - (1u << 26);
            uint mask = (g4 >> 31) - 1; // all ones when g4 did not underflow
            g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
            mask = ~mask;
            h0 = (h0 & mask) | g0;
            h1 = (h1 & mask) | g1;
            h2 = (h2 & mask) | g2;
            h3 = (h3 & mask) | g3;
            h4 = (h4 & mask) | g4;

            // h mod 2^128, then + s
            uint w0 = h0 | (h1 << 26);
            uint w1 = (h1 >> 6) | (h2 << 20);
            uint w2 = (h2 >> 12) | (h3 << 14);
            uint w3 = (h3 >> 18) | (h4 << 8);
            ulong f = (ulong)w0 + Le32(key, 16); w0 = (uint)f;
            f = (ulong)w1 + Le32(key, 20) + (f >> 32); w1 = (uint)f;
            f = (ulong)w2 + Le32(key, 24) + (f >> 32); w2 = (uint)f;
            f = (ulong)w3 + Le32(key, 28) + (f >> 32); w3 = (uint)f;

            var tag = new byte[16];
            uint[] ws = { w0, w1, w2, w3 };
            for (int i = 0; i < 4; i++)
            {
                tag[4 * i] = (byte)ws[i];
                tag[4 * i + 1] = (byte)(ws[i] >> 8);
                tag[4 * i + 2] = (byte)(ws[i] >> 16);
                tag[4 * i + 3] = (byte)(ws[i] >> 24);
            }
            return tag;
        }
    }

    /// <summary>AEAD_CHACHA20_POLY1305 (RFC 8439 section 2.8).</summary>
    public static class ChaCha20Poly1305
    {
        public const int TagSize = 16;

        /// <summary>ciphertext || tag</summary>
        public static byte[] Seal(byte[] key, byte[] nonce, byte[] aad, byte[] plaintext)
        {
            var ct = ChaCha20.Xor(key, 1, nonce, plaintext);
            var tag = Tag(key, nonce, aad, ct);
            return Bytes.Concat(ct, tag);
        }

        /// <summary>the plaintext, or null when the tag does not verify</summary>
        public static byte[] Open(byte[] key, byte[] nonce, byte[] aad, byte[] sealedData)
        {
            if (sealedData == null || sealedData.Length < TagSize) return null;
            var ct = new byte[sealedData.Length - TagSize];
            Buffer.BlockCopy(sealedData, 0, ct, 0, ct.Length);
            var tag = new byte[TagSize];
            Buffer.BlockCopy(sealedData, ct.Length, tag, 0, TagSize);
            if (!Bytes.ConstantTimeEquals(Tag(key, nonce, aad, ct), tag)) return null;
            return ChaCha20.Xor(key, 1, nonce, ct);
        }

        static byte[] Tag(byte[] key, byte[] nonce, byte[] aad, byte[] ct)
        {
            var otk = new byte[32];
            Buffer.BlockCopy(ChaCha20.Block(key, 0, nonce), 0, otk, 0, 32);
            int aadPad = (16 - aad.Length % 16) % 16, ctPad = (16 - ct.Length % 16) % 16;
            var mac = new byte[aad.Length + aadPad + ct.Length + ctPad + 16];
            Buffer.BlockCopy(aad, 0, mac, 0, aad.Length);
            Buffer.BlockCopy(ct, 0, mac, aad.Length + aadPad, ct.Length);
            int at = aad.Length + aadPad + ct.Length + ctPad;
            ulong al = (ulong)aad.Length, cl = (ulong)ct.Length;
            for (int i = 0; i < 8; i++)
            {
                mac[at + i] = (byte)(al >> (8 * i));
                mac[at + 8 + i] = (byte)(cl >> (8 * i));
            }
            return Poly1305.Mac(otk, mac);
        }
    }
}
