package atyha

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// ---- helpers ----

type fakeClock struct {
	mu sync.Mutex
	t  time.Time
}

func (c *fakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.t
}

func (c *fakeClock) Add(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.t = c.t.Add(d)
}

// clockBase is the start of every fake clock: whole seconds.
var clockBase = time.Unix(1764547200, 0)

func newFakeClock() *fakeClock {
	return &fakeClock{t: clockBase}
}

// SetMillis sets the clock to ms milliseconds after clockBase.
func (c *fakeClock) SetMillis(ms int64) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.t = clockBase.Add(time.Duration(ms) * time.Millisecond)
}

// codeN is the i-th code of the alphabet, distinct for i < 25^8.
func codeN(i int) string {
	b := make([]byte, CodeLength)
	for k := CodeLength - 1; k >= 0; k-- {
		b[k] = Alphabet[i%len(Alphabet)]
		i /= len(Alphabet)
	}
	return string(b)
}

func testLister(clk *fakeClock) *Lister {
	return &Lister{opts: ListOptions{App: "test", MinPow: DefaultMinPow}, now: clk.Now, entries: map[string]*dirEntry{}}
}

// put hands a room (or other message) to the lister as if a relay had
// delivered it with the given proof of work.
func put(l *Lister, pubkey string, m DirMessage, pow int, createdAt int64) {
	l.onMessage(m.Encode(), EventInfo{Pubkey: pubkey, CreatedAt: createdAt, Pow: pow})
}

func dirRoom(code, name string) DirMessage {
	return DirMessage{T: DirRoom, Code: code, Name: name, N: 1, Max: 2}
}

func find(rooms []RoomEntry, code string) *RoomEntry {
	for i := range rooms {
		if rooms[i].Code == code {
			return &rooms[i]
		}
	}
	return nil
}

func waitFor(t *testing.T, what string, cond func() bool) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for !cond() {
		if time.Now().After(deadline) {
			t.Fatalf("timed out: %s", what)
		}
		time.Sleep(10 * time.Millisecond)
	}
}

type dirVectors struct {
	App      string   `json:"app"`
	DirTopic string   `json:"dirtopic"`
	Messages []string `json:"messages"`
	Pow      struct {
		PubKey    string     `json:"pubkey"`
		CreatedAt int64      `json:"created_at"`
		Kind      int        `json:"kind"`
		Tags      [][]string `json:"tags"`
		Content   string     `json:"content"`
		ID        string     `json:"id"`
		Bits      int        `json:"bits"`
		Target    int        `json:"target"`
		Nonce     int        `json:"nonce"`
	} `json:"pow"`
	PowBelow struct {
		Tags [][]string `json:"tags"`
		ID   string     `json:"id"`
		Bits int        `json:"bits"`
	} `json:"pow_below"`
	Parse []struct {
		Text  string `json:"text"`
		Valid bool   `json:"valid"`
		Note  string `json:"note"`
	} `json:"parse"`
	ListingValid   []vecListing  `json:"listing_valid"`
	ListingInvalid []vecListing  `json:"listing_invalid"`
	Scenarios      []vecScenario `json:"scenarios"`
}

// vecListing is a host listing as the vectors give it.
type vecListing struct {
	Name    string `json:"name"`
	Players int    `json:"players"`
	Max     int    `json:"max"`
	Pow     int    `json:"pow"`
	Note    string `json:"note"`
}

type vecScenario struct {
	Name   string `json:"name"`
	MinPow int    `json:"min_pow"`
	Events []struct {
		At     int64  `json:"at"`
		Pubkey string `json:"pubkey"`
		Pow    int    `json:"pow"`
		Offset int64  `json:"offset"`
		Text   string `json:"text"`
	} `json:"events"`
	Checks []struct {
		At      int64     `json:"at"`
		Count   *int      `json:"count"`
		Has     []string  `json:"has"`
		Missing []string  `json:"missing"`
		Rooms   []vecRoom `json:"rooms"`
	} `json:"checks"`
}

type vecRoom struct {
	Code     string  `json:"code"`
	Name     *string `json:"name"`
	Players  int     `json:"players"`
	Max      int     `json:"max"`
	Password bool    `json:"password"`
	Pow      int     `json:"pow"`
}

