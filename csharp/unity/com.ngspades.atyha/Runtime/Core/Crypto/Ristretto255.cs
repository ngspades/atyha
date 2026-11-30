// ristretto255 (RFC 9496) over edwards25519, with System.Numerics.BigInteger
// field arithmetic. atyha needs a handful of operations per handshake:
// decode, encode, element derivation from 64 bytes and scalar multiplication.
//
// Scalar multiplication is a Montgomery ladder over the complete twisted
// Edwards addition: the same sequence of operations for every scalar of a
// given bit length ("constant shape"). BigInteger itself is not constant
// time; for atyha's threat model (a game room password, 20 guesses a
// minute) timing of a single handshake on the client is not the weak point.

using System;
using System.Numerics;

namespace Atyha.Crypto
{
    /// <summary>A ristretto255 group element (extended Edwards coordinates).</summary>
    public sealed class RistrettoPoint
    {
        internal readonly BigInteger X, Y, Z, T;

        internal RistrettoPoint(BigInteger x, BigInteger y, BigInteger z, BigInteger t)
        {
            X = x; Y = y; Z = z; T = t;
        }

        public byte[] Encode() { return Ristretto255.Encode(this); }

        public RistrettoPoint Add(RistrettoPoint other) { return Ristretto255.Add(this, other); }

        public RistrettoPoint Multiply(BigInteger scalar) { return Ristretto255.Multiply(this, scalar); }

        public bool IsIdentity { get { return Ristretto255.Equal(this, Ristretto255.Identity); } }
    }

    public static class Ristretto255
    {
        public static readonly BigInteger P = (BigInteger.One << 255) - 19;
        /// <summary>the group order l</summary>
        public static readonly BigInteger L = (BigInteger.One << 252) + BigInteger.Parse("27742317777372353535851937790883648493");

        static readonly BigInteger D = BigInteger.Parse("37095705934669439343138083508754565189542113879843219016388785533085940283555");
        static readonly BigInteger SQRT_M1 = BigInteger.Parse("19681161376707505956807079304988542015446066515923890162744021073123829784752");
        static readonly BigInteger SQRT_AD_MINUS_ONE = BigInteger.Parse("25063068953384623474111414158702152701244531502492656460079210482610430750235");
        static readonly BigInteger INVSQRT_A_MINUS_D = BigInteger.Parse("54469307008909316920995813868745141605393597292927456921205312896311721017578");
        static readonly BigInteger ONE_MINUS_D_SQ = BigInteger.Parse("1159843021668779879193775521855586647937357759715417654439879720876111806838");
        static readonly BigInteger D_MINUS_ONE_SQ = BigInteger.Parse("40440834346308536858101042469323190826248399146238708352240133220865137265952");
        static readonly BigInteger D2 = Mod(2 * D);
        static readonly BigInteger P_MINUS_5_OVER_8 = (P - 5) / 8;

        public static readonly RistrettoPoint Identity = new RistrettoPoint(0, 1, 1, 0);

        /// <summary>the canonical generator</summary>
        public static readonly RistrettoPoint Base =
            Decode(Bytes.FromHex("e2f2ae0a6abc4e71a884a961c500515f58e30b6aa582dd8db6a65945e08d2d76"));

        // ---- field

        static BigInteger Mod(BigInteger a)
        {
            var r = a % P;
            return r.Sign < 0 ? r + P : r;
        }

        static bool IsNegative(BigInteger a) { return !Mod(a).IsEven; }

        static BigInteger Abs(BigInteger a) { return IsNegative(a) ? Mod(-a) : Mod(a); }

        /// <summary>SQRT_RATIO_M1 of RFC 9496 section 4.2</summary>
        public static bool SqrtRatioM1(BigInteger u, BigInteger v, out BigInteger r)
        {
            u = Mod(u);
            v = Mod(v);
            BigInteger v3 = Mod(v * v * v);
            BigInteger v7 = Mod(v3 * v3 * v);
            r = Mod(Mod(u * v3) * BigInteger.ModPow(Mod(u * v7), P_MINUS_5_OVER_8, P));
            BigInteger check = Mod(v * r * r);
            bool correct = check == u;
            bool flipped = check == Mod(-u);
            bool flippedI = check == Mod(-u * SQRT_M1);
            if (flipped || flippedI) r = Mod(SQRT_M1 * r);
            r = Abs(r);
            return correct || flipped;
        }

        // ---- group

        /// <summary>the element, or null when the bytes are not a canonical encoding (RFC 9496 4.3.1)</summary>
        public static RistrettoPoint Decode(byte[] bytes)
        {
            if (bytes == null || bytes.Length != 32) return null;
            BigInteger s = Bytes.FromLittleEndian(bytes);
            if (s >= P || IsNegative(s)) return null;
            BigInteger ss = Mod(s * s);
            BigInteger u1 = Mod(1 - ss);
            BigInteger u2 = Mod(1 + ss);
            BigInteger u2Sqr = Mod(u2 * u2);
            BigInteger v = Mod(-(D * Mod(u1 * u1)) - u2Sqr);
            bool wasSquare = SqrtRatioM1(1, Mod(v * u2Sqr), out BigInteger invsqrt);
            BigInteger denX = Mod(invsqrt * u2);
            BigInteger denY = Mod(invsqrt * denX * v);
            BigInteger x = Abs(2 * s * denX);
            BigInteger y = Mod(u1 * denY);
            BigInteger t = Mod(x * y);
            if (!wasSquare || IsNegative(t) || y.IsZero) return null;
            return new RistrettoPoint(x, y, 1, t);
        }

