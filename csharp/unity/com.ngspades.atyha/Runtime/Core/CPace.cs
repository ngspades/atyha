// CPace over ristretto255 with SHA-512 (CPACE-RISTR255-SHA512), as
// draft-irtf-cfrg-cpace-21 defines it, initiator-responder setting.
// Only what atyha needs: the generator, one share, the shared ISK.

using System;
using System.Collections.Generic;
using System.Numerics;
using System.Text;
using Atyha.Crypto;

namespace Atyha
{
    /// <summary>lv_cat and its LEB128 lengths (draft-irtf-cfrg-cpace A.1)</summary>
    public static class Lv
    {
        public static byte[] Leb128(int n)
        {
            var out_ = new List<byte>();
            do
            {
                int b = n & 0x7f;
                n >>= 7;
                if (n > 0) b |= 0x80;
                out_.Add((byte)b);
            } while (n > 0);
            return out_.ToArray();
        }

        public static byte[] PrependLen(byte[] data) { return Bytes.Concat(Leb128(data.Length), data); }

        public static byte[] Cat(params byte[][] args)
        {
            var parts = new byte[args.Length][];
            for (int i = 0; i < args.Length; i++) parts[i] = PrependLen(args[i]);
            return Bytes.Concat(parts);
        }

        public static byte[] Utf8(string s) { return Encoding.UTF8.GetBytes(s); }
    }

    /// <summary>One side's CPace share: the secret scalar and the public point.</summary>
    public sealed class CPaceShare
    {
        /// <summary>the secret scalar, 32 bytes little endian</summary>
        public readonly byte[] y;
        /// <summary>the public share, 32 bytes</summary>
        public readonly byte[] Y;

        public CPaceShare(byte[] y, byte[] Y) { this.y = y; this.Y = Y; }
    }

    public static class CPace
    {
        public static readonly byte[] DSI = Lv.Utf8("CPaceRistretto255");
        static readonly byte[] DSI_ISK = Lv.Utf8("CPaceRistretto255_ISK");
        const int S_IN_BYTES = 128; // SHA-512's input block

        public static byte[] GeneratorString(byte[] prs, byte[] ci, byte[] sid)
        {
            int zpad = Math.Max(0, S_IN_BYTES - 1 - Lv.PrependLen(prs).Length - Lv.PrependLen(DSI).Length);
            return Lv.Cat(DSI, prs, new byte[zpad], ci, sid);
        }

        public static RistrettoPoint CalculateGenerator(byte[] prs, byte[] ci, byte[] sid)
        {
            return Ristretto255.FromUniformBytes(Sha512.Hash(GeneratorString(prs, ci, sid)));
        }

        /// <summary>the draft's sampling: 32 random bytes, bits above 252 cleared, little endian; 0 drawn again</summary>
        public static byte[] SampleScalar()
        {
            for (;;)
            {
                var b = SecureRandom.Bytes(32);
                b[31] &= 0x0f;
                var s = Bytes.FromLittleEndian(b);
                if (!s.IsZero && s < Ristretto255.L) return b;
            }
        }

        public static CPaceShare Share(byte[] prs, byte[] ci, byte[] sid, byte[] y = null)
        {
            if (y == null) y = SampleScalar();
            var g = CalculateGenerator(prs, ci, sid);
            var Y = g.Multiply(Bytes.FromLittleEndian(y) % Ristretto255.L).Encode();
            return new CPaceShare(y, Y);
        }

        /// <summary>K = y * X, or null when X does not decode or K is the identity (abort)</summary>
        public static byte[] ScalarMultVfy(byte[] y, byte[] X)
        {
            var P = Ristretto255.Decode(X);
            if (P == null) return null;
            var s = Bytes.FromLittleEndian(y) % Ristretto255.L;
            if (s.IsZero) return null;
            var K = P.Multiply(s);
            if (K.IsIdentity) return null;
            return K.Encode();
        }

        public static byte[] TranscriptIR(byte[] Ya, byte[] ADa, byte[] Yb, byte[] ADb)
        {
            return Bytes.Concat(Lv.Cat(Ya, ADa), Lv.Cat(Yb, ADb));
        }

        public static byte[] Isk(byte[] sid, byte[] K, byte[] Ya, byte[] ADa, byte[] Yb, byte[] ADb)
        {
            return Sha512.Hash(Lv.Cat(DSI_ISK, sid, K), TranscriptIR(Ya, ADa, Yb, ADb));
        }
    }
}