func loadDirVectors(t *testing.T) dirVectors {
	t.Helper()
	path := os.Getenv("ATYHA_VECTORS")
	if path == "" {
		path = filepath.Join("..", "vectors", "atyha-v1.json")
	}
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("vectors: %v", err)
	}
	var all struct {
		Directory dirVectors `json:"directory"`
	}
	if err := json.Unmarshal(data, &all); err != nil {
		t.Fatal(err)
	}
	return all.Directory
}

// ---- vectors ----

func TestDirectoryVectors(t *testing.T) {
	v := loadDirVectors(t)
	if got := DirTopicOf(v.App); got != v.DirTopic {
		t.Errorf("dirtopic %s, want %s", got, v.DirTopic)
	}
	// the three messages are what the writers emit, byte for byte
	if m, ok := ParseDirMessage(v.Messages[0]); !ok || m.Encode() != v.Messages[0] {
		t.Errorf("room: %v %v", ok, m)
	}
	if m, ok := ParseDirMessage(v.Messages[1]); !ok || m.Encode() != v.Messages[1] {
		t.Errorf("gone: %v %v", ok, m)
	}
	if m, ok := ParseDirMessage(v.Messages[2]); !ok || m.Encode() != v.Messages[2] {
		t.Errorf("ls: %v %v", ok, m)
	}
	// the room message's pow event: id from its fields, bits, and the mined nonce
	p := v.Pow
	if got := EventID(p.PubKey, p.CreatedAt, p.Kind, p.Tags, p.Content); got != p.ID {
		t.Fatalf("event id %s, want %s", got, p.ID)
	}
	if bits := LeadingZeroBits(p.ID); bits != p.Bits || bits < p.Target {
		t.Errorf("bits %d, want %d (target %d)", bits, p.Bits, p.Target)
	}
	if p.Tags[1][0] != "nonce" || p.Tags[1][1] != "16868" || p.Tags[1][2] != "16" {
		t.Errorf("nonce tag %v", p.Tags[1])
	}
	// mining from counter 0 finds the same nonce and id
	tags, ok := mineTags(context.Background(), p.PubKey, p.CreatedAt, p.Tags[:1], p.Content, p.Target)
	if !ok || tags[1][1] != "16868" || EventID(p.PubKey, p.CreatedAt, p.Kind, tags, p.Content) != p.ID {
		t.Errorf("mined %v %v", ok, tags)
	}
	// pow_below has 1 bit: not enough for a lister's minimum of 16
	if LeadingZeroBits(v.PowBelow.ID) != v.PowBelow.Bits || v.PowBelow.Bits >= DefaultMinPow {
		t.Errorf("pow_below bits %d", LeadingZeroBits(v.PowBelow.ID))
	}
}

func TestMineTagsGivesUp(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if _, ok := mineTags(ctx, NewSigner().Pubkey, 1, [][]string{{"x", "t"}}, "c", 40); ok {
		t.Error("mined under a cancelled context")
	}
	// no proof: the base is returned unchanged
	base := [][]string{{"x", "t"}}
	if tags, ok := mineTags(ctx, "p", 1, base, "c", 0); !ok || len(tags) != 1 {
		t.Error("pow 0 should add no nonce")
	}
}

func TestLeadingZeroBits(t *testing.T) {
	cases := map[string]int{
		"0000a772581eee707700965b4658fa38738e83a892f373980819738d4b15124d": 16,
		"80" + strings.Repeat("0", 62):                                     0,
		"0f" + strings.Repeat("0", 62):                                     4,
		strings.Repeat("0", 64):                                            256,
		"not hex":                                                          0,
	}
	for id, want := range cases {
		if got := LeadingZeroBits(id); got != want {
			t.Errorf("%s: %d, want %d", id, got, want)
		}
	}
}

func TestDirEventInfo(t *testing.T) {
	s := NewSigner()
	tags := [][]string{{"x", DirTopicOf("test")}}
	ev, err := s.Sign(1764547200, Kind, tags, "{}")
	if err != nil {
		t.Fatal(err)
	}
	info, ok := dirEventInfo(ev)
	if !ok || info.ID != ev.ID || info.Pubkey != s.Pubkey || info.Pow != LeadingZeroBits(ev.ID) {
		t.Errorf("%v %+v", ok, info)
	}
	ev.Content = "{ }" // the id no longer matches the event
	if _, ok := dirEventInfo(ev); ok {
		t.Error("a changed content kept its id")
	}
}

// ---- parsing ----