        /// <summary>the 32-byte canonical encoding (RFC 9496 4.3.2)</summary>
        public static byte[] Encode(RistrettoPoint p)
        {
            BigInteger x0 = p.X, y0 = p.Y, z0 = p.Z, t0 = p.T;
            BigInteger u1 = Mod((z0 + y0) * (z0 - y0));
            BigInteger u2 = Mod(x0 * y0);
            SqrtRatioM1(1, Mod(u1 * u2 * u2), out BigInteger invsqrt);
            BigInteger den1 = Mod(invsqrt * u1);
            BigInteger den2 = Mod(invsqrt * u2);
            BigInteger zInv = Mod(den1 * den2 * t0);
            BigInteger ix0 = Mod(x0 * SQRT_M1);
            BigInteger iy0 = Mod(y0 * SQRT_M1);
            BigInteger enchanted = Mod(den1 * INVSQRT_A_MINUS_D);
            bool rotate = IsNegative(t0 * zInv);
            BigInteger x = rotate ? iy0 : x0;
            BigInteger y = rotate ? ix0 : y0;
            BigInteger z = z0;
            BigInteger denInv = rotate ? enchanted : den2;
            if (IsNegative(x * zInv)) y = Mod(-y);
            BigInteger s = Abs(denInv * (z - y));
            return Bytes.ToLittleEndian(s, 32);
        }

        /// <summary>RFC 9496 4.3.3</summary>
        public static bool Equal(RistrettoPoint a, RistrettoPoint b)
        {
            return Mod(a.X * b.Y) == Mod(a.Y * b.X) || Mod(a.Y * b.Y) == Mod(a.X * b.X);
        }

        /// <summary>element derivation from 64 uniform bytes (RFC 9496 4.3.4)</summary>
        public static RistrettoPoint FromUniformBytes(byte[] b)
        {
            if (b == null || b.Length != 64) throw new ArgumentException("element derivation takes 64 bytes");
            var lo = new byte[32];
            var hi = new byte[32];
            Buffer.BlockCopy(b, 0, lo, 0, 32);
            Buffer.BlockCopy(b, 32, hi, 0, 32);
            return Add(Map(lo), Map(hi));
        }

        static RistrettoPoint Map(byte[] bytes32)
        {
            var b = (byte[])bytes32.Clone();
            b[31] &= 0x7f;
            BigInteger t = Mod(Bytes.FromLittleEndian(b));
            BigInteger r = Mod(SQRT_M1 * t * t);
            BigInteger u = Mod((r + 1) * ONE_MINUS_D_SQ);
            BigInteger v = Mod((-1 - r * D) * (r + D));
            bool wasSquare = SqrtRatioM1(u, v, out BigInteger s);
            BigInteger sPrime = Mod(-Abs(s * t));
            s = wasSquare ? s : sPrime;
            BigInteger c = wasSquare ? Mod(-1) : r;
            BigInteger N = Mod(c * (r - 1) * D_MINUS_ONE_SQ - v);
            BigInteger w0 = Mod(2 * s * v);
            BigInteger w1 = Mod(N * SQRT_AD_MINUS_ONE);
            BigInteger w2 = Mod(1 - s * s);
            BigInteger w3 = Mod(1 + s * s);
            return new RistrettoPoint(Mod(w0 * w3), Mod(w2 * w1), Mod(w1 * w3), Mod(w0 * w2));
        }

        /// <summary>complete addition on the a = -1 twisted Edwards curve (add-2008-hwcd-3)</summary>
        public static RistrettoPoint Add(RistrettoPoint p, RistrettoPoint q)
        {
            BigInteger a = Mod((p.Y - p.X) * (q.Y - q.X));
            BigInteger b = Mod((p.Y + p.X) * (q.Y + q.X));
            BigInteger c = Mod(p.T * D2 * q.T);
            BigInteger d = Mod(p.Z * 2 * q.Z);
            BigInteger e = b - a, f = d - c, g = d + c, h = b + a;
            return new RistrettoPoint(Mod(e * f), Mod(g * h), Mod(f * g), Mod(e * h));
        }

        /// <summary>k * p for 0 &lt;= k &lt; 2^256, by a Montgomery ladder over all 256 bits</summary>
        public static RistrettoPoint Multiply(RistrettoPoint p, BigInteger k)
        {
            if (k.Sign < 0) throw new ArgumentOutOfRangeException(nameof(k));
            var kb = Bytes.ToLittleEndian(k, 32);
            RistrettoPoint r0 = Identity, r1 = p;
            for (int i = 255; i >= 0; i--)
            {
                bool bit = ((kb[i >> 3] >> (i & 7)) & 1) == 1;
                if (bit)
                {
                    r0 = Add(r0, r1);
                    r1 = Add(r1, r1);
                }
                else
                {
                    r1 = Add(r0, r1);
                    r0 = Add(r0, r0);
                }
            }
            return r0;
        }
    }
}
