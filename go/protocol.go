package atyha

// atyha v1 (spec/atyha-v1.md): the topic, CPace inputs, keys, sealing and
// the message format. Pure functions; no I/O.

import (
	"bytes"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"unicode/utf8"

	"golang.org/x/crypto/chacha20poly1305"
	"golang.org/x/crypto/hkdf"
)

const (
	// Protocol is the protocol label P.
	Protocol = "atyha/1"
	// Kind is the Nostr event kind (ephemeral range).
	Kind = 21490
)

// TopicOf is the Nostr tag every message of a room carries (spec section 4).
func TopicOf(app, code string) string {
	h := sha256.Sum256(LvCat([]byte("atyha/1 topic"), []byte(app), []byte(code)))
	return hex.EncodeToString(h[:])
}

// PrsOf is CPace's PRS: lv_cat(code, password).
func PrsOf(code, password string) []byte {
	return LvCat([]byte(code), []byte(password))
}

// CiOf is CPace's CI: lv_cat("atyha/1", app).
func CiOf(app string) []byte {
	return LvCat([]byte(Protocol), []byte(app))
}

// Keys are the two sealing keys of an attempt.
type Keys struct {
	HJ []byte // host to joiner
	JH []byte // joiner to host
}

// KeysOf derives the sealing keys from ISK (HKDF-SHA-256, salt = sid).
func KeysOf(isk, sid []byte) Keys {
	derive := func(info string) []byte {
		out := make([]byte, 32)
		if _, err := io.ReadFull(hkdf.New(sha256.New, isk, sid, []byte(info)), out); err != nil {
			panic(err)
		}
		return out
	}
	return Keys{HJ: derive("atyha/1 host to joiner"), JH: derive("atyha/1 joiner to host")}
}

func nonce(n byte) []byte {
	out := make([]byte, chacha20poly1305.NonceSize)
	out[11] = n
	return out
}

func aad(t string, sid []byte) []byte {
	return LvCat([]byte(Protocol), []byte(t), sid)
}

// SealBytes seals a plaintext (the JSON text of a payload) and returns c.
func SealBytes(key []byte, n byte, t string, sid, plain []byte) string {
	aead, err := chacha20poly1305.New(key)
	if err != nil {
		panic(err)
	}
	return B64u(aead.Seal(nil, nonce(n), plain, aad(t, sid)))
}

// Seal encodes payload as JSON and seals it (spec section 5).
func Seal(key []byte, n byte, t string, sid []byte, payload any) (string, error) {
	plain, err := marshalJSON(payload)
	if err != nil {
		return "", err
	}
	return SealBytes(key, n, t, sid, plain), nil
}

// OpenBytes opens c and returns the plaintext; it fails when c does not
// decode or open, or the plaintext is not a JSON object.
func OpenBytes(key []byte, n byte, t string, sid []byte, c string) ([]byte, error) {
	ct, ok := Unb64u(c)
	if !ok || len(ct) < chacha20poly1305.Overhead {
		return nil, errNotOpen
	}
	aead, err := chacha20poly1305.New(key)
	if err != nil {
		return nil, err
	}
	plain, err := aead.Open(nil, nonce(n), ct, aad(t, sid))
	if err != nil {
		return nil, errNotOpen
	}
	if !utf8.Valid(plain) {
		return nil, errNotOpen
	}
	var obj map[string]json.RawMessage
	if err := json.Unmarshal(plain, &obj); err != nil || obj == nil {
		return nil, errNotOpen
	}
	return plain, nil
}

var errNotOpen = errors.New("atyha: the sealed payload does not open")

// marshalJSON is json.Marshal without HTML escaping and the trailing newline.
func marshalJSON(v any) ([]byte, error) {
	var buf bytes.Buffer
	enc := json.NewEncoder(&buf)
	enc.SetEscapeHTML(false)
	if err := enc.Encode(v); err != nil {
		return nil, err
	}
	return bytes.TrimRight(buf.Bytes(), "\n"), nil
}

// ---- payloads ----

// IceServer is an RTCIceServer: urls a string or an array of strings.
type IceServer struct {
	URLs       []string
	Username   string
	Credential string
}

type iceJSON struct {
	URLs       json.RawMessage `json:"urls"`
	Username   string          `json:"username,omitempty"`
	Credential string          `json:"credential,omitempty"`
}

// MarshalJSON writes urls as a string when there is one, else an array.
func (s IceServer) MarshalJSON() ([]byte, error) {
	var urls []byte
	var err error
	if len(s.URLs) == 1 {
		urls, err = marshalJSON(s.URLs[0])
	} else {
		urls, err = marshalJSON(s.URLs)
	}
	if err != nil {
		return nil, err
	}
	return marshalJSON(iceJSON{URLs: urls, Username: s.Username, Credential: s.Credential})
}

// UnmarshalJSON accepts urls as a string or an array of strings.
func (s *IceServer) UnmarshalJSON(b []byte) error {
	var j iceJSON
	if err := json.Unmarshal(b, &j); err != nil {
		return err
	}
	var one string
	if err := json.Unmarshal(j.URLs, &one); err == nil {
		s.URLs = []string{one}
	} else if err := json.Unmarshal(j.URLs, &s.URLs); err != nil {
		return err
	}
	s.Username, s.Credential = j.Username, j.Credential
	return nil
}