func TestParseDirMessageValid(t *testing.T) {
	ok := []string{
		`{"v":1,"t":"ls"}`,
		`{"v":1,"t":"gone","code":"HK4M7TRW"}`,
		`{"v":1,"t":"room","code":"HK4M7TRW","name":"","n":0,"max":1,"pw":true}`,
		`{"t":"room","pw":false,"max":255,"n":255,"name":"x","code":"HK4M7TRW","v":1,"extra":[1,2]}`,
		`{"v":1,"t":"room","code":"HK4M7TRW","name":"` + strings.Repeat("é", 32) + `","n":1,"max":2,"pw":false}`,
		`{"v":1,"t":"ls","unknown":{"x":1}}`,
		`{"v":1.0,"t":"ls"}`,
		`{"v":1,"t":"room","code":"HK4M7TRW","name":"x","n":1.0,"max":2e0,"pw":true}`,
		`{"v":1,"t":"room","code":"HK4M7TRW","name":"x","n":0.0e1,"max":20e-1,"pw":false}`,
	}
	for _, text := range ok {
		if _, valid := ParseDirMessage(text); !valid {
			t.Errorf("rejected %s", text)
		}
	}
}

func TestParseDirMessageInvalid(t *testing.T) {
	roomText := func(code, name, n, max, pw string) string {
		return `{"v":1,"t":"room","code":` + code + `,"name":` + name + `,"n":` + n + `,"max":` + max + `,"pw":` + pw + `}`
	}
	bad := []string{
		``, `[]`, `null`, `{`, `"room"`,
		`{"v":2,"t":"ls"}`,
		`{"v":"1","t":"ls"}`,
		`{"t":"ls"}`,
		`{"v":1}`,
		`{"v":1,"t":"hello"}`,
		`{"v":1,"t":5}`,
		`{"v":1,"t":"gone"}`,
		`{"v":1,"t":"gone","code":"HK4M7TR"}`,
		`{"v":1,"t":"gone","code":"hk4m7trw"}`,
		`{"v":1,"t":"gone","code":"HK4M-7TRW"}`,
		`{"v":1,"t":"gone","code":"HK4M7TRI"}`, // I is not in the alphabet
		`{"v":1,"t":"gone","code":"HK4M7TR0"}`,
		`{"v":1,"t":"gone","code":5}`,
		roomText(`"HK4M7TR"`, `"a"`, "1", "2", "false"),
		roomText(`"hk4m7trw"`, `"a"`, "1", "2", "false"),
		roomText(`"HK4M7TRI"`, `"a"`, "1", "2", "false"),
		roomText(`"HK4M7TRW"`, `"a\u0007"`, "1", "2", "false"), // control character
		roomText(`"HK4M7TRW"`, `"a\nb"`, "1", "2", "false"),    // newline
		roomText(`"HK4M7TRW"`, `"`+strings.Repeat("é", 33)+`"`, "1", "2", "false"), // 33 code points
		roomText(`"HK4M7TRW"`, `5`, "1", "2", "false"),
		roomText(`"HK4M7TRW"`, `"a"`, "3", "2", "false"), // n > max
		roomText(`"HK4M7TRW"`, `"a"`, "1", "0", "false"), // max 0
		roomText(`"HK4M7TRW"`, `"a"`, "0", "256", "false"),
		roomText(`"HK4M7TRW"`, `"a"`, "-1", "2", "false"),
		roomText(`"HK4M7TRW"`, `"a"`, "1.5", "2", "false"),
		roomText(`"HK4M7TRW"`, `"a"`, `"1"`, "2", "false"),
		roomText(`"HK4M7TRW"`, `"a"`, "1", "2", `"false"`),
		roomText(`"HK4M7TRW"`, `"a"`, "1", "2", "1"),
		roomText(`"HK4M7TRW"`, `null`, "1", "2", "false"),
		roomText(`"HK4M7TRW"`, `"a"`, "null", "2", "false"),
		roomText(`"HK4M7TRW"`, `"a"`, "1", "2", "null"),
		roomText(`"HK4M7TRW"`, `"a"`, "2.0000000000000000000001", "2", "false"),
		roomText(`"HK4M7TRW"`, `"a"`, "-0.5", "2", "false"),
		roomText(`"HK4M7TRW"`, `"a"`, "1e400", "2", "false"),
		`{"v":1,"t":"gone","code":null}`,
		`{"v":1,"t":null}`,
		`{"v":1,"t":"room","code":"HK4M7TRW","n":1,"max":2,"pw":false}`, // no name
		`{"v":1,"t":"room","code":"HK4M7TRW","name":"a","max":2,"pw":false}`,
		`{"v":1,"t":"room","code":"HK4M7TRW","name":"a","n":1,"pw":false}`,
		`{"v":1,"t":"room","code":"HK4M7TRW","name":"a","n":1,"max":2}`,
	}
	for _, text := range bad {
		if m, valid := ParseDirMessage(text); valid {
			t.Errorf("accepted %s as %+v", text, m)
		}
	}
}

