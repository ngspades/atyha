package atyha

// CPace over ristretto255 with SHA-512 (CPACE-RISTR255-SHA512), as
// draft-irtf-cfrg-cpace-21 defines it, initiator-responder setting. Only what
// atyha needs: the generator, one share, the shared ISK.

import (
	"crypto/rand"
	"crypto/sha512"
	"errors"

	"github.com/gtank/ristretto255"
)

var (
	dsi    = []byte("CPaceRistretto255")
	dsiISK = []byte("CPaceRistretto255_ISK")
)

const sInBytes = 128 // SHA-512's input block

func leb128(n int) []byte {
	var out []byte
	for {
		b := byte(n & 0x7f)
		n >>= 7
		if n > 0 {
			b |= 0x80
		}
		out = append(out, b)
		if n == 0 {
			return out
		}
	}
}

func prependLen(data []byte) []byte {
	return append(leb128(len(data)), data...)
}

// LvCat is the length-value concatenation of draft-irtf-cfrg-cpace-21 (A.1):
// each argument preceded by its length in unsigned LEB128.
func LvCat(args ...[]byte) []byte {
	var out []byte
	for _, a := range args {
		out = append(out, prependLen(a)...)
	}
	return out
}

// GeneratorString is CPace's generator_string(DSI, PRS, CI, sid, s_in_bytes).
func GeneratorString(prs, ci, sid []byte) []byte {
	zpad := sInBytes - 1 - len(prependLen(prs)) - len(prependLen(dsi))
	if zpad < 0 {
		zpad = 0
	}
	return LvCat(dsi, prs, make([]byte, zpad), ci, sid)
}

func generator(prs, ci, sid []byte) *ristretto255.Element {
	h := sha512.Sum512(GeneratorString(prs, ci, sid))
	g, err := ristretto255.NewIdentityElement().SetUniformBytes(h[:])
	if err != nil {
		panic(err)
	}
	return g
}

// Generator returns the encoded CPace generator g for these inputs.
func Generator(prs, ci, sid []byte) []byte {
	return generator(prs, ci, sid).Bytes()
}

// scalar reduces a 32-byte little-endian value modulo the group order.
func scalar(y []byte) *ristretto255.Scalar {
	wide := make([]byte, 64)
	copy(wide, y)
	s, err := ristretto255.NewScalar().SetUniformBytes(wide)
	if err != nil {
		panic(err)
	}
	return s
}

// SampleScalar draws a secret scalar as the draft recommends: 32 random
// bytes, bits above 252 cleared, little endian; zero is drawn again.
func SampleScalar() []byte {
	zero := ristretto255.NewScalar()
	for {
		b := make([]byte, 32)
		if _, err := rand.Read(b); err != nil {
			panic("atyha: no randomness: " + err.Error())
		}
		b[31] &= 0x0f
		// below 2^252 < order, so the encoding is canonical
		if s, err := ristretto255.NewScalar().SetCanonicalBytes(b); err == nil && s.Equal(zero) == 0 {
			return b
		}
	}
}

// Share is one side's CPace share.
type Share struct {
	Secret []byte // y, 32 bytes little endian
	Public []byte // Y = y*g, 32 bytes
}

// NewShare computes a share; y nil draws a fresh secret scalar.
func NewShare(prs, ci, sid, y []byte) Share {
	if y == nil {
		y = SampleScalar()
	}
	g := generator(prs, ci, sid)
	Y := ristretto255.NewIdentityElement().ScalarMult(scalar(y), g)
	return Share{Secret: y, Public: Y.Bytes()}
}

var errVfy = errors.New("atyha: the peer's share is not a valid point")

// ScalarMultVfy returns K = y*X, or an error when X does not decode or K is
// the identity (CPace's scalar_mult_vfy: the attempt is aborted).
func ScalarMultVfy(y, X []byte) ([]byte, error) {
	P, err := ristretto255.NewIdentityElement().SetCanonicalBytes(X)
	if err != nil {
		return nil, errVfy
	}
	s := scalar(y)
	if s.Equal(ristretto255.NewScalar()) == 1 {
		return nil, errVfy
	}
	K := ristretto255.NewIdentityElement().ScalarMult(s, P)
	if K.Equal(ristretto255.NewIdentityElement()) == 1 {
		return nil, errVfy
	}
	return K.Bytes(), nil
}

// TranscriptIR is CPace's initiator-responder transcript.
func TranscriptIR(Ya, ADa, Yb, ADb []byte) []byte {
	return append(LvCat(Ya, ADa), LvCat(Yb, ADb)...)
}

// ISK is CPace's intermediate session key (64 bytes).
func ISK(sid, K, Ya, ADa, Yb, ADb []byte) []byte {
	in := append(LvCat(dsiISK, sid, K), TranscriptIR(Ya, ADa, Yb, ADb)...)
	h := sha512.Sum512(in)
	return h[:]
}
