package atyha

import (
	"encoding/hex"
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

type vectorFile struct {
	Protocol string `json:"protocol"`
	Cases    []struct {
		App             string `json:"app"`
		Code            string `json:"code"`
		Password        string `json:"password"`
		Topic           string `json:"topic"`
		Prs             string `json:"prs"`
		Ci              string `json:"ci"`
		Sid             string `json:"sid"`
		SidB64u         string `json:"sid_b64u"`
		GeneratorString string `json:"generator_string"`
		G               string `json:"g"`
		Ya              string `json:"ya"`
		Yb              string `json:"yb"`
		YA              string `json:"Ya"`
		YB              string `json:"Yb"`
		K               string `json:"K"`
		ISK             string `json:"ISK"`
		KHJ             string `json:"k_hj"`
		KJH             string `json:"k_jh"`
		Sealed          []struct {
			Key       string `json:"key"`
			N         byte   `json:"n"`
			T         string `json:"t"`
			Plaintext string `json:"plaintext"`
			C         string `json:"c_b64u"`
		} `json:"sealed"`
	} `json:"cases"`
	LvCat struct {
		Args []string `json:"args"`
		Hex  string   `json:"hex"`
	} `json:"lv_cat"`
	Parse []struct {
		Text      string  `json:"text"`
		Canonical *string `json:"canonical"`
	} `json:"parse"`
}

func loadVectors(t *testing.T) vectorFile {
	t.Helper()
	path := os.Getenv("ATYHA_VECTORS")
	if path == "" {
		path = filepath.Join("..", "vectors", "atyha-v1.json")
	}
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("vectors: %v", err)
	}
	var v vectorFile
	if err := json.Unmarshal(data, &v); err != nil {
		t.Fatal(err)
	}
	return v
}