// ---- the lister (section 11.5) ----

func TestListerFirstSeenWins(t *testing.T) {
	clk := newFakeClock()
	l := testLister(clk)
	code := codeN(1)
	put(l, "pk1", dirRoom(code, "first"), 16, clk.Now().Unix())
	put(l, "pk2", dirRoom(code, "takeover"), 20, clk.Now().Unix())
	if r := find(l.Rooms(), code); r == nil || r.Name != "first" || r.Pow != 16 {
		t.Fatalf("%+v", r)
	}
	// the same pubkey replaces its entry
	put(l, "pk1", dirRoom(code, "renamed"), 17, clk.Now().Unix())
	if r := find(l.Rooms(), code); r == nil || r.Name != "renamed" || r.Pow != 17 {
		t.Fatalf("%+v", r)
	}
}

func TestListerGoneOnlyFromSamePubkey(t *testing.T) {
	clk := newFakeClock()
	l := testLister(clk)
	code := codeN(2)
	put(l, "pk1", dirRoom(code, "a"), 16, clk.Now().Unix())
	put(l, "pk2", DirMessage{T: DirGone, Code: code}, 16, clk.Now().Unix())
	if find(l.Rooms(), code) == nil {
		t.Fatal("gone from another pubkey removed the entry")
	}
	// a gone without proof of work is not heard
	put(l, "pk1", DirMessage{T: DirGone, Code: code}, 15, clk.Now().Unix())
	if find(l.Rooms(), code) == nil {
		t.Fatal("gone below the minimum removed the entry")
	}
	put(l, "pk1", DirMessage{T: DirGone, Code: code}, 16, clk.Now().Unix())
	if find(l.Rooms(), code) != nil {
		t.Fatal("gone from the same pubkey did not remove the entry")
	}
}

func TestListerExpiry(t *testing.T) {
	clk := newFakeClock()
	l := testLister(clk)
	code := codeN(3)
	put(l, "pk1", dirRoom(code, "a"), 16, clk.Now().Unix())
	clk.Add(74*time.Second + 900*time.Millisecond)
	if find(l.Rooms(), code) == nil {
		t.Fatal("expired before 75 s")
	}
	// a new room renews the 75 s
	put(l, "pk1", dirRoom(code, "a"), 16, clk.Now().Unix())
	clk.Add(74 * time.Second)
	if find(l.Rooms(), code) == nil {
		t.Fatal("a renewed entry expired early")
	}
	clk.Add(time.Second)
	if find(l.Rooms(), code) != nil {
		t.Fatal("entry alive 75 s after its last room")
	}
}

func TestListerMinPowAndSkew(t *testing.T) {
	clk := newFakeClock()
	l := testLister(clk)
	now := clk.Now().Unix()
	put(l, "pk1", dirRoom(codeN(4), "low"), 15, now)
	put(l, "pk1", dirRoom(codeN(5), "ok"), 16, now)
	if find(l.Rooms(), codeN(4)) != nil || find(l.Rooms(), codeN(5)) == nil {
		t.Fatal("minimum proof of work")
	}
	// the pow_below vector: 1 bit
	pb := DirMessage{T: DirRoom, Code: codeN(6), Name: "x", N: 0, Max: 1}
	put(l, "pk2", pb, 1, now)
	if find(l.Rooms(), codeN(6)) != nil {
		t.Fatal("1 bit accepted")
	}
	// created_at within 60 s of the clock, either way
	put(l, "pk3", dirRoom(codeN(7), "old"), 16, now-61)
	put(l, "pk3", dirRoom(codeN(8), "future"), 16, now+61)
	put(l, "pk3", dirRoom(codeN(9), "edge"), 16, now+60)
	if find(l.Rooms(), codeN(7)) != nil || find(l.Rooms(), codeN(8)) != nil || find(l.Rooms(), codeN(9)) == nil {
		t.Fatal("skew")
	}
}

