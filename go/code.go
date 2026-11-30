package atyha

import (
	"crypto/rand"
	"regexp"
	"strings"
)

// Room codes (spec section 3): 8 symbols from an alphabet nobody misreads.

// Alphabet is the code alphabet (25 symbols).
const Alphabet = "ABCDEFHJKMNPRTUVWXYZ34579"

// CodeLength is the number of symbols in a code.
const CodeLength = 8

// GenerateCode returns a fresh code in canonical form, such as "HK4M7TRW".
func GenerateCode() string {
	var b strings.Builder
	buf := make([]byte, 16)
	for b.Len() < CodeLength {
		if _, err := rand.Read(buf); err != nil {
			panic("atyha: no randomness: " + err.Error())
		}
		for _, c := range buf {
			if c < 250 && b.Len() < CodeLength {
				b.WriteByte(Alphabet[c%25])
			}
		}
	}
	return b.String()
}

var schemeRe = regexp.MustCompile(`^[A-Za-z][A-Za-z0-9+.-]*://`)

// ParseCode returns the canonical code in what a person typed or pasted, and
// false when it is not one. Like the reference implementation, surrounding
// white space is trimmed first.
func ParseCode(text string) (string, bool) {
	s := strings.TrimSpace(text)
	s = schemeRe.ReplaceAllString(s, "")
	var b strings.Builder
	for i := 0; i < len(s); i++ {
		c := s[i]
		switch {
		case c == '-' || c == ' ' || c == '\t':
			continue
		case c >= 'a' && c <= 'z':
			c -= 'a' - 'A'
		}
		if strings.IndexByte(Alphabet, c) < 0 {
			return "", false
		}
		b.WriteByte(c)
	}
	if b.Len() != CodeLength {
		return "", false
	}
	return b.String(), true
}

// DisplayCode formats a canonical code as "HK4M-7TRW".
func DisplayCode(code string) string {
	if len(code) != CodeLength {
		return code
	}
	return code[:4] + "-" + code[4:]
}
