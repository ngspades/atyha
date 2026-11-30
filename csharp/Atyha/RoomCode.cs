// Room codes (spec section 3): 8 symbols from an alphabet nobody misreads.

using System.Text;
using Atyha.Crypto;

namespace Atyha
{
    public static class RoomCode
    {
        public const string Alphabet = "ABCDEFHJKMNPRTUVWXYZ34579";
        public const int Length = 8;

        /// <summary>a fresh code in canonical form, "HK4M7TRW"</summary>
        public static string Generate()
        {
            var sb = new StringBuilder(Length);
            while (sb.Length < Length)
            {
                foreach (var b in SecureRandom.Bytes(16))
                    if (b < 250 && sb.Length < Length) sb.Append(Alphabet[b % 25]);
            }
            return sb.ToString();
        }

        /// <summary>the canonical code in what a person typed or pasted, or null when it is not one</summary>
        public static string Parse(string text)
        {
            if (text == null) return null;
            string s = text.Trim();
            // drop a URI scheme: [A-Za-z][A-Za-z0-9+.-]*://
            if (s.Length > 0 && IsAsciiLetter(s[0]))
            {
                int k = 1;
                while (k < s.Length && (IsAsciiLetter(s[k]) || (s[k] >= '0' && s[k] <= '9') || s[k] == '+' || s[k] == '.' || s[k] == '-')) k++;
                if (string.CompareOrdinal(s, k, "://", 0, 3) == 0) s = s.Substring(k + 3);
            }
            var sb = new StringBuilder(Length);
            foreach (char c in s)
            {
                if (c == '-' || c == ' ' || c == '\t') continue;
                sb.Append(c >= 'a' && c <= 'z' ? (char)(c - 32) : c);
            }
            if (sb.Length != Length) return null;
            for (int i = 0; i < Length; i++) if (Alphabet.IndexOf(sb[i]) < 0) return null;
            return sb.ToString();
        }

        /// <summary>"HK4M-7TRW"</summary>
        public static string Display(string code)
        {
            return code != null && code.Length == Length ? code.Substring(0, 4) + "-" + code.Substring(4) : code;
        }

        static bool IsAsciiLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
    }
}