func TestListerCaps(t *testing.T) {
	clk := newFakeClock()
	l := testLister(clk)
	now := clk.Now().Unix()
	// 4 per pubkey: the fifth is ignored
	for i := 0; i < 5; i++ {
		put(l, "pkA", dirRoom(codeN(100+i), "a"), 16, now)
	}
	if n := len(l.Rooms()); n != 4 {
		t.Fatalf("one pubkey holds %d entries, want 4", n)
	}
	// 256 entries: a full list takes a newcomer only with more bits than the weakest
	for i := 0; i < dirMaxEntries-4; i++ {
		put(l, "pk"+codeN(i), dirRoom(codeN(1000+i), "b"), 16, now)
	}
	if n := len(l.Rooms()); n != dirMaxEntries {
		t.Fatalf("%d entries, want %d", n, dirMaxEntries)
	}
	put(l, "pkNew", dirRoom(codeN(5000), "c"), 16, now)
	if find(l.Rooms(), codeN(5000)) != nil {
		t.Fatal("an equal pow evicted an entry")
	}
	// the weakest (fewest bits, then the oldest, then the lowest code) goes
	victim := ""
	for _, r := range l.Rooms() {
		if victim == "" || r.Code < victim {
			victim = r.Code
		}
	}
	put(l, "pkNew", dirRoom(codeN(5000), "c"), 17, now)
	if find(l.Rooms(), codeN(5000)) == nil || len(l.Rooms()) != dirMaxEntries {
		t.Fatal("a higher pow did not take the place of the weakest")
	}
	if find(l.Rooms(), victim) != nil {
		t.Fatal("the weakest entry stayed")
	}
	// now every entry has 16 bits, and the newcomer 16: refused again
	put(l, "pkNew2", dirRoom(codeN(5001), "d"), 16, now)
	if find(l.Rooms(), codeN(5001)) != nil {
		t.Fatal("a 16-bit room took a 16-bit place")
	}
}

func TestListerOnChangeAndRooms(t *testing.T) {
	clk := newFakeClock()
	l := testLister(clk)
	var changes int
	l.opts.OnChange = func() { changes++ }
	now := clk.Now().Unix()
	put(l, "pk1", dirRoom(codeN(10), "b"), 16, now)
	put(l, "pk1", dirRoom(codeN(11), "a"), 16, now)
	if changes != 2 {
		t.Errorf("changes %d", changes)
	}
	rooms := l.Rooms()
	if len(rooms) != 2 || rooms[0].Code != codeN(10) {
		t.Errorf("%+v", rooms)
	}
	put(l, "pk1", DirMessage{T: DirLs}, 0, now) // ls is not a room
	if changes != 2 {
		t.Errorf("ls changed the list")
	}
}

// ---- the host side (section 11.4) ----

func ip(n int) *int { return &n }

func bp(b bool) *bool { return &b }

// Every listing of the vectors goes through the host's listing rules.
func TestDirectoryListingVectors(t *testing.T) {
	v := loadDirVectors(t)
	if len(v.ListingValid) == 0 || len(v.ListingInvalid) == 0 {
		t.Fatal("no listing vectors")
	}
	for _, c := range v.ListingValid {
		l := Listing{Name: c.Name, Max: c.Max, Players: ip(c.Players), Pow: ip(c.Pow)}
		if _, err := resolveListing(l, false); err != nil {
			t.Errorf("valid listing %+v rejected: %v", c, err)
		}
	}
	for _, c := range v.ListingInvalid {
		l := Listing{Name: c.Name, Max: c.Max, Players: ip(c.Players), Pow: ip(c.Pow)}
		if _, err := resolveListing(l, false); err == nil {
			t.Errorf("invalid listing accepted (%s): %+v", c.Note, c)
		}
		// and a host refuses to open with it
		if _, err := NewHost(HostOptions{App: "test", OnOffer: nilOffer, Bus: MemoryHub(), Listed: &l}); err == nil {
			t.Errorf("host accepted listing (%s)", c.Note)
		}
	}
}

