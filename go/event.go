package atyha

// NIP-01 events: the id, the BIP-340 signature and its check.

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"strconv"
	"strings"
	"unicode/utf8"

	"github.com/btcsuite/btcd/btcec/v2"
	"github.com/btcsuite/btcd/btcec/v2/schnorr"
)

// Event is a Nostr event (NIP-01).
type Event struct {
	ID        string     `json:"id"`
	Pubkey    string     `json:"pubkey"`
	CreatedAt int64      `json:"created_at"`
	Kind      int        `json:"kind"`
	Tags      [][]string `json:"tags"`
	Content   string     `json:"content"`
	Sig       string     `json:"sig"`
}

// writeJSONString writes s as a JSON string with NIP-01's escaping: '"' and
// '\\', \b \f \n \r \t, other control characters as \u00XX, everything else
// as raw UTF-8 (JSON.stringify's output, which relays recompute the id from).
func writeJSONString(b *strings.Builder, s string) {
	b.WriteByte('"')
	for i := 0; i < len(s); {
		c := s[i]
		if c >= 0x20 && c != '"' && c != '\\' {
			if c < utf8.RuneSelf {
				b.WriteByte(c)
				i++
				continue
			}
			r, size := utf8.DecodeRuneInString(s[i:])
			if r == utf8.RuneError && size == 1 {
				b.WriteString(`�`) // not UTF-8: as a decoder would read it
			} else {
				b.WriteString(s[i : i+size])
			}
			i += size
			continue
		}
		switch c {
		case '"':
			b.WriteString(`\"`)
		case '\\':
			b.WriteString(`\\`)
		case '\b':
			b.WriteString(`\b`)
		case '\f':
			b.WriteString(`\f`)
		case '\n':
			b.WriteString(`\n`)
		case '\r':
			b.WriteString(`\r`)
		case '\t':
			b.WriteString(`\t`)
		default:
			b.WriteString(`\u00`)
			b.WriteByte("0123456789abcdef"[c>>4])
			b.WriteByte("0123456789abcdef"[c&0xf])
		}
		i++
	}
	b.WriteByte('"')
}

// EventSerialization is NIP-01's [0,pubkey,created_at,kind,tags,content].
func EventSerialization(pubkey string, createdAt int64, kind int, tags [][]string, content string) string {
	var b strings.Builder
	b.WriteString("[0,")
	writeJSONString(&b, pubkey)
	b.WriteByte(',')
	b.WriteString(strconv.FormatInt(createdAt, 10))
	b.WriteByte(',')
	b.WriteString(strconv.Itoa(kind))
	b.WriteString(",[")
	for i, tag := range tags {
		if i > 0 {
			b.WriteByte(',')
		}
		b.WriteByte('[')
		for j, s := range tag {
			if j > 0 {
				b.WriteByte(',')
			}
			writeJSONString(&b, s)
		}
		b.WriteByte(']')
	}
	b.WriteString("],")
	writeJSONString(&b, content)
	b.WriteByte(']')
	return b.String()
}

// EventID is the NIP-01 event id (hex).
func EventID(pubkey string, createdAt int64, kind int, tags [][]string, content string) string {
	h := sha256.Sum256([]byte(EventSerialization(pubkey, createdAt, kind, tags, content)))
	return hex.EncodeToString(h[:])
}

// Signer holds a secp256k1 key for signing events.
type Signer struct {
	sk     *btcec.PrivateKey
	Pubkey string // x-only, hex
}

// NewSigner draws a fresh key.
func NewSigner() *Signer {
	sk, err := btcec.NewPrivateKey()
	if err != nil {
		panic("atyha: no randomness: " + err.Error())
	}
	return &Signer{sk: sk, Pubkey: hex.EncodeToString(schnorr.SerializePubKey(sk.PubKey()))}
}

// Sign makes a complete signed event.
func (s *Signer) Sign(createdAt int64, kind int, tags [][]string, content string) (Event, error) {
	id := EventID(s.Pubkey, createdAt, kind, tags, content)
	idb, _ := hex.DecodeString(id)
	sig, err := schnorr.Sign(s.sk, idb)
	if err != nil {
		return Event{}, err
	}
	return Event{ID: id, Pubkey: s.Pubkey, CreatedAt: createdAt, Kind: kind, Tags: tags, Content: content, Sig: hex.EncodeToString(sig.Serialize())}, nil
}

// VerifyEvent checks an event's id and BIP-340 signature.
func VerifyEvent(ev Event) error {
	if EventID(ev.Pubkey, ev.CreatedAt, ev.Kind, ev.Tags, ev.Content) != ev.ID {
		return errors.New("atyha: the event id does not match")
	}
	pk, err := hex.DecodeString(ev.Pubkey)
	if err != nil {
		return err
	}
	pub, err := schnorr.ParsePubKey(pk)
	if err != nil {
		return err
	}
	sb, err := hex.DecodeString(ev.Sig)
	if err != nil {
		return err
	}
	sig, err := schnorr.ParseSignature(sb)
	if err != nil {
		return err
	}
	idb, _ := hex.DecodeString(ev.ID)
	if !sig.Verify(idb, pub) {
		return errors.New("atyha: bad signature")
	}
	return nil
}
