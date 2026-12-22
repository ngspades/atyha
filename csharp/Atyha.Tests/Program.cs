// Console tests: standard vectors for every primitive, the atyha vectors
// file byte for byte, and the session over the in-memory bus.
//   dotnet run --project Atyha.Tests [-- filter]

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Atyha;
using Atyha.Crypto;
using Atyha.Json;
using Atyha.Transport;

static class Program
{
    static int passed, failed;
    static readonly List<(string name, Func<Task> run)> tests = new List<(string, Func<Task>)>();

    static void Test(string name, Action run) { tests.Add((name, () => { run(); return Task.CompletedTask; })); }
    static void TestAsync(string name, Func<Task> run) { tests.Add((name, run)); }

    static void Eq(string expected, string actual, string what)
    {
        if (expected != actual) throw new Exception($"{what}: expected {expected}, got {actual}");
    }

    static void True(bool ok, string what) { if (!ok) throw new Exception(what); }

    static byte[] H(string hex) { return Bytes.FromHex(hex.Replace(" ", "").Replace(":", "").Replace("\n", "")); }
    static string X(byte[] b) { return Bytes.ToHex(b); }
    static byte[] U(string s) { return Encoding.UTF8.GetBytes(s); }

    static string FindUp(string rel)
    {
        var dir = AppContext.BaseDirectory;
        for (int i = 0; i < 10 && dir != null; i++)
        {
            var p = Path.Combine(dir, rel);
            if (File.Exists(p)) return p;
            dir = Path.GetDirectoryName(dir.TrimEnd('/'));
        }
        throw new FileNotFoundException(rel);
    }

    static async Task<int> Main(string[] args)
    {
        Primitives();
        Ristretto();
        Bip340();
        Vectors();
        Misc();
        Sessions();
        DirectoryTests();
        DirectoryVectorTests();
        string filter = args.Length > 0 ? args[0] : null;
        foreach (var (name, run) in tests)
        {
            if (filter != null && !name.Contains(filter)) continue;
            var sw = Stopwatch.StartNew();
            try
            {
                await run();
                passed++;
                Console.WriteLine($"ok   {name} ({sw.ElapsedMilliseconds} ms)");
            }
            catch (Exception e)
            {
                failed++;
                Console.WriteLine($"FAIL {name}: {e.Message}");
            }
        }
        Console.WriteLine($"{passed} passed, {failed} failed");
        return failed == 0 ? 0 : 1;
    }

    // ------------------------------------------------------------ SHA-2, HKDF, ChaCha20-Poly1305