func TestListingDefaults(t *testing.T) {
	r, err := resolveListing(Listing{Max: 2}, true)
	if err != nil || r.name != "" || r.players != 1 || r.pow != DefaultHostPow || !r.pw {
		t.Errorf("defaults %+v %v", r, err)
	}
	r, err = resolveListing(Listing{Max: 2}, false)
	if err != nil || r.pw {
		t.Errorf("no password %+v %v", r, err)
	}
	r, err = resolveListing(Listing{Max: 2, Password: bp(false), Players: ip(0), Pow: ip(40)}, true)
	if err != nil || r.pw || r.players != 0 || r.pow != 40 {
		t.Errorf("explicit values %+v %v", r, err)
	}
	if _, err := resolveListing(Listing{}, false); err == nil {
		t.Error("max is required")
	}
	if _, err := resolveListing(Listing{Max: 2, Pow: ip(0)}, false); err == nil {
		t.Error("pow 0 given explicitly is an error, not the default")
	}
}

func TestJSONInteger(t *testing.T) {
	ok := map[string]int{"0": 0, "-0": 0, "-0.0": 0, "1": 1, "1.0": 1, "1e0": 1, "2e0": 2, "10e-1": 1,
		"255": 255, "2.55e2": 255, "256": 256, "2.56e2": 256, "1000": 1000, "10000": maxJSONInt, "1e9999999": maxJSONInt, "-1": -1, "-1.00": -1}
	for in, want := range ok {
		got, valid := jsonInteger(json.RawMessage(in))
		if !valid || got != want {
			t.Errorf("%s: %d %v, want %d", in, got, valid, want)
		}
	}
	for _, in := range []string{"1.5", "-1.5", "1e-1", "0.0000001", `"1"`, "true", "null", "", "[1]", "1.0000000000000000000001", "1e-99999999999999999999"} {
		if _, valid := jsonInteger(json.RawMessage(in)); valid {
			t.Errorf("%q read as an integer", in)
		}
	}
}

func TestListingValidationRules(t *testing.T) {
	bad := []Listing{
		{Name: "a", Max: 0},
		{Name: "a", Max: 256},
		{Name: "a", Max: 2, Players: ip(3)},
		{Name: "a", Max: 2, Players: ip(-1)},
		{Name: "a\x07", Max: 2},
		{Name: strings.Repeat("a", 33), Max: 2},
		{Name: "a", Max: 2, Pow: ip(-1)},
		{Name: "a", Max: 2, Pow: ip(0)},
		{Name: "a", Max: 2, Pow: ip(maxPow + 1)},
	}
	for _, l := range bad {
		if _, err := NewHost(HostOptions{App: "test", OnOffer: nilOffer, Bus: MemoryHub(), Listed: &l}); err == nil {
			t.Errorf("accepted %+v", l)
		}
	}
}

func nilOffer(context.Context, OfferInfo) (OfferReply, error) { return OfferReply{}, nil }

// The host answers an ls at most once per 10 s, after its delay, and not
// before the room's first announcement is 10 s old.
func TestHostAnswersLsAtMostOncePer10s(t *testing.T) {
	clk := newFakeClock()
	dir := DirMemoryHub()
	host, err := NewHost(HostOptions{
		App: "test", Bus: MemoryHub(), OnOffer: nilOffer,
		Listed:    &Listing{Name: "x", Max: 2, Pow: ip(8), DirBus: dir},
		dirClock:  clk.Now,
		dirJitter: func() time.Duration { return 0 },
	})
	if err != nil {
		t.Fatal(err)
	}
	defer host.Close()
	<-host.Opened()
	time.Sleep(200 * time.Millisecond) // the announcement at open goes to nobody

	var rooms int32
	col, err := dir(DirTopicOf("test"), DirBusHandlers{Message: func(text string, _ EventInfo) {
		if m, ok := ParseDirMessage(text); ok && m.T == DirRoom {
			atomic.AddInt32(&rooms, 1)
		}
	}})
	if err != nil {
		t.Fatal(err)
	}
	defer col.Close()
	ask := func(want int32) {
		t.Helper()
		col.Publish(DirMessage{T: DirLs}.Encode(), 0)
		time.Sleep(200 * time.Millisecond)
		if got := atomic.LoadInt32(&rooms); got != want {
			t.Fatalf("rooms %d, want %d", got, want)
		}
	}
	clk.Add(time.Second)
	ask(0) // 1 s after the announcement: not yet
	clk.Add(10 * time.Second)
	ask(1) // 11 s: answered
	clk.Add(time.Second)
	ask(1) // 1 s after that answer
	clk.Add(10 * time.Second)
	ask(2)
}

