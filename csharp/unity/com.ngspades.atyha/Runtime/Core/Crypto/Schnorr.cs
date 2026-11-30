// secp256k1 BIP-340 Schnorr signatures (what Nostr events carry), with
// BigInteger arithmetic in Jacobian coordinates. atyha signs one event per
// message it publishes; verification is here for the BIP-340 test vectors
// (receivers MAY skip it, spec section 8).

using System;
using System.Numerics;
using System.Text;

namespace Atyha.Crypto
{
    public static class Schnorr
    {
        static readonly BigInteger P = BigInteger.Parse("0FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFC2F", System.Globalization.NumberStyles.HexNumber);
        /// <summary>the group order n</summary>
        public static readonly BigInteger N = BigInteger.Parse("0FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141", System.Globalization.NumberStyles.HexNumber);
        static readonly BigInteger Gx = BigInteger.Parse("079BE667EF9DCBBAC55A06295CE870B07029BFCDB2DCE28D959F2815B16F81798", System.Globalization.NumberStyles.HexNumber);
        static readonly BigInteger Gy = BigInteger.Parse("0483ADA7726A3C4655DA4FBFC0E1108A8FD17B448A68554199C47D08FFB10D4B8", System.Globalization.NumberStyles.HexNumber);

        struct Jac
        {
            public BigInteger X, Y, Z; // Z = 0: the point at infinity
            public Jac(BigInteger x, BigInteger y, BigInteger z) { X = x; Y = y; Z = z; }
            public bool IsInfinity { get { return Z.IsZero; } }
        }

        static readonly Jac G = new Jac(Gx, Gy, 1);
        static readonly Jac Inf = new Jac(1, 1, 0);

        static BigInteger Mod(BigInteger a)
        {
            var r = a % P;
            return r.Sign < 0 ? r + P : r;
        }

        static Jac Double(Jac p)
        {
            if (p.IsInfinity || p.Y.IsZero) return Inf;
            BigInteger a = Mod(p.X * p.X);
            BigInteger b = Mod(p.Y * p.Y);
            BigInteger c = Mod(b * b);
            BigInteger xb = p.X + b;
            BigInteger d = Mod(2 * (xb * xb - a - c));
            BigInteger e = Mod(3 * a);
            BigInteger f = Mod(e * e);
            BigInteger x3 = Mod(f - 2 * d);
            BigInteger y3 = Mod(e * (d - x3) - 8 * c);
            BigInteger z3 = Mod(2 * p.Y * p.Z);
            return new Jac(x3, y3, z3);
        }

        static Jac Add(Jac p, Jac q)
        {
            if (p.IsInfinity) return q;
            if (q.IsInfinity) return p;
            BigInteger z1z1 = Mod(p.Z * p.Z), z2z2 = Mod(q.Z * q.Z);
            BigInteger u1 = Mod(p.X * z2z2), u2 = Mod(q.X * z1z1);
            BigInteger s1 = Mod(p.Y * q.Z * z2z2), s2 = Mod(q.Y * p.Z * z1z1);
            if (u1 == u2) return s1 == s2 ? Double(p) : Inf;
            BigInteger h = Mod(u2 - u1), r = Mod(s2 - s1);
            BigInteger h2 = Mod(h * h), h3 = Mod(h * h2), u1h2 = Mod(u1 * h2);
            BigInteger x3 = Mod(r * r - h3 - 2 * u1h2);
            BigInteger y3 = Mod(r * (u1h2 - x3) - s1 * h3);
            BigInteger z3 = Mod(h * p.Z * q.Z);
            return new Jac(x3, y3, z3);
        }

        // Montgomery ladder over all 256 bits
        static Jac Multiply(Jac p, BigInteger k)
        {
            var kb = Bytes.ToLittleEndian(k, 32);
            Jac r0 = Inf, r1 = p;
            for (int i = 255; i >= 0; i--)
            {
                if (((kb[i >> 3] >> (i & 7)) & 1) == 1)
                {
                    r0 = Add(r0, r1);
                    r1 = Double(r1);
                }
                else
                {
                    r1 = Add(r0, r1);
                    r0 = Double(r0);
                }
            }
            return r0;
        }

