package atyha

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"testing"
)

func TestEventSerialization(t *testing.T) {
	// NIP-01 escaping: what JSON.stringify writes, not Go's encoding/json
	got := EventSerialization("ab", 1700000000, Kind, [][]string{{"x", "t"}}, "a\"b\\c\n\r\t\b\f\x01<>& é✓")
	want := "[0,\"ab\",1700000000,21490,[[\"x\",\"t\"]],\"a\\\"b\\\\c\\n\\r\\t\\b\\f\\u0001<>& é✓\"]"
	if got != want {
		t.Errorf("\n got %s\nwant %s", got, want)
	}
	// a known id: sha256 of the serialization above
	h := sha256.Sum256([]byte(want))
	if id := EventID("ab", 1700000000, Kind, [][]string{{"x", "t"}}, "a\"b\\c\n\r\t\b\f\x01<>& é✓"); id != hex.EncodeToString(h[:]) {
		t.Error("id")
	}
	if got := EventSerialization("p", 1, 1, [][]string{}, ""); got != `[0,"p",1,1,[],""]` {
		t.Error(got)
	}
}

func TestEventSignVerify(t *testing.T) {
	s := NewSigner()
	if len(s.Pubkey) != 64 {
		t.Fatal(s.Pubkey)
	}
	ev, err := s.Sign(1700000000, Kind, [][]string{{"x", TopicOf("a", "HK4M7TRW")}}, `{"v":1}`)
	if err != nil {
		t.Fatal(err)
	}
	if err := VerifyEvent(ev); err != nil {
		t.Fatal(err)
	}
	if len(ev.Sig) != 128 {
		t.Error("sig length")
	}
	bad := ev
	bad.Content = `{"v":2}`
	if VerifyEvent(bad) == nil {
		t.Error("changed content verified")
	}
	bad = ev
	other := NewSigner()
	bad.Pubkey = other.Pubkey
	bad.ID = EventID(bad.Pubkey, bad.CreatedAt, bad.Kind, bad.Tags, bad.Content)
	if VerifyEvent(bad) == nil {
		t.Error("another key verified")
	}
}

// An event made by the TS reference (noble's schnorr, JSON.stringify for the
// id), with every escaping case in its content and tags.
const foreignEvent = `{"id":"6f0d011afa1b9d5b7411d76656c44483a4bca14589744e23ed237e5c890e513d","pubkey":"f9308a019258c31049344f85f89d5229b531c845836f99b08601f113bce036f9","created_at":1764500000,"kind":21490,"tags":[["x","abc"],["e","<&>"]],"content":"a\"b\\c\n\r\t\b\f\u0001\u001f<>&\u2028\u2029é✓😀 {\"v\":1}","sig":"cf92595a8bd4d6e8b413b6e6f23bd214a8cfbcfc9282b5da6be7f73cb77890d8ab69d986aef4fa7cb39a0654a464f8effdfbcf00740e1e456dc34df7ba31d0d7"}`

func TestEventForeign(t *testing.T) {
	var ev Event
	if err := json.Unmarshal([]byte(foreignEvent), &ev); err != nil {
		t.Fatal(err)
	}
	if err := VerifyEvent(ev); err != nil {
		t.Fatal(err)
	}
}