// SetListing announces changes of name, players and max at once; pw and pow
// stay; a bad value is an error and changes nothing; a closed host refuses.
func TestHostSetListing(t *testing.T) {
	dir := DirMemoryHub()
	lister, err := ListRooms(context.Background(), ListOptions{App: "test", MinPow: 8, Bus: dir})
	if err != nil {
		t.Fatal(err)
	}
	defer lister.Close()
	host, err := NewHost(HostOptions{
		App: "test", Password: "pw", Bus: MemoryHub(), OnOffer: nilOffer,
		Listed: &Listing{Name: "A", Max: 2, Players: ip(1), Pow: ip(8), DirBus: dir},
	})
	if err != nil {
		t.Fatal(err)
	}
	defer host.Close()
	<-host.Opened()
	code := host.Code()
	waitFor(t, "the room is listed", func() bool {
		r := find(lister.Rooms(), code)
		return r != nil && r.Name == "A" && r.Players == 1 && r.Password && r.Pow >= 8
	})

	// pw and pow are not changed by SetListing
	if err := host.SetListing(Listing{Name: "B", Max: 2, Players: ip(2), Password: bp(false), Pow: ip(20)}); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "the change is announced", func() bool {
		r := find(lister.Rooms(), code)
		return r != nil && r.Name == "B" && r.Players == 2 && r.Password && r.Pow >= 8
	})

	// bad values change nothing
	if err := host.SetListing(Listing{Name: "\x01", Max: 2}); err == nil {
		t.Error("a bad name was accepted")
	}
	if err := host.SetListing(Listing{Name: "C", Max: 0}); err == nil {
		t.Error("a missing max was accepted")
	}
	if r := find(lister.Rooms(), code); r == nil || r.Name != "B" {
		t.Errorf("a refused change was applied: %+v", r)
	}
}

// Closing the host sends gone, and a closed host refuses a listing.
func TestHostCloseSendsGoneAndRefusesListing(t *testing.T) {
	dir := DirMemoryHub()
	lister, err := ListRooms(context.Background(), ListOptions{App: "test", MinPow: 8, Bus: dir})
	if err != nil {
		t.Fatal(err)
	}
	defer lister.Close()
	host, err := NewHost(HostOptions{
		App: "test", Bus: MemoryHub(), OnOffer: nilOffer,
		Listed: &Listing{Name: "A", Max: 2, Pow: ip(8), DirBus: dir},
	})
	if err != nil {
		t.Fatal(err)
	}
	<-host.Opened()
	code := host.Code()
	waitFor(t, "the room is listed", func() bool { return find(lister.Rooms(), code) != nil })
	host.Close()
	waitFor(t, "gone removes the room", func() bool { return find(lister.Rooms(), code) == nil })
	if err := host.SetListing(Listing{Name: "A", Max: 2}); err != ErrHostClosed {
		t.Errorf("SetListing after close: %v", err)
	}
}

// The whole flow: a lister, a listed host, a change, and the close of the
// host (gone).
func TestDirectoryEndToEnd(t *testing.T) {
	dir := DirMemoryHub()
	lister, err := ListRooms(context.Background(), ListOptions{App: "test", MinPow: 8, Bus: dir})
	if err != nil {
		t.Fatal(err)
	}
	defer lister.Close()

	host, err := NewHost(HostOptions{
		App: "test", Password: "secret", Bus: MemoryHub(), OnOffer: nilOffer,
		Listed: &Listing{Name: "Sala do Gustavo", Max: 2, Players: ip(1), Pow: ip(8), DirBus: dir},
	})
	if err != nil {
		t.Fatal(err)
	}
	<-host.Opened()
	code := host.Code()
	waitFor(t, "the room appears in the list", func() bool {
		r := find(lister.Rooms(), code)
		return r != nil && r.Name == "Sala do Gustavo" && r.Players == 1 && r.Max == 2 && r.Password && r.Pow >= 8
	})

	host.Close()
	waitFor(t, "the room disappears after its gone", func() bool { return find(lister.Rooms(), code) == nil })
}