        static void Affine(Jac p, out BigInteger x, out BigInteger y)
        {
            BigInteger zi = BigInteger.ModPow(p.Z, P - 2, P);
            BigInteger zi2 = Mod(zi * zi);
            x = Mod(p.X * zi2);
            y = Mod(p.Y * zi2 * zi);
        }

        static byte[] TaggedHash(string tag, params byte[][] parts)
        {
            var t = Sha256.Hash(Encoding.UTF8.GetBytes(tag));
            var s = new Sha256();
            s.Update(t);
            s.Update(t);
            foreach (var p in parts) s.Update(p);
            return s.Final();
        }

        static byte[] B32(BigInteger x) { return Bytes.ToBigEndian(x, 32); }

        /// <summary>a fresh secret key (32 bytes, 0 &lt; d &lt; n)</summary>
        public static byte[] NewSecretKey()
        {
            for (;;)
            {
                var sk = SecureRandom.Bytes(32);
                var d = Bytes.FromBigEndian(sk);
                if (!d.IsZero && d < N) return sk;
            }
        }

        /// <summary>the x-only public key (32 bytes)</summary>
        public static byte[] PublicKey(byte[] secretKey)
        {
            var d = Bytes.FromBigEndian(secretKey);
            if (d.IsZero || d >= N) throw new ArgumentException("secret key out of range");
            Affine(Multiply(G, d), out BigInteger x, out _);
            return B32(x);
        }

        /// <summary>BIP-340 signature (64 bytes) of a 32-byte message; aux is 32 random bytes (fresh ones when null)</summary>
        public static byte[] Sign(byte[] secretKey, byte[] message, byte[] aux = null)
        {
            if (aux == null) aux = SecureRandom.Bytes(32);
            var d0 = Bytes.FromBigEndian(secretKey);
            if (d0.IsZero || d0 >= N) throw new ArgumentException("secret key out of range");
            Affine(Multiply(G, d0), out BigInteger px, out BigInteger py);
            var d = py.IsEven ? d0 : N - d0;
            var pk = B32(px);
            var t = B32(d);
            var ah = TaggedHash("BIP0340/aux", aux);
            for (int i = 0; i < 32; i++) t[i] ^= ah[i];
            var k0 = Bytes.FromBigEndian(TaggedHash("BIP0340/nonce", t, pk, message)) % N;
            if (k0.IsZero) throw new InvalidOperationException("BIP-340: k is zero");
            Affine(Multiply(G, k0), out BigInteger rx, out BigInteger ry);
            var k = ry.IsEven ? k0 : N - k0;
            var rb = B32(rx);
            var e = Bytes.FromBigEndian(TaggedHash("BIP0340/challenge", rb, pk, message)) % N;
            var sig = Bytes.Concat(rb, B32((k + e * d) % N));
            return sig;
        }

        /// <summary>BIP-340 verification</summary>
        public static bool Verify(byte[] publicKey, byte[] message, byte[] signature)
        {
            if (publicKey == null || publicKey.Length != 32 || signature == null || signature.Length != 64) return false;
            var x = Bytes.FromBigEndian(publicKey);
            if (x >= P) return false;
            BigInteger c = Mod(x * x * x + 7);
            BigInteger y = BigInteger.ModPow(c, (P + 1) / 4, P);
            if (Mod(y * y) != c) return false;
            if (!y.IsEven) y = P - y;
            var pt = new Jac(x, y, 1);
            var r = Bytes.FromBigEndian(signature, 0, 32);
            var s = Bytes.FromBigEndian(signature, 32, 32);
            if (r >= P || s >= N) return false;
            var rb = new byte[32];
            Buffer.BlockCopy(signature, 0, rb, 0, 32);
            var e = Bytes.FromBigEndian(TaggedHash("BIP0340/challenge", rb, publicKey, message)) % N;
            var R = Add(Multiply(G, s), Multiply(pt, (N - e) % N));
            if (R.IsInfinity) return false;
            Affine(R, out BigInteger rx, out BigInteger ry);
            return ry.IsEven && rx == r;
        }
    }
}