func unhex(t *testing.T, s string) []byte {
	t.Helper()
	b, err := hex.DecodeString(s)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func eq(t *testing.T, name string, got []byte, want string) {
	t.Helper()
	if hex.EncodeToString(got) != want {
		t.Errorf("%s:\n got %x\nwant %s", name, got, want)
	}
}

func TestVectors(t *testing.T) {
	v := loadVectors(t)
	if v.Protocol != Protocol {
		t.Fatalf("protocol %q", v.Protocol)
	}

	var args [][]byte
	for _, a := range v.LvCat.Args {
		args = append(args, []byte(a))
	}
	eq(t, "lv_cat", LvCat(args...), v.LvCat.Hex)

	for _, p := range v.Parse {
		got, ok := ParseCode(p.Text)
		if p.Canonical == nil {
			if ok {
				t.Errorf("parse %q: got %q, want none", p.Text, got)
			}
		} else if !ok || got != *p.Canonical {
			t.Errorf("parse %q: got %q %v, want %q", p.Text, got, ok, *p.Canonical)
		}
	}

	if len(v.Cases) == 0 {
		t.Fatal("no cases")
	}
	for _, c := range v.Cases {
		t.Run(c.Password, func(t *testing.T) {
			if got := TopicOf(c.App, c.Code); got != c.Topic {
				t.Errorf("topic %s want %s", got, c.Topic)
			}
			prs, ci, sid := PrsOf(c.Code, c.Password), CiOf(c.App), unhex(t, c.Sid)
			eq(t, "prs", prs, c.Prs)
			eq(t, "ci", ci, c.Ci)
			if B64u(sid) != c.SidB64u {
				t.Errorf("sid_b64u %s", B64u(sid))
			}
			if back, ok := Unb64u(c.SidB64u); !ok || hex.EncodeToString(back) != c.Sid {
				t.Errorf("unb64u sid")
			}
			eq(t, "generator_string", GeneratorString(prs, ci, sid), c.GeneratorString)
			eq(t, "g", Generator(prs, ci, sid), c.G)

			ya, yb := unhex(t, c.Ya), unhex(t, c.Yb)
			A := JoinerStart(c.App, c.Code, c.Password, sid, ya)
			B := NewShare(prs, ci, sid, yb)
			eq(t, "Ya", A.Public, c.YA)
			eq(t, "Yb", B.Public, c.YB)
			K, err := ScalarMultVfy(ya, B.Public)
			if err != nil {
				t.Fatal(err)
			}
			eq(t, "K", K, c.K)
			K2, _ := ScalarMultVfy(yb, A.Public)
			eq(t, "K (host side)", K2, c.K)
			isk := ISK(sid, K, A.Public, nil, B.Public, nil)
			eq(t, "ISK", isk, c.ISK)
			keys := KeysOf(isk, sid)
			eq(t, "k_hj", keys.HJ, c.KHJ)
			eq(t, "k_jh", keys.JH, c.KJH)

			// the two sides' helpers agree with the vectors too
			Yb, hk, err := HostRespond(c.App, c.Code, c.Password, sid, A.Public, yb)
			if err != nil {
				t.Fatal(err)
			}
			eq(t, "HostRespond Yb", Yb, c.YB)
			eq(t, "HostRespond k_hj", hk.HJ, c.KHJ)
			jk, err := JoinerFinish(A, sid, Yb)
			if err != nil {
				t.Fatal(err)
			}
			eq(t, "JoinerFinish k_jh", jk.JH, c.KJH)

			for _, s := range c.Sealed {
				key := keys.HJ
				if s.Key == "k_jh" {
					key = keys.JH
				}
				got := SealBytes(key, s.N, s.T, sid, []byte(s.Plaintext))
				if got != s.C {
					t.Errorf("seal %s: got %s want %s", s.T, got, s.C)
				}
				plain, err := OpenBytes(key, s.N, s.T, sid, s.C)
				if err != nil || string(plain) != s.Plaintext {
					t.Errorf("open %s: %v %q", s.T, err, plain)
				}
				// wrong number, type or key: does not open
				if _, err := OpenBytes(key, s.N^1, s.T, sid, s.C); err == nil {
					t.Errorf("opened %s under another number", s.T)
				}
				if _, err := OpenBytes(key, s.N, s.T+"x", sid, s.C); err == nil {
					t.Errorf("opened %s under another type", s.T)
				}
			}
		})
	}
}

func TestScalarMultVfyRejects(t *testing.T) {
	y := SampleScalar()
	identity := make([]byte, 32)
	if _, err := ScalarMultVfy(y, identity); err == nil {
		t.Error("identity accepted")
	}
	bad := make([]byte, 32)
	for i := range bad {
		bad[i] = 0xff
	}
	if _, err := ScalarMultVfy(y, bad); err == nil {
		t.Error("non-canonical point accepted")
	}
}

func TestB64u(t *testing.T) {
	for _, s := range []string{"AA==", "AB", "A", "AA\n", "A+", "A/"} {
		if _, ok := Unb64u(s); ok {
			t.Errorf("%q accepted", s)
		}
	}
	if b, ok := Unb64u("AA"); !ok || len(b) != 1 {
		t.Error("AA refused")
	}
	if b, ok := Unb64u(""); !ok || len(b) != 0 {
		t.Error("empty refused")
	}
}

func TestCodes(t *testing.T) {
	for i := 0; i < 200; i++ {
		c := GenerateCode()
		if len(c) != CodeLength {
			t.Fatal(c)
		}
		if p, ok := ParseCode(DisplayCode(c)); !ok || p != c {
			t.Fatal(c)
		}
	}
	if p, ok := ParseCode("myapp://HK4M-7TRW"); !ok || p != "HK4M7TRW" {
		t.Error(p)
	}
}

func TestParseMessage(t *testing.T) {
	id := B64u(make([]byte, 16))
	Y := B64u(make([]byte, 32))
	good := Message{V: 1, T: THello, Sid: id, From: id, Y: Y}
	if _, ok := ParseMessage(good.Encode()); !ok {
		t.Error("hello refused")
	}
	for _, text := range []string{
		`{"v":2,"t":"hello","sid":"` + id + `","from":"` + id + `","Y":"` + Y + `"}`,
		`{"v":1,"t":"helo","sid":"` + id + `","from":"` + id + `","Y":"` + Y + `"}`,
		`{"v":1,"t":"hello","sid":"AA","from":"` + id + `","Y":"` + Y + `"}`,
		`{"v":1,"t":"hello","sid":"` + id + `","from":"` + id + `"}`,
		`{"v":1,"t":"pake","sid":"` + id + `","from":"` + id + `","Y":"` + Y + `","c":"AA"}`, // no to
		`{"v":1,"t":"offer","sid":"` + id + `","from":"` + id + `","to":"` + id + `"}`,       // no c
		`{"v":1,"t":"offer","sid":"` + id + `","from":"` + id + `","to":"` + id + `","c":5}`,
		`[1]`, `null`, `nope`,
	} {
		if _, ok := ParseMessage([]byte(text)); ok {
			t.Errorf("accepted %s", text)
		}
	}
	// unknown fields are ignored
	if _, ok := ParseMessage([]byte(`{"v":1,"t":"offer","sid":"` + id + `","from":"` + id + `","to":"` + id + `","c":"AA","x":[1]}`)); !ok {
		t.Error("unknown field refused")
	}
}