// The raw in-memory hub mines what the Nostr bus would: a published event
// reaches the other buses with its id and the proof of work it was mined to.
func TestDirMemoryHubMinesProofOfWork(t *testing.T) {
	hub := DirMemoryHub()
	got := make(chan EventInfo, 4)
	a, _ := hub(DirTopicOf("test"), DirBusHandlers{})
	defer a.Close()
	b, _ := hub(DirTopicOf("test"), DirBusHandlers{Message: func(text string, ev EventInfo) {
		if _, ok := ParseDirMessage(text); ok {
			got <- ev
		}
	}})
	defer b.Close()
	a.Publish(DirMessage{T: DirGone, Code: codeN(42)}.Encode(), 8)
	select {
	case ev := <-got:
		if ev.Pow < 8 || LeadingZeroBits(ev.ID) != ev.Pow || ev.Pubkey == "" {
			t.Errorf("%+v", ev)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("no event")
	}
}

func TestListRoomsValidation(t *testing.T) {
	if _, err := ListRooms(context.Background(), ListOptions{}); err == nil {
		t.Error("no app")
	}
	for _, minPow := range []int{-1, 41} {
		if _, err := ListRooms(context.Background(), ListOptions{App: "test", MinPow: minPow}); err == nil {
			t.Errorf("minPow %d accepted", minPow)
		}
	}
	l, err := ListRooms(context.Background(), ListOptions{App: "test", MinPow: 40, Bus: DirMemoryHub()})
	if err != nil {
		t.Fatal(err)
	}
	l.Close()
}

// runScenario replays a scenario of the vectors through a Lister on a fake
// bus with a fake clock, and checks what the vectors ask for.
func runScenario(t *testing.T, s vecScenario) {
	t.Helper()
	clk := newFakeClock()
	var handlers DirBusHandlers
	factory := func(topic string, h DirBusHandlers) (DirBus, error) {
		handlers = h
		return fakeDirBus{}, nil
	}
	l, err := ListRooms(context.Background(), ListOptions{App: "test", MinPow: s.MinPow, Bus: factory, clock: clk.Now})
	if err != nil {
		t.Fatalf("%s: %v", s.Name, err)
	}
	defer l.Close()

	next := 0
	deliverUpTo := func(at int64) {
		for next < len(s.Events) && s.Events[next].At <= at {
			ev := s.Events[next]
			clk.SetMillis(ev.At)
			info := EventInfo{ID: fmt.Sprintf("event-%d", next), Pubkey: ev.Pubkey, CreatedAt: clk.Now().Unix() + ev.Offset, Pow: ev.Pow}
			handlers.Message(ev.Text, info)
			next++
		}
	}
	for _, c := range s.Checks {
		deliverUpTo(c.At)
		clk.SetMillis(c.At)
		rooms := l.Rooms()
		where := fmt.Sprintf("%s at %d", s.Name, c.At)
		if c.Count != nil && len(rooms) != *c.Count {
			t.Errorf("%s: count %d, want %d", where, len(rooms), *c.Count)
		}
		for _, code := range c.Has {
			if find(rooms, code) == nil {
				t.Errorf("%s: %s missing", where, code)
			}
		}
		for _, code := range c.Missing {
			if find(rooms, code) != nil {
				t.Errorf("%s: %s present", where, code)
			}
		}
		if c.Rooms == nil {
			continue
		}
		if len(rooms) != len(c.Rooms) {
			t.Errorf("%s: %d rooms %+v, want %d", where, len(rooms), rooms, len(c.Rooms))
			continue
		}
		for i, want := range c.Rooms {
			got := rooms[i]
			if got.Code != want.Code || got.Players != want.Players || got.Max != want.Max ||
				got.Password != want.Password || got.Pow != want.Pow || (want.Name != nil && got.Name != *want.Name) {
				t.Errorf("%s: room %d is %+v, want %+v", where, i, got, want)
			}
		}
	}
}

// fakeDirBus carries nothing: the scenarios hand events to the lister.
type fakeDirBus struct{}

func (fakeDirBus) Publish(string, int) {}
func (fakeDirBus) Close()              {}

func TestDirectoryScenarios(t *testing.T) {
	v := loadDirVectors(t)
	if len(v.Scenarios) == 0 {
		t.Fatal("no scenarios")
	}
	for _, s := range v.Scenarios {
		runScenario(t, s)
	}
}

func TestDirectoryParseVectors(t *testing.T) {
	v := loadDirVectors(t)
	if len(v.Parse) == 0 {
		t.Fatal("no parse vectors")
	}
	for _, c := range v.Parse {
		if _, valid := ParseDirMessage(c.Text); valid != c.Valid {
			t.Errorf("%s: %q valid=%v, want %v", c.Note, c.Text, valid, c.Valid)
		}
	}
}