// Meta is the application's own object, passed through (at most 2 KB encoded).
type Meta = map[string]any

type pakePayload struct {
	ICE  []IceServer `json:"ice,omitempty"`
	Meta Meta        `json:"meta,omitempty"`
}

type offerPayload struct {
	SDP  string `json:"sdp"`
	Meta Meta   `json:"meta,omitempty"`
}

type answerPayload struct {
	SDP string `json:"sdp"`
}

type rejectPayload struct {
	Reason string `json:"reason"`
}

// field returns a payload field decoded into v; false when it is absent or of
// another type.
func field(plain []byte, name string, v any) bool {
	var obj map[string]json.RawMessage
	if json.Unmarshal(plain, &obj) != nil {
		return false
	}
	raw, ok := obj[name]
	if !ok {
		return false
	}
	return json.Unmarshal(raw, v) == nil
}

func metaField(plain []byte) Meta {
	var m Meta
	if field(plain, "meta", &m) && m != nil {
		return m
	}
	return nil
}

// ---- messages ----

// Message types.
const (
	THello  = "hello"
	TPake   = "pake"
	TOffer  = "offer"
	TAnswer = "answer"
	TReject = "reject"
)

// Message is an atyha message (spec section 6).
type Message struct {
	V    int    `json:"v"`
	T    string `json:"t"`
	Sid  string `json:"sid"`
	From string `json:"from"`
	To   string `json:"to,omitempty"`
	Y    string `json:"Y,omitempty"`
	C    string `json:"c,omitempty"`
}

// Encode returns the message's JSON text.
func (m Message) Encode() []byte {
	b, err := marshalJSON(m)
	if err != nil {
		panic(err)
	}
	return b
}

// ParseMessage checks a received message field by field (spec section 6).
func ParseMessage(text []byte) (Message, bool) {
	var raw map[string]json.RawMessage
	if json.Unmarshal(text, &raw) != nil || raw == nil {
		return Message{}, false
	}
	var v float64
	if json.Unmarshal(raw["v"], &v) != nil || v != 1 {
		return Message{}, false
	}
	str := func(name string) (string, bool, bool) { // value, present, ok
		r, present := raw[name]
		if !present {
			return "", false, true
		}
		var s string
		if json.Unmarshal(r, &s) != nil {
			return "", true, false
		}
		return s, true, true
	}
	m := Message{V: 1}
	var ok, present bool
	if m.T, _, ok = str("t"); !ok {
		return Message{}, false
	}
	switch m.T {
	case THello, TPake, TOffer, TAnswer, TReject:
	default:
		return Message{}, false
	}
	id16 := func(s string) bool { b, ok := Unb64u(s); return ok && len(b) == 16 }
	if m.Sid, _, ok = str("sid"); !ok || !id16(m.Sid) {
		return Message{}, false
	}
	if m.From, _, ok = str("from"); !ok || !id16(m.From) {
		return Message{}, false
	}
	if m.To, present, ok = str("to"); !ok || (m.T != THello && (!present || !id16(m.To))) {
		return Message{}, false
	}
	if m.Y, present, ok = str("Y"); !ok {
		return Message{}, false
	}
	if m.T == THello || m.T == TPake {
		if b, ok := Unb64u(m.Y); !present || !ok || len(b) != 32 {
			return Message{}, false
		}
	}
	if m.C, present, ok = str("c"); !ok {
		return Message{}, false
	}
	if m.T != THello {
		if _, ok := Unb64u(m.C); !present || !ok {
			return Message{}, false
		}
	}
	return m, true
}

// ---- base64url without padding ----

// B64u is base64url without padding.
func B64u(b []byte) string {
	return base64.RawURLEncoding.EncodeToString(b)
}

// Unb64u decodes base64url without padding, refusing padding, characters
// outside the alphabet and non-canonical trailing bits.
func Unb64u(s string) ([]byte, bool) {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !(c >= 'A' && c <= 'Z' || c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '-' || c == '_') {
			return nil, false
		}
	}
	b, err := base64.RawURLEncoding.Strict().DecodeString(s)
	if err != nil {
		return nil, false
	}
	return b, true
}

// ---- the two CPace sides ----

// JoinerStart is the joiner's CPace share; ya nil draws one.
func JoinerStart(app, code, password string, sid, ya []byte) Share {
	return NewShare(PrsOf(code, password), CiOf(app), sid, ya)
}

// HostRespond is the host's share and the attempt's keys for a hello's Ya;
// yb nil draws one. It fails when Ya is not a point.
func HostRespond(app, code, password string, sid, Ya, yb []byte) (Yb []byte, keys Keys, err error) {
	B := NewShare(PrsOf(code, password), CiOf(app), sid, yb)
	K, err := ScalarMultVfy(B.Secret, Ya)
	if err != nil {
		return nil, Keys{}, err
	}
	return B.Public, KeysOf(ISK(sid, K, Ya, nil, B.Public, nil), sid), nil
}

// JoinerFinish is the joiner's keys once Yb arrived; it fails when Yb is not
// a point.
func JoinerFinish(a Share, sid, Yb []byte) (Keys, error) {
	K, err := ScalarMultVfy(a.Secret, Yb)
	if err != nil {
		return Keys{}, err
	}
	return KeysOf(ISK(sid, K, a.Public, nil, Yb, nil), sid), nil
}