    static void Primitives()
    {
        Test("sha256 NIST", () =>
        {
            Eq("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", X(Sha256.Hash(U(""))), "empty");
            Eq("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", X(Sha256.Hash(U("abc"))), "abc");
            Eq("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
                X(Sha256.Hash(U("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"))), "448 bits");
            Eq("cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1",
                X(Sha256.Hash(U("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu"))), "896 bits");
            var s = new Sha256();
            var a = U(new string('a', 1000));
            for (int i = 0; i < 1000; i++) s.Update(a);
            Eq("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", X(s.Final()), "million a");
        });
        Test("sha512 NIST", () =>
        {
            Eq("cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e", X(Sha512.Hash(U(""))), "empty");
            Eq("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", X(Sha512.Hash(U("abc"))), "abc");
            Eq("204a8fc6dda82f0a0ced7beb8e08a41657c16ef468b228a8279be331a703c33596fd15c13b1b07f9aa1d3bea57789ca031ad85c7a71dd70354ec631238ca3445",
                X(Sha512.Hash(U("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"))), "448 bits");
            Eq("8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909",
                X(Sha512.Hash(U("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu"))), "896 bits");
            var s = new Sha512();
            var a = U(new string('a', 1000));
            for (int i = 0; i < 1000; i++) s.Update(a);
            Eq("e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973ebde0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b", X(s.Final()), "million a");
        });
        Test("sha2 every length 0..300 (against System.Security.Cryptography)", () =>
        {
            var rnd = new Random(1);
            for (int n = 0; n <= 300; n++)
            {
                var m = new byte[n];
                rnd.NextBytes(m);
                using (var s256 = System.Security.Cryptography.SHA256.Create())
                    Eq(X(s256.ComputeHash(m)), X(Sha256.Hash(m)), "sha256 len " + n);
                using (var s512 = System.Security.Cryptography.SHA512.Create())
                    Eq(X(s512.ComputeHash(m)), X(Sha512.Hash(m)), "sha512 len " + n);
            }
        });
        Test("hmac-sha256 RFC 4231 / hkdf RFC 5869", () =>
        {
            Eq("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7",
                X(Hkdf.HmacSha256(H(new string('0', 0) + string.Concat(Enumerable.Repeat("0b", 20))), U("Hi There"))), "4231 case 1");
            Eq("60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54",
                X(Hkdf.HmacSha256(Enumerable.Repeat((byte)0xaa, 131).ToArray(), U("Test Using Larger Than Block-Size Key - Hash Key First"))), "4231 case 6");
            Eq("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865",
                X(Hkdf.DeriveKey(Enumerable.Repeat((byte)0x0b, 22).ToArray(), H("000102030405060708090a0b0c"), H("f0f1f2f3f4f5f6f7f8f9"), 42)), "5869 case 1");
            Eq("8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8",
                X(Hkdf.DeriveKey(Enumerable.Repeat((byte)0x0b, 22).ToArray(), new byte[0], new byte[0], 42)), "5869 case 3");
        });
        Test("chacha20 RFC 8439 2.3.2 / 2.4.2", () =>
        {
            var key = H("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
            Eq("10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4ed2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e",
                X(ChaCha20.Block(key, 1, H("000000090000004a00000000"))), "block");
            var plain = U("Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.");
            Eq("6e2e359a2568f98041ba0728dd0d6981e97e7aec1d4360c20a27afccfd9fae0bf91b65c5524733ab8f593dabcd62b3571639d624e65152ab8f530c359f0861d807ca0dbf500d6a6156a38e088a22b65e52bc514d16ccf806818ce91ab77937365af90bbf74a35be6b40b8eedf2785e42874d",
                X(ChaCha20.Xor(key, 1, H("000000000000004a00000000"), plain)), "encryption");
        });
        Test("poly1305 RFC 8439 2.5.2 and A.3 edge cases", () =>
        {
            Eq("a8061dc1305136c6c22b8baf0c0127a9", X(Poly1305.Mac(H("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b"), U("Cryptographic Forum Research Group"))), "2.5.2");
            Eq("4541669a7eaaee61e708dc7cbcc5eb62", X(Poly1305.Mac(H("1c9240a5eb55d38af333888604f6b5f0473917c1402b80099dca5cbc207075c0"),
                U("'Twas brillig, and the slithy toves\nDid gyre and gimble in the wabe:\nAll mimsy were the borogoves,\nAnd the mome raths outgrabe."))), "#4");
            string R2 = "02000000000000000000000000000000", R1 = "01000000000000000000000000000000", Z = "00000000000000000000000000000000", F = "ffffffffffffffffffffffffffffffff";
            void P(string r, string s, string data, string tag, string what) { Eq(tag, X(Poly1305.Mac(H(r + s), H(data))), what); }
            P(R2, Z, F, "03000000000000000000000000000000", "#5");
            P(R2, F, "02000000000000000000000000000000", "03000000000000000000000000000000", "#6");
            P(R1, Z, F + "f0ffffffffffffffffffffffffffffff" + "11000000000000000000000000000000", "05000000000000000000000000000000", "#7");
            P(R1, Z, F + "fbfefefefefefefefefefefefefefefe" + "01010101010101010101010101010101", "00000000000000000000000000000000", "#8");
            P(R2, Z, "fdffffffffffffffffffffffffffffff", "faffffffffffffffffffffffffffffff", "#9");
            P("01000000000000000400000000000000", Z, "e33594d7505e43b900000000000000003394d7505e4379cd01000000000000000000000000000000000000000000000001000000000000000000000000000000", "14000000000000005500000000000000", "#10");
            P("01000000000000000400000000000000", Z, "e33594d7505e43b900000000000000003394d7505e4379cd010000000000000000000000000000000000000000000000", "13000000000000000000000000000000", "#11");
        });
        Test("aead RFC 8439 2.8.2 and A.5", () =>
        {
            var plain = U("Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.");
            var key = H("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
            var nonce = H("070000004041424344454647");
            var aad = H("50515253c0c1c2c3c4c5c6c7");
            var sealedData = ChaCha20Poly1305.Seal(key, nonce, aad, plain);
            Eq("d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc3ff4def08e4b7a9de576d26586cec64b6116"
               + "1ae10b594f09e26a7e902ecbd0600691", X(sealedData), "seal");
            Eq(X(plain), X(ChaCha20Poly1305.Open(key, nonce, aad, sealedData)), "open");
            sealedData[3] ^= 1;
            True(ChaCha20Poly1305.Open(key, nonce, aad, sealedData) == null, "tampered must not open");
            // A.5
            var k5 = H("1c9240a5eb55d38af333888604f6b5f0473917c1402b80099dca5cbc207075c0");
            var ct5 = H("64a0861575861af460f062c79be643bd5e805cfd345cf389f108670ac76c8cb24c6cfc18755d43eea09ee94e382d26b0bdb7b73c321b0100d4f03b7f355894cf332f830e710b97ce98c8a84abd0b948114ad176e008d33bd60f982b1ff37c8559797a06ef4f0ef61c186324e2b3506383606907b6a7c02b0f9f6157b53c867e4b9166c767b804d46a59b5216cde7a4e99040c5a40433225ee282a1b0a06c523eaf4534d7f83fa1155b0047718cbc546a0d072b04b3564eea1b422273f548271a0bb2316053fa76991955ebd63159434ecebb4e466dae5a1073a6727627097a1049e617d91d361094fa68f0ff77987130305beaba2eda04df997b714d6c6f2c29a6ad5cb4022b02709b"
                + "eead9d67890cbb22392336fea1851f38");
            var p5 = ChaCha20Poly1305.Open(k5, H("000000000102030405060708"), H("f33388860000000000004e91"), ct5);
            True(p5 != null && Encoding.UTF8.GetString(p5).StartsWith("Internet-Drafts are draft documents valid for a maximum of six months"), "A.5 open");
        });
    }

    // ------------------------------------------------------------ ristretto255 (RFC 9496 appendix A)

    static void Ristretto()
    {
        Test("ristretto255 A.1 multiples of the generator", () =>
        {
            string[] B =
            {
                "0000000000000000000000000000000000000000000000000000000000000000",
                "e2f2ae0a6abc4e71a884a961c500515f58e30b6aa582dd8db6a65945e08d2d76",
                "6a493210f7499cd17fecb510ae0cea23a110e8d5b901f8acadd3095c73a3b919",
                "94741f5d5d52755ece4f23f044ee27d5d1ea1e2bd196b462166b16152a9d0259",
                "da80862773358b466ffadfe0b3293ab3d9fd53c5ea6c955358f568322daf6a57",
                "e882b131016b52c1d3337080187cf768423efccbb517bb495ab812c4160ff44e",
                "f64746d3c92b13050ed8d80236a7f0007c3b3f962f5ba793d19a601ebb1df403",
                "44f53520926ec81fbd5a387845beb7df85a96a24ece18738bdcfa6a7822a176d",
                "903293d8f2287ebe10e2374dc1a53e0bc887e592699f02d077d5263cdd55601c",
                "02622ace8f7303a31cafc63f8fc48fdc16e1c8c8d234b2f0d6685282a9076031",
                "20706fd788b2720a1ed2a5dad4952b01f413bcf0e7564de8cdc816689e2db95f",
                "bce83f8ba5dd2fa572864c24ba1810f9522bc6004afe95877ac73241cafdab42",
                "e4549ee16b9aa03099ca208c67adafcafa4c3f3e4e5303de6026e3ca8ff84460",
                "aa52e000df2e16f55fb1032fc33bc42742dad6bd5a8fc0be0167436c5948501f",
                "46376b80f409b29dc2b5f6f0c52591990896e5716f41477cd30085ab7f10301e",
                "e0c418f7c8d9c4cdd7395b93ea124f3ad99021bb681dfc3302a9d99a2e53e64e",
            };
            var acc = Ristretto255.Identity;
            for (int i = 0; i < 16; i++)
            {
                Eq(B[i], X(acc.Encode()), "B[" + i + "] by addition");
                Eq(B[i], X(Ristretto255.Base.Multiply(i).Encode()), "B[" + i + "] by multiplication");
                var d = Ristretto255.Decode(H(B[i]));
                True(d != null && X(d.Encode()) == B[i], "B[" + i + "] decode/encode");
                acc = acc.Add(Ristretto255.Base);
            }
            True(Ristretto255.Base.Multiply(Ristretto255.L).IsIdentity, "l * B = identity");
        });
        Test("ristretto255 A.2 invalid encodings", () =>
        {
            string[] bad =
            {
                "00ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                "f3ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                "0100000000000000000000000000000000000000000000000000000000000000", "01ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                "ed57ffd8c914fb201471d1c3d245ce3c746fcbe63a3679d51b6a516ebebe0e20", "c34c4e1826e5d403b78e246e88aa051c36ccf0aafebffe137d148a2bf9104562",
                "c940e5a4404157cfb1628b108db051a8d439e1a421394ec4ebccb9ec92a8ac78", "47cfc5497c53dc8e61c91d17fd626ffb1c49e2bca94eed052281b510b1117a24",
                "f1c6165d33367351b0da8f6e4511010c68174a03b6581212c71c0e1d026c3c72", "87260f7a2f12495118360f02c26a470f450dadf34a413d21042b43b9d93e1309",
                "26948d35ca62e643e26a83177332e6b6afeb9d08e4268b650f1f5bbd8d81d371", "4eac077a713c57b4f4397629a4145982c661f48044dd3f96427d40b147d9742f",
                "de6a7b00deadc788eb6b6c8d20c0ae96c2f2019078fa604fee5b87d6e989ad7b", "bcab477be20861e01e4a0e295284146a510150d9817763caf1a6f4b422d67042",
                "2a292df7e32cababbd9de088d1d1abec9fc0440f637ed2fba145094dc14bea08", "f4a9e534fc0d216c44b218fa0c42d99635a0127ee2e53c712f70609649fdff22",
                "8268436f8c4126196cf64b3c7ddbda90746a378625f9813dd9b8457077256731", "2810e5cbc2cc4d4eece54f61c6f69758e289aa7ab440b3cbeaa21995c2f4232b",
                "3eb858e78f5a7254d8c9731174a94f76755fd3941c0ac93735c07ba14579630e", "a45fdc55c76448c049a1ab33f17023edfb2be3581e9c7aade8a6125215e04220",
                "d483fe813c6ba647ebbfd3ec41adca1c6130c2beeee9d9bf065c8d151c5f396e", "8a2e1d30050198c65a54483123960ccc38aef6848e1ec8f5f780e8523769ba32",
                "32888462f8b486c68ad7dd9610be5192bbeaf3b443951ac1a8118419d9fa097b", "227142501b9d4355ccba290404bde41575b037693cef1f438c47f8fbf35d1165",
                "5c37cc491da847cfeb9281d407efc41e15144c876e0170b499a96a22ed31e01e", "445425117cb8c90edcbc7c1cc0e74f747f2c1efa5630a967c64f287792a48a4b",
                "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
            };
            foreach (var b in bad) True(Ristretto255.Decode(H(b)) == null, "must reject " + b);
        });
        Test("ristretto255 A.3 element derivation", () =>
        {
            (string, string)[] v =
            {
                ("5d1be09e3d0c82fc538112490e35701979d99e06ca3e2b5b54bffe8b4dc772c14d98b696a1bbfb5ca32c436cc61c16563790306c79eaca7705668b47dffe5bb6", "3066f82a1a747d45120d1740f14358531a8f04bbffe6a819f86dfe50f44a0a46"),
                ("f116b34b8f17ceb56e8732a60d913dd10cce47a6d53bee9204be8b44f6678b270102a56902e2488c46120e9276cfe54638286b9e4b3cdb470b542d46c2068d38", "f26e5b6f7d362d2d2a94c5d0e7602cb4773c95a2e5c31a64f133189fa76ed61b"),
                ("8422e1bbdaab52938b81fd602effb6f89110e1e57208ad12d9ad767e2e25510c27140775f9337088b982d83d7fcf0b2fa1edffe51952cbe7365e95c86eaf325c", "006ccd2a9e6867e6a2c5cea83d3302cc9de128dd2a9a57dd8ee7b9d7ffe02826"),
                ("ac22415129b61427bf464e17baee8db65940c233b98afce8d17c57beeb7876c2150d15af1cb1fb824bbd14955f2b57d08d388aab431a391cfc33d5bafb5dbbaf", "f8f0c87cf237953c5890aec3998169005dae3eca1fbb04548c635953c817f92a"),
                ("165d697a1ef3d5cf3c38565beefcf88c0f282b8e7dbd28544c483432f1cec7675debea8ebb4e5fe7d6f6e5db15f15587ac4d4d4a1de7191e0c1ca6664abcc413", "ae81e7dedf20a497e10c304a765c1767a42d6e06029758d2d7e8ef7cc4c41179"),
                ("a836e6c9a9ca9f1e8d486273ad56a78c70cf18f0ce10abb1c7172ddd605d7fd2979854f47ae1ccf204a33102095b4200e5befc0465accc263175485f0e17ea5c", "e2705652ff9f5e44d3e841bf1c251cf7dddb77d140870d1ab2ed64f1a9ce8628"),
                ("2cdc11eaeb95daf01189417cdddbf95952993aa9cb9c640eb5058d09702c74622c9965a697a3b345ec24ee56335b556e677b30e6f90ac77d781064f866a3c982", "80bd07262511cdde4863f8a7434cef696750681cb9510eea557088f76d9e5065"),
                ("edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff1200000000000000000000000000000000000000000000000000000000000000", "304282791023b73128d277bdcb5c7746ef2eac08dde9f2983379cb8e5ef0517f"),
                ("edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7fffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff", "304282791023b73128d277bdcb5c7746ef2eac08dde9f2983379cb8e5ef0517f"),
                ("0000000000000000000000000000000000000000000000000000000000000080ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", "304282791023b73128d277bdcb5c7746ef2eac08dde9f2983379cb8e5ef0517f"),
                ("00000000000000000000000000000000000000000000000000000000000000001200000000000000000000000000000000000000000000000000000000000080", "304282791023b73128d277bdcb5c7746ef2eac08dde9f2983379cb8e5ef0517f"),
            };
            foreach (var (i, o) in v) Eq(o, X(Ristretto255.FromUniformBytes(H(i)).Encode()), "derive " + i.Substring(0, 8));
        });
        Test("ristretto255 A.4 sqrt_ratio_m1", () =>
        {
            void S(string u, string v, bool sq, string r)
            {
                bool w = Ristretto255.SqrtRatioM1(Bytes.FromLittleEndian(H(u)), Bytes.FromLittleEndian(H(v)), out var rr);
                True(w == sq, "was_square " + u.Substring(0, 2) + "/" + v.Substring(0, 2));
                Eq(r, X(Bytes.ToLittleEndian(rr, 32)), "r");
            }
            string z = new string('0', 64), one = "01" + new string('0', 62), two = "02" + new string('0', 62), four = "04" + new string('0', 62);
            S(z, z, true, z);
            S(z, one, true, z);
            S(one, z, false, z);
            S(two, one, false, "3c5ff1b5d8e4113b871bd052f9e7bcd0582804c266ffb2d4f4203eb07fdb7c54");
            S(four, one, true, two);
            S(one, four, true, "f6ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff3f");
        });
        Test("cpace scalar_mult_vfy refuses identity and bad points", () =>
        {
            var y = CPace.SampleScalar();
            True(CPace.ScalarMultVfy(y, new byte[32]) == null, "identity share must abort");
            True(CPace.ScalarMultVfy(y, H("0100000000000000000000000000000000000000000000000000000000000000")) == null, "non-canonical must abort");
            True(CPace.ScalarMultVfy(y, Ristretto255.Base.Encode()) != null, "generator works");
        });
    }

    // ------------------------------------------------------------ BIP-340

    static void Bip340()
    {
        Test("bip340 test-vectors.csv", () =>
        {
            var lines = File.ReadAllLines(FindUp("data/bip340.csv")).Skip(1).Where(l => l.Trim().Length > 0).ToList();
            True(lines.Count >= 15, "csv has the vectors");
            foreach (var line in lines)
            {
                var f = line.Split(',');
                string idx = f[0], sk = f[1], pk = f[2], aux = f[3], msg = f[4], sig = f[5];
                bool result = f[6] == "TRUE";
                var m = H(msg);
                if (sk.Length > 0)
                {
                    Eq(pk.ToLowerInvariant(), X(Schnorr.PublicKey(H(sk))), "pubkey #" + idx);
                    Eq(sig.ToLowerInvariant(), X(Schnorr.Sign(H(sk), m, H(aux))), "sign #" + idx);
                }
                True(Schnorr.Verify(H(pk), m, H(sig)) == result, "verify #" + idx + " expected " + result);
            }
        });
        Test("nip01 event id and signature", () =>
        {
            var sk = Schnorr.NewSecretKey();
            var pk = X(Schnorr.PublicKey(sk));
            var ev = Nostr.SignEvent(sk, pk, 1700000000, 21490, new JsonArray { new JsonArray { "x", "ab" } }, "a\"b\\c\n\t\u0001é✓");
            var expectText = "[0,\"" + pk + "\",1700000000,21490,[[\"x\",\"ab\"]],\"a\\\"b\\\\c\\n\\t\\u0001é✓\"]";
            Eq(X(Sha256.Hash(U(expectText))), ev["id"].AsString, "id");
            True(Schnorr.Verify(H(pk), H(ev["id"].AsString), H(ev["sig"].AsString)), "sig verifies");
        });
    }

    // ------------------------------------------------------------ vectors/atyha-v1.json

    static void Vectors()
    {
        Test("atyha-v1.json", () =>
        {
            var root = JsonObject.Parse(File.ReadAllText(FindUp("vectors/atyha-v1.json")));
            True(root != null, "vectors parse");
            var lv = root["lv_cat"].AsObject;
            Eq(lv["hex"].AsString, X(Lv.Cat(lv["args"].AsArray.Select(a => U(a.AsString)).ToArray())), "lv_cat");
            foreach (var p in root["parse"].AsArray)
            {
                var o = p.AsObject;
                var want = o["canonical"].AsString; // null for JSON null
                Eq(want ?? "(null)", RoomCode.Parse(o["text"].AsString) ?? "(null)", "parse '" + o["text"].AsString + "'");
            }
            int cases = 0;
            foreach (var cv in root["cases"].AsArray)
            {
                var c = cv.AsObject;
                string S(string k) => c[k].AsString;
                string app = S("app"), code = S("code"), pw = S("password");
                var sid = H(S("sid"));
                Eq(S("topic"), Protocol.Topic(app, code), "topic");
                var prs = Protocol.Prs(code, pw);
                var ci = Protocol.Ci(app);
                Eq(S("prs"), X(prs), "prs");
                Eq(S("ci"), X(ci), "ci");
                Eq(S("sid_b64u"), B64u.Encode(sid), "sid_b64u");
                Eq(S("generator_string"), X(CPace.GeneratorString(prs, ci, sid)), "generator_string");
                Eq(S("g"), X(CPace.CalculateGenerator(prs, ci, sid).Encode()), "g");
                var A = Protocol.JoinerStart(app, code, pw, sid, H(S("ya")));
                Eq(S("Ya"), X(A.Y), "Ya");
                True(Protocol.HostRespond(app, code, pw, sid, A.Y, out var Yb, out var hk, H(S("yb"))), "host respond");
                Eq(S("Yb"), X(Yb), "Yb");
                Eq(S("K"), X(CPace.ScalarMultVfy(H(S("ya")), Yb)), "K");
                Eq(S("K"), X(CPace.ScalarMultVfy(H(S("yb")), A.Y)), "K (host side)");
                Eq(S("ISK"), X(CPace.Isk(sid, H(S("K")), A.Y, new byte[0], Yb, new byte[0])), "ISK");
                var jk = Protocol.JoinerFinish(A, sid, Yb);
                Eq(S("k_hj"), X(jk.HostToJoiner), "k_hj");
                Eq(S("k_jh"), X(jk.JoinerToHost), "k_jh");
                Eq(S("k_hj"), X(hk.HostToJoiner), "k_hj host");
                foreach (var sv in c["sealed"].AsArray)
                {
                    var s = sv.AsObject;
                    var key = s["key"].AsString == "k_hj" ? jk.HostToJoiner : jk.JoinerToHost;
                    int n = (int)s["n"].AsNumber;
                    string t = s["t"].AsString, plain = s["plaintext"].AsString;
                    // our writer reproduces the compact plaintext from its parse
                    var obj = JsonObject.Parse(plain);
                    Eq(plain, JsonWriter.Write(obj), "writer round trip " + t);
                    Eq(s["c_b64u"].AsString, Protocol.Seal(key, n, t, sid, obj), "seal " + t + " pw='" + pw + "'");
                    var opened = Protocol.Open(key, n, t, sid, s["c_b64u"].AsString);
                    Eq(plain, opened?.ToString(), "open " + t);
                    True(Protocol.Open(key, n ^ 1, t, sid, s["c_b64u"].AsString) == null, "other number must not open");
                    True(Protocol.Open(key, n, t == "answer" ? "reject" : "answer", sid, s["c_b64u"].AsString) == null, "other type must not open");
                }
                cases++;
            }
            True(cases == 3, "3 cases");
        });
    }

    // ------------------------------------------------------------ codes, b64u, json, messages

    static void Misc()
    {
        Test("room codes", () =>
        {
            for (int i = 0; i < 200; i++)
            {
                var c = RoomCode.Generate();
                Eq(c, RoomCode.Parse(RoomCode.Display(c)), "generated code parses");
            }
            Eq("HK4M-7TRW", RoomCode.Display("HK4M7TRW"), "display");
            Eq("HK4M7TRW", RoomCode.Parse("my-app+1.x://hk4m-7trw"), "scheme with + . -");
        });
        Test("app id is 1..64 UTF-8 bytes", () =>
        {
            Protocol.CheckApp(new string('a', 64));
            foreach (var bad in new[] { null, "", new string('a', 65), new string('é', 33) })
            {
                bool threw = false;
                try { Protocol.CheckApp(bad); } catch (ArgumentException) { threw = true; }
                True(threw, "refuses app of " + (bad == null ? "null" : bad.Length + " chars"));
            }
            bool hostThrew = false;
            try { new Host(new HostOptions { App = "", OnOffer = o => null }); } catch (ArgumentException) { hostThrew = true; }
            True(hostThrew, "Host refuses an empty app");
        });
        Test("unity package carries the same core sources (tools/sync-unity.sh)", () =>
        {
            var core = Path.GetDirectoryName(FindUp("Atyha/Atyha.csproj"));
            var pkg = Path.Combine(Path.GetDirectoryName(core), "unity/com.ngspades.atyha/Runtime/Core");
            var files = System.IO.Directory.GetFiles(core, "*.cs", SearchOption.AllDirectories).Where(f => !f.Contains("/obj/") && !f.Contains("/bin/")).ToList();
            True(files.Count > 5, "core sources found");
            foreach (var f in files)
            {
                var rel = Path.GetRelativePath(core, f);
                var copy = Path.Combine(pkg, rel);
                True(File.Exists(copy) && File.ReadAllText(copy) == File.ReadAllText(f), "out of date in the package: " + rel);
            }
            True(System.IO.Directory.GetFiles(pkg, "*.cs", SearchOption.AllDirectories).Length == files.Count, "no stale files in the package");
        });
        Test("b64u strict", () =>
        {
            Eq("ABEiM0RVZneImaq7zN3u_w", B64u.Encode(H("00112233445566778899aabbccddeeff")), "encode");
            True(B64u.Decode("ABEiM0RVZneImaq7zN3u_w==") == null, "padding refused");
            True(B64u.Decode("ABEiM0RVZneImaq7zN3u_x") == null, "non-zero trailing bits refused");
            True(B64u.Decode("AB+i") == null, "+ refused");
            True(B64u.Decode("A") == null, "length 1 mod 4 refused");
            Eq("", X(B64u.Decode("")), "empty");
            var rnd = new Random(2);
            for (int n = 0; n < 40; n++)
            {
                var b = new byte[n];
                rnd.NextBytes(b);
                Eq(X(b), X(B64u.Decode(B64u.Encode(b))), "round trip " + n);
                Eq(Convert.ToBase64String(b).TrimEnd('=').Replace('+', '-').Replace('/', '_'), B64u.Encode(b), "vs Convert " + n);
            }
        });
        Test("json reader/writer", () =>
        {
            var v = JsonValue.Parse("{\"a\":[1,2.5,-3e-7,true,false,null,\"\\u00e9\\ud83d\\ude00\\n\"],\"b\":{}}");
            Eq("{\"a\":[1,2.5,-3e-7,true,false,null,\"é😀\\n\"],\"b\":{}}", v.ToString(), "round trip");
            True(JsonValue.Parse("{\"a\":1,}") == null, "trailing comma refused");
            True(JsonValue.Parse("[01]") == null, "leading zero refused");
            True(JsonValue.Parse("\"\u0001\"") == null, "raw control char refused");
            True(JsonValue.Parse("1 2") == null, "trailing garbage refused");
            Eq("\"\\ud800\"", new JsonString("\ud800").ToString(), "lone surrogate escaped like JSON.stringify");
        });
        Test("message parsing (spec section 6)", () =>
        {
            string id = B64u.Encode(new byte[16]), Y = B64u.Encode(new byte[32]);
            True(Message.Parse($"{{\"v\":1,\"t\":\"hello\",\"sid\":\"{id}\",\"from\":\"{id}\",\"Y\":\"{Y}\",\"extra\":5}}") != null, "hello with unknown field");
            True(Message.Parse($"{{\"v\":2,\"t\":\"hello\",\"sid\":\"{id}\",\"from\":\"{id}\",\"Y\":\"{Y}\"}}") == null, "v 2");
            True(Message.Parse($"{{\"v\":1,\"t\":\"pake\",\"sid\":\"{id}\",\"from\":\"{id}\",\"Y\":\"{Y}\",\"c\":\"AA\"}}") == null, "pake without to");
            True(Message.Parse($"{{\"v\":1,\"t\":\"offer\",\"sid\":\"{id}\",\"from\":\"{id}\",\"to\":\"{id}\",\"c\":7}}") == null, "c not a string");
            True(Message.Parse($"{{\"v\":1,\"t\":\"hello\",\"sid\":\"{id}x\",\"from\":\"{id}\",\"Y\":\"{Y}\"}}") == null, "sid not 16 bytes");
            True(Message.Parse($"{{\"v\":1,\"t\":\"nope\",\"sid\":\"{id}\",\"from\":\"{id}\"}}") == null, "unknown t");
        });
    }

    // ------------------------------------------------------------ sessions over the in-memory bus

    static Task<string> Offer(IList<IceServer> ice, JsonObject meta) { return Task.FromResult("v=0\r\nfake offer\r\n"); }

    static Host MakeHost(MemoryHub hub, string password, Func<OfferInfo, Task<OfferReply>> onOffer = null, int budget = 20, string app = "test-app")
    {
        return new Host(new HostOptions
        {
            App = app,
            Password = password,
            Bus = hub.Factory,
            HelloBudget = budget,
            Ice = new[] { new IceServer("stun:stun.example.org:3478") },
            Meta = new JsonObject { { "name", "test host" } },
            OnOffer = onOffer ?? (o => Task.FromResult(OfferReply.Answer("answer to " + o.Sdp.Length + " " + o.Meta?["player"]?.AsString))),
        });
    }

    static Task<Joined> Join(MemoryHub hub, string code, string password, string app = "test-app", int timeout = 25_000, CancellationToken ct = default, List<IceServer> gotIce = null)
    {
        return Joiner.JoinAsync(new JoinOptions
        {
            App = app,
            Code = code,
            Password = password,
            Bus = hub.Factory,
            TimeoutMs = timeout,
            Meta = new JsonObject { { "player", "p1" } },
            MakeOffer = (ice, meta) => { if (gotIce != null && ice != null) gotIce.AddRange(ice); return Offer(ice, meta); },
        }, ct);
    }

    static async Task<JoinErrorCode> Fails(Task<Joined> t)
    {
        try { await t; }
        catch (JoinException e) { return e.Code; }
        throw new Exception("the join should have failed");
    }

    static void Sessions()
    {
        TestAsync("session: no password", async () =>
        {
            var hub = new MemoryHub();
            using (var host = MakeHost(hub, ""))
            {
                var ice = new List<IceServer>();
                var j = await Join(hub, RoomCode.Display(host.Code).ToLowerInvariant(), null, gotIce: ice);
                Eq("answer to 17 p1", j.Sdp, "answer");
                Eq("test host", j.HostMeta["name"].AsString, "host meta");
                Eq("stun:stun.example.org:3478", ice.Single().Urls[0], "host ice reaches the joiner");
            }
        });
        TestAsync("session: right password", async () =>
        {
            var hub = new MemoryHub();
            using (var host = MakeHost(hub, "senha com acentuação ✓"))
                Eq("answer to 17 p1", (await Join(hub, host.Code, "senha com acentuação ✓")).Sdp, "answer");
        });
        TestAsync("session: wrong password -> wrong_password (~4 s)", async () =>
        {
            var hub = new MemoryHub();
            using (var host = MakeHost(hub, "123"))
            {
                var sw = Stopwatch.StartNew();
                Eq("WrongPassword", (await Fails(Join(hub, host.Code, "124"))).ToString(), "code");
                True(sw.ElapsedMilliseconds >= 3900 && sw.ElapsedMilliseconds < 8000, "after about 4 s, took " + sw.ElapsedMilliseconds);
            }
        });
        TestAsync("session: password room, empty password -> wrong_password", async () =>
        {
            var hub = new MemoryHub();
            using (var host = MakeHost(hub, "123"))
                Eq("WrongPassword", (await Fails(Join(hub, host.Code, ""))).ToString(), "code");
        });
        TestAsync("session: other app -> no_room", async () =>
        {
            var hub = new MemoryHub();
            using (var host = MakeHost(hub, ""))
                Eq("NoRoom", (await Fails(Join(hub, host.Code, "", app: "other-app", timeout: 2500))).ToString(), "code");
        });
        TestAsync("session: reject with reason", async () =>
        {
            var hub = new MemoryHub();
            using (var host = MakeHost(hub, "", o => Task.FromResult(OfferReply.Reject("server full"))))
            {
                try { await Join(hub, host.Code, ""); throw new Exception("should be rejected"); }
                catch (JoinException e)
                {
                    Eq("rejected", e.CodeName, "code");
                    Eq("server full", e.Message, "reason");
                }
            }
        });
        TestAsync("session: async OnOffer that throws -> rejected", async () =>
        {
            var hub = new MemoryHub();
            using (var host = MakeHost(hub, "", async o => { await Task.Delay(50); throw new InvalidOperationException("boom"); }))
                Eq("Rejected", (await Fails(Join(hub, host.Code, ""))).ToString(), "code");
        });
        TestAsync("session: hello budget", async () =>
        {
            var hub = new MemoryHub();
            using (var host = MakeHost(hub, "", budget: 2))
            {
                var a = Join(hub, host.Code, "", timeout: 3000);
                var b = Join(hub, host.Code, "", timeout: 3000);
                await Task.WhenAll(a, b);
                Eq("NoRoom", (await Fails(Join(hub, host.Code, "", timeout: 3000))).ToString(), "third joiner is over the budget");
            }
        });
        TestAsync("session: bad code, cancel", async () =>
        {
            var hub = new MemoryHub();
            Eq("BadCode", (await Fails(Join(hub, "HK4M-7TR0", ""))).ToString(), "bad code");
            var cts = new CancellationTokenSource(300);
            var sw = Stopwatch.StartNew();
            Eq("Cancelled", (await Fails(Join(hub, "HK4M-7TRW", "", ct: cts.Token))).ToString(), "cancelled");
            True(sw.ElapsedMilliseconds < 2000, "cancel is prompt");
        });
        TestAsync("session: many joiners, one host", async () =>
        {
            var hub = new MemoryHub();
            using (var host = MakeHost(hub, "pw"))
            {
                var all = Enumerable.Range(0, 8).Select(_ => Join(hub, host.Code, "pw")).ToArray();
                await Task.WhenAll(all);
            }
        });
        TestAsync("session: manual loop pumped by the caller", async () =>
        {
            var hub = new MemoryHub();
            var loop = new AtyhaLoop();
            int thread = Environment.CurrentManagedThreadId;
            bool offerOnPump = false;
            var pumpThread = new Thread(() => { while (true) { loop.Update(); Thread.Sleep(5); } }) { IsBackground = true };
            pumpThread.Start();
            var host = new Host(new HostOptions
            {
                App = "loop-app", Bus = hub.Factory, Loop = loop,
                OnOffer = o => { offerOnPump = Thread.CurrentThread == pumpThread; return Task.FromResult(OfferReply.Answer("ok")); },
            });
            var j = await Joiner.JoinAsync(new JoinOptions { App = "loop-app", Code = host.Code, Bus = hub.Factory, Loop = loop, MakeOffer = Offer });
            host.Close();
            Eq("ok", j.Sdp, "answer");
            True(offerOnPump, "OnOffer ran on the thread that pumps the loop");
        });
    }

    // ------------------------------------------------------------ directory (spec section 11)

    sealed class FakeDir : IDirBus
    {
        public DirHandlers H;
        public readonly List<(string content, int pow)> Published = new List<(string, int)>();
        public bool Closed;

        public void Publish(string content, int powTarget) { Published.Add((content, powTarget)); }
        public void Close() { Closed = true; }

        public void Deliver(string content, string pubkey, long createdAt, string id)
        {
            H.Message(content, new EventInfo { Id = id, Pubkey = pubkey, CreatedAt = createdAt, Pow = Pow.LeadingZeroBits(id) });
        }
    }

    sealed class ManualClock { public DateTimeOffset Now = DateTimeOffset.FromUnixTimeSeconds(1_764_547_200); }

    /// <summary>a 32-byte id, lower-case hex, with exactly `bits` leading zero bits</summary>
    static string IdWithBits(int bits, int salt)
    {
        var b = new byte[32];
        for (int i = 0; i < 32; i++) b[i] = (byte)(salt * 31 + i * 7 + 1);
        for (int i = 0; i < bits / 8; i++) b[i] = 0;
        int r = bits % 8;
        b[bits / 8] = (byte)((b[bits / 8] & (0xFF >> r)) | (0x80 >> r));
        return X(b);
    }

    static string Emoji(int n) { return string.Concat(Enumerable.Repeat("\U0001F600", n)); }

    static string PubkeyOf(int i) { return X(Sha256.Hash(U("pubkey " + i))); }

    static string CodeOf(int i)
    {
        var sb = new StringBuilder();
        for (int k = 0; k < 8; k++) { sb.Insert(0, RoomCode.Alphabet[i % 25]); i /= 25; }
        return sb.ToString();
    }

    static (Lister lister, FakeDir fake, AtyhaLoop loop, ManualClock clock) ListerFixture(int minPow = 8, Action onChange = null)
    {
        var loop = new AtyhaLoop();
        var fake = new FakeDir();
        var clock = new ManualClock();
        var lister = Atyha.Directory.List(new ListOptions
        {
            App = "dir-test", MinPow = minPow, Loop = loop, Clock = () => clock.Now, OnChange = onChange,
            Bus = (t, h, l) => { fake.H = h; return fake; },
        });
        loop.Update(); // the subscription is made on the loop
        return (lister, fake, loop, clock);
    }

    static void RoomEv(FakeDir f, ManualClock c, string pk, string code, string name, int n, int max, bool pw, int pow, int salt = 1, long? createdAt = null)
    {
        f.Deliver(Atyha.Directory.RoomJson(code, name, n, max, pw), pk, createdAt ?? c.Now.ToUnixTimeSeconds(), IdWithBits(pow, salt));
    }

    static bool Flag(JsonValue v) { return ((JsonBool)v).Value; }

    static JsonObject DirVectors()
    {
        return JsonObject.Parse(File.ReadAllText(FindUp("vectors/atyha-v1.json")))["directory"].AsObject;
    }

    static readonly long ScenarioBase = 1_764_547_200;

    /// <summary>runs one lister scenario of vectors directory.scenarios: events at their `at`, checks after them</summary>
    static void RunScenario(JsonObject sc)
    {
        var loop = new AtyhaLoop();
        var fake = new FakeDir();
        var clock = new ManualClock { Now = DateTimeOffset.FromUnixTimeSeconds(ScenarioBase) };
        var lister = Atyha.Directory.List(new ListOptions
        {
            App = "dir-vectors", MinPow = (int)sc["min_pow"].AsNumber, Loop = loop, Clock = () => clock.Now,
            Bus = (t, h, l) => { fake.H = h; return fake; },
        });
        loop.Update();
        var events = sc["events"].AsArray;
        int next = 0;
        void At(long ms) { clock.Now = DateTimeOffset.FromUnixTimeMilliseconds(ScenarioBase * 1000 + ms); }
        void DeliverUpTo(long ms)
        {
            while (next < events.Count && (long)events[next].AsObject["at"].AsNumber <= ms)
            {
                var e = events[next].AsObject;
                At((long)e["at"].AsNumber);
                long createdAt = clock.Now.ToUnixTimeSeconds() + (long)e["offset"].AsNumber;
                fake.Deliver(e["text"].AsString, e["pubkey"].AsString, createdAt, IdWithBits((int)e["pow"].AsNumber, next + 1));
                next++;
            }
        }
        foreach (var cv in sc["checks"].AsArray)
        {
            var c = cv.AsObject;
            long at = (long)c["at"].AsNumber;
            DeliverUpTo(at);
            At(at);
            var rooms = lister.Rooms;
            string where = "check at " + at + " ";
            if (c["rooms"] != null)
            {
                var want = c["rooms"].AsArray;
                Eq(want.Count.ToString(), rooms.Count.ToString(), where + "count of rooms");
                for (int i = 0; i < want.Count; i++)
                {
                    var w = want[i].AsObject;
                    var g = rooms[i];
                    Eq(w["code"].AsString, g.Code, where + "code");
                    if (w["name"] != null) Eq(w["name"].AsString, g.Name, where + "name of " + g.Code);
                    Eq(((int)w["players"].AsNumber).ToString(), g.Players.ToString(), where + "players of " + g.Code);
                    Eq(((int)w["max"].AsNumber).ToString(), g.Max.ToString(), where + "max of " + g.Code);
                    Eq(Flag(w["password"]).ToString(), g.Password.ToString(), where + "password of " + g.Code);
                    Eq(((int)w["pow"].AsNumber).ToString(), g.Pow.ToString(), where + "pow of " + g.Code);
                }
            }
            if (c["count"] != null) Eq(((int)c["count"].AsNumber).ToString(), rooms.Count.ToString(), where + "count");
            if (c["has"] != null)
                foreach (var code in c["has"].AsArray)
                    True(rooms.Any(r => r.Code == code.AsString), where + "has " + code.AsString);
            if (c["missing"] != null)
                foreach (var code in c["missing"].AsArray)
                    True(!rooms.Any(r => r.Code == code.AsString), where + "missing " + code.AsString);
        }
        DeliverUpTo(long.MaxValue);
        lister.Dispose();
        loop.Dispose();
    }

    static void DirectoryVectorTests()
    {
        Test("directory vectors: every parse case", () =>
        {
            var parse = DirVectors()["parse"].AsArray;
            True(parse.Count > 0, "there are parse cases");
            foreach (var pv in parse)
            {
                var p = pv.AsObject;
                string text = p["text"].AsString;
                bool valid = Flag(p["valid"]);
                bool got = Atyha.Directory.ParseMessage(text) != null;
                True(got == valid, $"parse \"{text}\" ({p["note"].AsString}): expected valid={valid}");
            }
        });
        Test("directory vectors: listing_valid are accepted by the host", () =>
        {
            var hub = new MemoryHub();
            foreach (var lv in DirVectors()["listing_valid"].AsArray)
            {
                var l = lv.AsObject;
                var host = new Host(new HostOptions
                {
                    App = "dir-vectors", Bus = hub.Factory, Loop = new AtyhaLoop(), OnOffer = o => Task.FromResult(OfferReply.Answer("x")),
                    Listed = new ListingOptions
                    {
                        Name = l["name"].AsString, Players = (int)l["players"].AsNumber, Max = (int)l["max"].AsNumber,
                        Pow = (int)l["pow"].AsNumber, DirBus = hub.DirFactory,
                    },
                });
                host.Close();
            }
        });
        Test("directory vectors: listing_invalid throw ArgumentException (never clamped)", () =>
        {
            var hub = new MemoryHub();
            foreach (var lv in DirVectors()["listing_invalid"].AsArray)
            {
                var l = lv.AsObject;
                string note = l["note"].AsString;
                bool threw = false;
                try
                {
                    var host = new Host(new HostOptions
                    {
                        App = "dir-vectors", Bus = hub.Factory, Loop = new AtyhaLoop(), OnOffer = o => Task.FromResult(OfferReply.Answer("x")),
                        Listed = new ListingOptions
                        {
                            Name = l["name"].AsString, Players = (int)l["players"].AsNumber, Max = (int)l["max"].AsNumber,
                            Pow = (int)l["pow"].AsNumber, DirBus = hub.DirFactory,
                        },
                    });
                    host.Close();
                }
                catch (ArgumentException) { threw = true; }
                True(threw, "listing refused: " + note);
            }
        });
        Test("directory vectors: every scenario through the lister", () =>
        {
            var scenarios = DirVectors()["scenarios"].AsArray;
            True(scenarios.Count > 0, "there are scenarios");
            foreach (var sv in scenarios)
            {
                var sc = sv.AsObject;
                try { RunScenario(sc); }
                catch (Exception e) { throw new Exception("scenario \"" + sc["name"].AsString + "\": " + e.Message, e); }
            }
        });
    }

    static void DirectoryTests()
    {
        Test("directory: topic, messages and proof of work of the vectors", () =>
        {
            var d = JsonObject.Parse(File.ReadAllText(FindUp("vectors/atyha-v1.json")))["directory"].AsObject;
            string app = d["app"].AsString;
            Eq(d["dirtopic"].AsString, Atyha.Directory.TopicOf(app), "dirtopic");
            var msgs = d["messages"].AsArray;
            Eq(msgs[0].AsString, Atyha.Directory.RoomJson("HK4M7TRW", "Sala do Gustavo", 1, 2, false), "room message");
            Eq(msgs[1].AsString, Atyha.Directory.GoneJson("HK4M7TRW"), "gone message");
            Eq(msgs[2].AsString, Atyha.Directory.LsJson(), "ls message");
            var pow = d["pow"].AsObject;
            var tags = (JsonArray)pow["tags"];
            string pk = pow["pubkey"].AsString, content = pow["content"].AsString, id = pow["id"].AsString;
            long created = (long)pow["created_at"].AsNumber;
            Eq(id, Pow.EventId(pk, created, 21490, tags, content), "event id");
            Eq("16", ((JsonArray)tags[1])[2].AsString, "target tag");
            Eq("16", pow["bits"].AsNumber.ToString(), "bits");
            Eq("16868", ((JsonArray)tags[1])[1].AsString, "nonce tag");
            Eq(id, Pow.Mine(pk, created, d["dirtopic"].AsString, content, 16, out long nonce), "mined id");
            True(nonce == 16868, "smallest nonce from 0 is 16868, got " + nonce);
            Eq("16", Pow.LeadingZeroBits(id).ToString(), "leading zero bits of the id");
            var below = d["pow_below"].AsObject;
            Eq("1", Pow.LeadingZeroBits(below["id"].AsString).ToString(), "pow_below bits");
            Eq("0", Pow.LeadingZeroBits("ffff").ToString(), "no zero bits");
            Eq("15", Pow.LeadingZeroBits("0001").ToString(), "0001 has 15");
            Eq("4", Pow.LeadingZeroBits("0f").ToString(), "0f has 4");
            Eq("0", Pow.LeadingZeroBits("zz").ToString(), "not hex");
            Eq("16", Pow.LeadingZeroBits(H(id)).ToString(), "bytes overload");
        });
        Test("directory: a pow_below event is refused at minimum 16 bits", () =>
        {
            var d = JsonObject.Parse(File.ReadAllText(FindUp("vectors/atyha-v1.json")))["directory"].AsObject;
            var pow = d["pow"].AsObject;
            var (lister, fake, loop, clock) = ListerFixture(minPow: 16);
            fake.Deliver(d["messages"].AsArray[0].AsString, pow["pubkey"].AsString, clock.Now.ToUnixTimeSeconds(), d["pow_below"].AsObject["id"].AsString);
            True(lister.Rooms.Count == 0, "1 bit is refused");
            fake.Deliver(d["messages"].AsArray[0].AsString, pow["pubkey"].AsString, clock.Now.ToUnixTimeSeconds(), pow["id"].AsString);
            True(lister.Rooms.Count == 1, "16 bits is listed");
            lister.Dispose();
        });
        Test("directory: strict parse of valid and invalid messages", () =>
        {
            string Room(string code = "HK4M7TRW", string name = "Sala", string n = "1", string max = "2", string pw = "false", string v = "1", string t = "room")
                => "{\"v\":" + v + ",\"t\":\"" + t + "\",\"code\":\"" + code + "\",\"name\":\"" + name + "\",\"n\":" + n + ",\"max\":" + max + ",\"pw\":" + pw + "}";
            True(Atyha.Directory.ParseMessage(Room()) != null, "a valid room");
            var m = Atyha.Directory.ParseMessage(Room(name: "", n: "0", max: "255"));
            True(m != null && m.Name == "" && m.N == 0 && m.Max == 255, "empty name, 0 players, max 255");
            True(Atyha.Directory.ParseMessage(Room(n: "2", max: "2", pw: "true")).Pw, "full and with a password");
            True(Atyha.Directory.ParseMessage(Room(name: Emoji(32))) != null, "32 emoji are 32 code points");
            True(Atyha.Directory.ParseMessage("{\"v\":1,\"t\":\"ls\",\"extra\":[1]}") != null, "ls with an unknown field");
            True(Atyha.Directory.ParseMessage("{\"t\":\"room\",\"v\":1,\"pw\":false,\"max\":2,\"n\":1,\"name\":\"x\",\"code\":\"HK4M7TRW\",\"x\":0}") != null, "any order");
            True(Atyha.Directory.ParseMessage("{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M7TRW\"}") != null, "gone");
            var bad = new[]
            {
                Room(code: "hk4m7trw"), Room(code: "HK4M-7TRW"), Room(code: "HK4M7TR"), Room(code: "HK4M7TRWW"),
                Room(code: "HK4M7TRI"), Room(code: "HK4M7TR0"),
                Room(n: "3"), Room(max: "0"), Room(max: "256"), Room(max: "1.5"), Room(n: "-1"), Room(n: "1.5"),
                Room(n: "\"1\""), Room(pw: "1"), Room(pw: "\"false\""), Room(pw: "null"),
                Room(name: "a\\u0007b"), Room(name: "a\\nb"), Room(name: new string('a', 33)),
                Room(name: Emoji(33)), Room(name: "\\ud83d"),
                Room(v: "2"), Room(v: "\"1\""), Room(t: "join"), Room(t: "Room"),
                "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":1,\"max\":2}",
                "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":1,\"pw\":false}",
                "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"n\":1,\"max\":2,\"pw\":false}",
                "{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M7TR\"}", "{\"v\":1,\"t\":\"gone\"}",
                "{\"v\":1,\"t\":\"ls\"", "[1]", "null", "", "{\"v\":true,\"t\":\"ls\"}",
            };
            foreach (var text in bad) True(Atyha.Directory.ParseMessage(text) == null, "refused: " + text);
            True(!Atyha.Directory.IsValidName("a\u0085b"), "C1 control refused");
            True(Atyha.Directory.IsValidName("Sala do Gustavo é✓"), "accents and check mark allowed");
        });
        Test("directory: the writers emit the spec's compact fields in order", () =>
        {
            Eq("{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"a \\\"q\\\"\",\"n\":0,\"max\":4,\"pw\":true}",
                Atyha.Directory.RoomJson("HK4M7TRW", "a \"q\"", 0, 4, true), "room");
            Eq("{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M7TRW\"}", Atyha.Directory.GoneJson("HK4M7TRW"), "gone");
            Eq("{\"v\":1,\"t\":\"ls\"}", Atyha.Directory.LsJson(), "ls");
            Eq("333187bbf95aae105041094b416a3b9d2f65d153c05482c9051e9fe098754d3d", Atyha.Directory.TopicOf("ngspades"), "topic");
            True(Atyha.Directory.TopicOf("ngspades") != Protocol.Topic("ngspades", "HK4M7TRW"), "not a room topic");
            bool threw = false;
            try { Atyha.Directory.TopicOf(""); } catch (ArgumentException) { threw = true; }
            True(threw, "empty app refused");
        });
        Test("directory: lister, first seen wins and gone only from the same key", () =>
        {
            int changes = 0;
            var (lister, f, loop, c) = ListerFixture(onChange: () => changes++);
            RoomEv(f, c, PubkeyOf(1), "HK4M7TRW", "first", 1, 4, false, 8, 1);
            RoomEv(f, c, PubkeyOf(2), "HK4M7TRW", "impostor", 2, 4, false, 12, 2);
            Eq("first", lister.Rooms[0].Name, "first seen wins");
            Eq("1", lister.Rooms[0].Players.ToString(), "players of the first");
            RoomEv(f, c, PubkeyOf(1), "HK4M7TRW", "renamed", 3, 4, true, 9, 3);
            var e = lister.Rooms[0];
            Eq("renamed", e.Name, "same key replaces");
            Eq("3", e.Players.ToString(), "players replaced");
            True(e.Password && e.Pow == 9, "pw and pow replaced");
            f.Deliver(Atyha.Directory.GoneJson("HK4M7TRW"), PubkeyOf(2), c.Now.ToUnixTimeSeconds(), IdWithBits(8, 4));
            Eq("1", lister.Rooms.Count.ToString(), "gone from another key is ignored");
            f.Deliver(Atyha.Directory.GoneJson("HK4M7TRW"), PubkeyOf(1), c.Now.ToUnixTimeSeconds(), IdWithBits(8, 5));
            Eq("0", lister.Rooms.Count.ToString(), "gone from the same key removes it");
            True(changes >= 3, "OnChange ran for the changes, " + changes);
            lister.Dispose();
        });
        Test("directory: lister, the minimum pow, skew and the ask", () =>
        {
            var (lister, f, loop, c) = ListerFixture(minPow: 8);
            RoomEv(f, c, PubkeyOf(1), "HK4M7TRW", "low", 1, 2, false, 7, 1);
            True(lister.Rooms.Count == 0, "7 bits under a minimum of 8");
            RoomEv(f, c, PubkeyOf(1), "HK4M7TRW", "ok", 1, 2, false, 8, 2);
            True(lister.Rooms.Count == 1, "8 bits");
            RoomEv(f, c, PubkeyOf(1), "HK4M7TRX", "late", 1, 2, false, 8, 3, c.Now.ToUnixTimeSeconds() - 61);
            RoomEv(f, c, PubkeyOf(1), "HK4M7TRY", "early", 1, 2, false, 8, 4, c.Now.ToUnixTimeSeconds() + 61);
            True(lister.Rooms.Count == 1, "created_at 61 s off is refused");
            RoomEv(f, c, PubkeyOf(1), "HK4M7TRY", "near", 1, 2, false, 8, 5, c.Now.ToUnixTimeSeconds() - 59);
            True(lister.Rooms.Count == 2, "59 s is fine");
            True(f.Published.Count == 0, "nothing sent before the subscription is ready");
            f.H.Ready();
            True(f.Published.Count == 1 && f.Published[0].content == Atyha.Directory.LsJson() && f.Published[0].pow == 0, "ls when ready");
            lister.Dispose();
            loop.Update();
            True(f.Closed, "dispose closes the subscription");
        });
        Test("directory: lister, expiry 75 s after the last room", () =>
        {
            var (lister, f, loop, c) = ListerFixture();
            RoomEv(f, c, PubkeyOf(1), "HK4M7TRW", "a", 1, 2, false, 8, 1);
            c.Now = c.Now.AddSeconds(74);
            True(lister.Rooms.Count == 1, "at 74 s it is listed");
            c.Now = c.Now.AddSeconds(1);
            True(lister.Rooms.Count == 0, "at 75 s it is gone");
            RoomEv(f, c, PubkeyOf(1), "HK4M7TRW", "b", 1, 2, false, 8, 2);
            c.Now = c.Now.AddSeconds(60);
            RoomEv(f, c, PubkeyOf(1), "HK4M7TRW", "b", 1, 2, false, 8, 3);
            c.Now = c.Now.AddSeconds(74);
            True(lister.Rooms.Count == 1, "a new room at 60 s extends the life");
            c.Now = c.Now.AddSeconds(1);
            True(lister.Rooms.Count == 0, "and ends 75 s after it");
            RoomEv(f, c, PubkeyOf(2), "HK4M7TRW", "other", 1, 2, false, 8, 4);
            True(lister.Rooms.Count == 1, "an expired code is free for another key");
            lister.Dispose();
        });
        Test("directory: lister, at most 4 per key", () =>
        {
            var (lister, f, loop, c) = ListerFixture();
            for (int i = 0; i < 5; i++) RoomEv(f, c, PubkeyOf(1), CodeOf(i), "r" + i, 1, 2, false, 8, i + 1);
            Eq("4", lister.Rooms.Count.ToString(), "the fifth is ignored");
            lister.Dispose();
        });
        Test("directory: lister, 256 entries; eviction only by a higher pow", () =>
        {
            var (lister, f, loop, c) = ListerFixture();
            for (int i = 0; i < 256; i++) RoomEv(f, c, PubkeyOf(i / 4), CodeOf(i), "r", 1, 2, false, 8, i + 1);
            Eq("256", lister.Rooms.Count.ToString(), "full");
            RoomEv(f, c, PubkeyOf(100), CodeOf(300), "same pow", 1, 2, false, 8, 400);
            Eq("256", lister.Rooms.Count.ToString(), "an equal pow does not evict");
            True(!Array.Exists(lister.Rooms.ToArray(), e => e.Code == CodeOf(300)), "the newcomer is ignored");
            RoomEv(f, c, PubkeyOf(100), CodeOf(300), "more pow", 1, 2, false, 9, 401);
            var rooms = lister.Rooms;
            Eq("256", rooms.Count.ToString(), "still 256");
            True(Array.Exists(rooms.ToArray(), e => e.Code == CodeOf(300) && e.Pow == 9), "the higher pow is in");
            Eq("255", rooms.Count(e => e.Pow == 8).ToString(), "one of the pow 8 entries went");
            lister.Dispose();
        });
        Test("directory: lister, eviction takes the oldest of the weakest, a refresh counts as new", () =>
        {
            var (lister, f, loop, c) = ListerFixture();
            for (int i = 0; i < 256; i++) RoomEv(f, c, PubkeyOf(i / 4), CodeOf(i), "r", 1, 2, false, 8, i + 1);
            c.Now = c.Now.AddSeconds(1);
            RoomEv(f, c, PubkeyOf(0), CodeOf(0), "refreshed", 1, 2, false, 8, 900); // the first entry is now the newest
            RoomEv(f, c, PubkeyOf(100), CodeOf(300), "more", 1, 2, false, 9, 901);
            var rooms = lister.Rooms;
            Eq("256", rooms.Count.ToString(), "still 256");
            True(rooms.Any(r => r.Code == CodeOf(0)), "the refreshed entry stays");
            // every other entry shares the same time and proof: the tie goes to the smallest code in byte order
            var victim = Enumerable.Range(1, 255).Select(CodeOf).OrderBy(x => x, StringComparer.Ordinal).First();
            True(!rooms.Any(r => r.Code == victim), "the smallest code of the oldest weakest went");
            lister.Dispose();
        });
        Test("directory: lister, MinPow is 1 to 40 and the listing defaults", () =>
        {
            foreach (int bad in new[] { 0, 41 })
            {
                bool threw = false;
                try { Atyha.Directory.List(new ListOptions { App = "dir-test", MinPow = bad, Loop = new AtyhaLoop(), Bus = (t, h, l) => new FakeDir() }); }
                catch (ArgumentException) { threw = true; }
                True(threw, "MinPow " + bad + " refused");
            }
            Eq("16", new ListOptions().MinPow.ToString(), "lister default");
            var lo = new ListingOptions();
            Eq("", lo.Name, "name default");
            Eq("1", lo.Players.ToString(), "players default");
            Eq("18", lo.Pow.ToString(), "pow default");
            True(lo.Password == null, "password default: from the room");
            bool threw2 = false;
            try { Atyha.Directory.CheckListing("", 0, 0, 18); } catch (ArgumentException) { threw2 = true; }
            True(threw2, "max is required");
        });
        Test("directory: messages and proof of work, the nostr bus (fake relay)", () =>
        {
            var relay = new FakeRelayFactory();
            var loop = new AtyhaLoop();
            var got = new List<(string content, EventInfo info)>();
            var handlers = new DirHandlers { Message = (c, i) => got.Add((c, i)) };
            bool ready = false;
            handlers.Ready = () => ready = true;
            var dirTopic = Atyha.Directory.TopicOf("relay-test");
            var bus = Nostr.DirBus(new NostrOptions { Relays = new[] { "wss://relay.test" }, WebSockets = relay })(dirTopic, handlers, loop);
            PumpUntil(loop, () => relay.Sockets.Count == 1);
            var sock = relay.Sockets[0];
            sock.H.OnOpen();
            PumpUntil(loop, () => sock.Sent.Count == 1);
            var req = JsonValue.Parse(sock.Sent[0]).AsArray;
            string sub = req[1].AsString;
            sock.H.OnMessage("[\"EOSE\",\"" + sub + "\"]");
            PumpUntil(loop, () => ready);
            // our own room: mined, signed, with its nonce tag
            bus.Publish(Atyha.Directory.RoomJson("HK4M7TRW", "mine", 1, 2, false), 8);
            PumpUntil(loop, () => sock.Sent.Count == 2);
            var ev = ((JsonArray)JsonValue.Parse(sock.Sent[1]))[1].AsObject;
            var tags = (JsonArray)ev["tags"];
            Eq("x", ((JsonArray)tags[0])[0].AsString, "x tag first");
            Eq("nonce", ((JsonArray)tags[1])[0].AsString, "nonce tag");
            Eq("8", ((JsonArray)tags[1])[2].AsString, "target");
            var id = ev["id"].AsString;
            Eq(id, Atyha.Pow.EventId(ev["pubkey"].AsString, (long)ev["created_at"].AsNumber, 21490, tags, ev["content"].AsString), "id is the NIP-01 id");
            True(Atyha.Pow.LeadingZeroBits(id) >= 8, "mined to 8 bits");
            True(Schnorr.Verify(Bytes.FromHex(ev["pubkey"].AsString), Bytes.FromHex(id), Bytes.FromHex(ev["sig"].AsString)), "signed");
            // an ls from a stranger: content and pow 0
            var stranger = Schnorr.NewSecretKey();
            string spk = Bytes.ToHex(Schnorr.PublicKey(stranger));
            long now = DateTimeOffset.UtcNow.ToUnixTimeSeconds();
            var noTags = new JsonArray { new JsonArray { "x", dirTopic } };
            var good = Nostr.SignEvent(stranger, spk, now, 21490, noTags, Atyha.Directory.LsJson());
            sock.H.OnMessage("[\"EVENT\",\"" + sub + "\"," + JsonWriter.Write(good) + "]");
            PumpUntil(loop, () => got.Count == 1);
            Eq(Atyha.Directory.LsJson(), got[0].content, "content");
            Eq(spk, got[0].info.Pubkey, "pubkey");
            Eq(good["id"].AsString, got[0].info.Id, "id");
            // a room mined by a stranger, to 8 bits
            var roomText = Atyha.Directory.RoomJson("HK4M7TRX", "theirs", 0, 3, true);
            var sTags = new JsonArray { new JsonArray { "x", dirTopic } };
            var mined = Atyha.Pow.Mine(spk, now, dirTopic, roomText, 8, out long nonce);
            var rTags = new JsonArray { new JsonArray { "x", dirTopic }, new JsonArray { "nonce", nonce.ToString(), "8" } };
            var room = Nostr.SignEvent(stranger, spk, now, 21490, rTags, roomText);
            Eq(mined, room["id"].AsString, "same id as the miner");
            sock.H.OnMessage("[\"EVENT\",\"" + sub + "\"," + JsonWriter.Write(room) + "]");
            PumpUntil(loop, () => got.Count == 2);
            True(got[1].info.Pow >= 8 && got[1].content == roomText, "room heard with its pow");
            // refused: an id that is not the event's, a forged signature, our own echo, an old event
            var mismatch = Nostr.SignEvent(stranger, spk, now, 21490, noTags, "{\"v\":1,\"t\":\"ls\"}");
            var changed = JsonObject.Parse(JsonWriter.Write(mismatch));
            changed["content"] = "{\"v\":1,\"t\":\"ls\"} ";
            sock.H.OnMessage("[\"EVENT\",\"" + sub + "\"," + JsonWriter.Write(changed) + "]");
            var forged = JsonObject.Parse(JsonWriter.Write(Nostr.SignEvent(stranger, spk, now, 21490, noTags, "{\"v\":1,\"t\":\"ls\"}  ")));
            forged["sig"] = room["sig"];
            sock.H.OnMessage("[\"EVENT\",\"" + sub + "\"," + JsonWriter.Write(forged) + "]");
            var echo = JsonObject.Parse(sock.Sent[1].Substring(sock.Sent[1].IndexOf('{')).TrimEnd(']'));
            sock.H.OnMessage("[\"EVENT\",\"" + sub + "\"," + JsonWriter.Write(echo) + "]");
            var old = Nostr.SignEvent(stranger, spk, now - 100, 21490, noTags, "{\"v\":1,\"t\":\"ls\"}   ");
            sock.H.OnMessage("[\"EVENT\",\"" + sub + "\"," + JsonWriter.Write(old) + "]");
            var last = Nostr.SignEvent(stranger, spk, now, 21490, noTags, Atyha.Directory.GoneJson("HK4M7TRX"));
            sock.H.OnMessage("[\"EVENT\",\"" + sub + "\"," + JsonWriter.Write(last) + "]");
            PumpUntil(loop, () => got.Count == 3);
            Eq(Atyha.Directory.GoneJson("HK4M7TRX"), got[2].content, "only the valid last event got through");
            bus.Close();
            PumpUntil(loop, () => sock.Closed);
        });
        TestAsync("directory: a listed host shows up, changes, and goes on close (memory hub)", async () =>
        {
            var hub = new MemoryHub();
            var app = "dir-e2e";
            using (var lister = Atyha.Directory.List(new ListOptions { App = app, MinPow = 8, Bus = hub.DirFactory }))
            {
                var host = new Host(new HostOptions
                {
                    App = app, Bus = hub.Factory, Password = "",
                    Listed = new ListingOptions { Name = "Sala", Max = 4, Players = 1, Pow = 8, DirBus = hub.DirFactory },
                    OnOffer = o => Task.FromResult(OfferReply.Answer("x")),
                });
                await WaitFor(() => lister.Rooms.Any(r => r.Code == host.Code), "the room is listed");
                var e = lister.Rooms.Single(r => r.Code == host.Code);
                Eq("Sala", e.Name, "name");
                Eq("1", e.Players.ToString(), "players");
                Eq("4", e.Max.ToString(), "max");
                True(!e.Password && e.Pow >= 8, "pw false, pow at least 8");
                host.SetListing("Sala 2", 3, 4);
                await WaitFor(() => lister.Rooms.Any(r => r.Code == host.Code && r.Name == "Sala 2" && r.Players == 3), "the change is listed");
                bool refused = false;
                try { host.SetListing(new string('a', 33), 0, 4); } catch (ArgumentException) { refused = true; }
                True(refused, "a 33 code point name is refused");
                host.Close();
                await WaitFor(() => !lister.Rooms.Any(r => r.Code == host.Code), "the room is gone after close");
            }
            var quiet = new Host(new HostOptions { App = app, Bus = hub.Factory, OnOffer = o => Task.FromResult(OfferReply.Answer("x")) });
            bool any = false;
            using (var lister = Atyha.Directory.List(new ListOptions { App = app, MinPow = 8, Bus = hub.DirFactory }))
            {
                await Task.Delay(300);
                any = lister.Rooms.Any(r => r.Code == quiet.Code);
            }
            quiet.Close();
            True(!any, "a room that is not listed does not show");
        });
        TestAsync("directory: Unlist takes an open room off, List puts it back with a new key (memory hub)", async () =>
        {
            var hub = new MemoryHub();
            var spy = new SpyDir(hub.DirFactory);
            var app = "dir-unlist";
            using (var lister = Atyha.Directory.List(new ListOptions { App = app, MinPow = 8, Bus = hub.DirFactory }))
            {
                var host = new Host(new HostOptions
                {
                    App = app, Bus = hub.Factory, OnOffer = o => Task.FromResult(OfferReply.Answer("x")),
                    Listed = new ListingOptions { Name = "Sala", Max = 2, Pow = 8, DirBus = spy.Factory },
                });
                Func<RoomEntry> mine = () => lister.Rooms.FirstOrDefault(r => r.Code == host.Code);
                True(host.IsListed, "listed from the options, before it opens");
                await WaitFor(() => mine() != null, "the room is listed");

                host.Unlist();
                True(!host.IsListed, "not listed after Unlist");
                await WaitFor(() => mine() == null, "the room is off the list");
                await WaitFor(() => spy.Closed == 1, "the directory subscription is closed");
                True(host.IsOpen, "the room itself stays open");
                var joined = await Join(hub, host.Code, "", app);
                Eq("x", joined.Sdp, "joining by code still works");
                host.Unlist(); // not listed: nothing happens

                // while it is not listed a change is kept and nothing is published
                int sent = spy.Count;
                host.SetListing("Sala", 2, 2);
                bool refused = false;
                try { host.SetListing("Sala", 3, 2); } catch (ArgumentException) { refused = true; }
                True(refused, "a value out of range is refused while unlisted too");
                await Task.Delay(300);
                True(mine() == null && spy.Count == sent && spy.Opened == 1, "nothing published while unlisted");

                host.List();
                True(host.IsListed, "listed again");
                await WaitFor(() => mine() != null, "the room is listed again");
                Eq("2", mine().Players.ToString(), "the change made while unlisted is listed");
                Eq("Sala", mine().Name, "the name is kept");
                host.List(); // listed, no values: nothing happens
                Throws<InvalidOperationException>(() => host.List(new ListingOptions { Max = 4, DirBus = spy.Factory }), "listed already");
                await Task.Delay(100);
                True(spy.Opened == 2, "one new subscription per listing");

                // back to back, in the same second as the gone: the new key is not hidden by the tombstone
                host.Unlist();
                host.List(new ListingOptions { Name = "De novo", Max = 2, Pow = 8, DirBus = spy.Factory });
                await WaitFor(() => mine() != null && mine().Name == "De novo", "relisted at once");
                True(spy.Opened == 3, "a new subscription, " + spy.Opened);

                host.Close();
                True(!host.IsListed, "not listed after Close");
                await WaitFor(() => mine() == null, "the room is gone after close");
                Throws<InvalidOperationException>(() => host.List(), "closed");
            }
        });
        TestAsync("directory: List right after Unlist sends the gone before the new room", async () =>
        {
            var hub = new MemoryHub();
            var app = "dir-order";
            var heard = new List<(DirMessage m, string pk)>();
            var ear = hub.DirFactory(Atyha.Directory.TopicOf(app), new DirHandlers
            {
                Message = (text, info) => { var m = Atyha.Directory.ParseMessage(text); if (m.T != "ls") lock (heard) heard.Add((m, info.Pubkey)); },
            }, AtyhaLoop.Default);
            using (var lister = Atyha.Directory.List(new ListOptions { App = app, MinPow = 1, Bus = hub.DirFactory }))
            {
                // the gone takes about 16000 hashes and the room after it 2: without the wait the room would win
                var host = new Host(new HostOptions
                {
                    App = app, Bus = hub.Factory, OnOffer = o => Task.FromResult(OfferReply.Answer("x")),
                    Listed = new ListingOptions { Name = "0", Max = 2, Pow = 14, DirBus = hub.DirFactory },
                });
                Func<string, bool> shown = name => lister.Rooms.Any(r => r.Code == host.Code && r.Name == name);
                await WaitFor(() => shown("0"), "listed");
                for (int i = 1; i <= 5; i++)
                {
                    lock (heard) heard.Clear();
                    host.Unlist();
                    host.List(new ListingOptions { Name = "quick " + i, Max = 2, Pow = 1, DirBus = hub.DirFactory });
                    if (i % 2 == 0)
                    {
                        // a listing ended while it waits is never seen, and the next one still waits for the first gone
                        host.Unlist();
                        host.List();
                    }
                    await WaitFor(() => shown("quick " + i), "relisted, " + i);
                    lock (heard)
                    {
                        Eq("gone room", string.Join(" ", heard.Select(h => h.m.T)), "order, " + i);
                        True(heard[0].pk != heard[1].pk, "a new key");
                        heard.Clear();
                    }
                    // back to a slow gone for the next round
                    host.Unlist();
                    host.List(new ListingOptions { Name = "slow " + i, Max = 2, Pow = 14, DirBus = hub.DirFactory });
                    await WaitFor(() => shown("slow " + i), "slow, " + i);
                }
                // ended during the wait: nothing starts
                foreach (bool close in new[] { false, true })
                {
                    lock (heard) heard.Clear();
                    host.Unlist();
                    host.List(new ListingOptions { Name = "never", Max = 2, Pow = close ? 1 : 14, DirBus = hub.DirFactory });
                    if (close) host.Close();
                    else host.Unlist();
                    await WaitFor(() => { lock (heard) return heard.Count > 0; }, "the gone");
                    await Task.Delay(200);
                    lock (heard) Eq("gone", string.Join(" ", heard.Select(h => h.m.T)), "only the gone");
                    if (close) break;
                    host.List(new ListingOptions { Name = "last", Max = 2, Pow = 14, DirBus = hub.DirFactory });
                    await WaitFor(() => shown("last"), "listed after a cancelled listing");
                }
            }
            ear.Close();
        });
        Test("directory: the nostr bus opens a new listing after the gone is on the socket (fake relay)", () =>
        {
            var hub = new MemoryHub();
            var relay = new FakeRelayFactory();
            var loop = new AtyhaLoop();
            var host = new Host(new HostOptions
            {
                App = "dir-order", Bus = hub.Factory, Loop = loop, OnOffer = o => Task.FromResult(OfferReply.Answer("x")),
                Listed = new ListingOptions { Name = "a", Max = 2, Pow = 8, DirBus = Nostr.DirBus(new NostrOptions { Relays = new[] { "wss://relay.test" }, WebSockets = relay }) },
            });
            PumpUntil(loop, () => relay.Sockets.Count == 1);
            var sock = relay.Sockets[0];
            Func<bool> goneSent = () => sock.Sent.Any(s => s.StartsWith("[\"EVENT\"") && s.Contains("gone"));
            host.Unlist();
            host.List();
            PumpUntil(loop, () => { True(relay.Sockets.Count == 1 || goneSent(), "no new subscription before the gone"); return relay.Sockets.Count == 2; });
            True(goneSent() && sock.Closed, "the gone went out and the first subscription closed");
            host.Close();
            PumpUntil(loop, () => relay.Sockets[1].Closed);
        });
        TestAsync("directory: a host never listed can be listed later, and List checks its values", async () =>
        {
            var hub = new MemoryHub();
            var app = "dir-later";
            using (var lister = Atyha.Directory.List(new ListOptions { App = app, MinPow = 8, Bus = hub.DirFactory }))
            {
                var host = new Host(new HostOptions { App = app, Password = "pw", Bus = hub.Factory, OnOffer = o => Task.FromResult(OfferReply.Answer("x")) });
                Func<RoomEntry> mine = () => lister.Rooms.FirstOrDefault(r => r.Code == host.Code);
                True(!host.IsListed, "not listed");
                Throws<InvalidOperationException>(() => host.SetListing("a", 1, 2), "no listing");
                Throws<InvalidOperationException>(() => host.List(), "nothing to list");
                Throws<ArgumentException>(() => host.List(new ListingOptions { Max = 0, DirBus = hub.DirFactory }), "max");
                True(!host.IsListed, "a refused listing lists nothing");
                Throws<InvalidOperationException>(() => host.List(), "nothing to list");
                await WaitFor(() => host.IsOpen, "the room is open");

                host.List(new ListingOptions { Name = "Depois", Max = 4, Pow = 8, DirBus = hub.DirFactory });
                await WaitFor(() => mine() != null, "listed later");
                Eq("Depois", mine().Name, "name");
                True(mine().Password, "the default is whether the room has a password");

                // a refused listing leaves the last one as it was; a new one may set password and pow again
                host.Unlist();
                await WaitFor(() => mine() == null, "off the list");
                Throws<ArgumentException>(() => host.List(new ListingOptions { Name = "Ruim", Max = 2, Pow = 41, DirBus = hub.DirFactory }), "pow");
                host.List();
                await WaitFor(() => mine() != null, "the last listing again");
                Eq("Depois", mine().Name, "the refused values were not kept");
                host.Unlist();
                await WaitFor(() => mine() == null, "off the list again");
                host.List(new ListingOptions { Name = "Outra", Max = 2, Password = false, Pow = 9, DirBus = hub.DirFactory });
                await WaitFor(() => mine() != null, "the new listing");
                Eq("Outra", mine().Name, "new name");
                True(!mine().Password && mine().Pow >= 9, "new password flag and pow");
                host.Close();
            }
        });
        Test("directory: a room unlisted before it opens is never announced, one listed before it opens is", () =>
        {
            var hub = new MemoryHub();
            var spy = new SpyDir(hub.DirFactory);
            var loop = new AtyhaLoop(); // pumped here, so the room opens when the test says
            var host = new Host(new HostOptions
            {
                App = "dir-early", Bus = hub.Factory, Loop = loop, OnOffer = o => Task.FromResult(OfferReply.Answer("x")),
                Listed = new ListingOptions { Name = "Cedo", Max = 2, Pow = 8, DirBus = spy.Factory },
            });
            host.Unlist();
            PumpUntil(loop, () => host.IsOpen);
            for (int i = 0; i < 20; i++) loop.Update();
            True(spy.Opened == 0 && spy.Count == 0, "nothing opened, nothing published");
            host.Close();

            host = new Host(new HostOptions { App = "dir-early", Bus = hub.Factory, Loop = loop, OnOffer = o => Task.FromResult(OfferReply.Answer("x")) });
            host.List(new ListingOptions { Name = "Cedo", Max = 2, Pow = 8, DirBus = spy.Factory });
            True(!host.IsOpen && host.IsListed, "listed before it opens");
            PumpUntil(loop, () => spy.Count > 0);
            True(host.IsOpen && spy.Opened == 1, "announced once open, on one subscription");
            host.Close();
            loop.Update();
        });
    }

    static void Throws<T>(Action run, string message) where T : Exception
    {
        try { run(); }
        catch (T e)
        {
            True(e.Message.Contains(message), "expected \"" + message + "\", got \"" + e.Message + "\"");
            return;
        }
        throw new Exception("expected " + typeof(T).Name + ": " + message);
    }

    /// <summary>a directory bus that counts what a host opens, publishes and closes on the one under it</summary>
    sealed class SpyDir
    {
        sealed class Member : IDirBusFlush
        {
            public SpyDir Spy;
            public IDirBusFlush Inner;
            public void Publish(string content, int powTarget) { Interlocked.Increment(ref Spy.Count); Inner.Publish(content, powTarget); }
            public void Close() { Close(null); }
            public void Close(Action closed) { Interlocked.Increment(ref Spy.Closed); Inner.Close(closed); }
        }

        readonly DirBusFactory inner;
        public int Opened, Count, Closed;

        public SpyDir(DirBusFactory inner) { this.inner = inner; }

        public DirBusFactory Factory
        {
            get
            {
                return (topic, handlers, loop) =>
                {
                    Interlocked.Increment(ref Opened);
                    return new Member { Spy = this, Inner = (IDirBusFlush)inner(topic, handlers, loop) };
                };
            }
        }
    }

    static void PumpUntil(AtyhaLoop loop, Func<bool> done, int timeoutMs = 5000)
    {
        var sw = Stopwatch.StartNew();
        while (!done())
        {
            loop.Update();
            if (sw.ElapsedMilliseconds > timeoutMs) throw new Exception("timed out");
            Thread.Sleep(1);
        }
    }

    static async Task WaitFor(Func<bool> done, string what, int timeoutMs = 8000)
    {
        var sw = Stopwatch.StartNew();
        while (!done())
        {
            if (sw.ElapsedMilliseconds > timeoutMs) throw new Exception("timed out: " + what);
            await Task.Delay(20);
        }
    }

    /// <summary>a relay that records what the bus sends and lets the test speak as the relay</summary>
    sealed class FakeRelayFactory : IWebSocketFactory
    {
        public sealed class Sock : IWebSocket
        {
            public IWebSocketHandler H;
            public readonly List<string> Sent = new List<string>();
            public bool Closed;
            public bool IsOpen { get { return true; } }
            public void Send(string text) { Sent.Add(text); }
            public void Close() { Closed = true; }
        }

        public readonly List<Sock> Sockets = new List<Sock>();

        public IWebSocket Connect(string url, IWebSocketHandler handler)
        {
            var s = new Sock { H = handler };
            Sockets.Add(s);
            return s;
        }
    }
}
