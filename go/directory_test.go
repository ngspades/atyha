package atyha

import (
	"context"
	"encoding/json"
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

func newFakeClock() *fakeClock {
	return &fakeClock{t: time.Unix(1764547200, 0)}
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
		`{"v":1.0,"t":"ls"}`,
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

func TestListingValidation(t *testing.T) {
	bad := []Listing{
		{Name: "a", Max: 0},
		{Name: "a", Max: 256},
		{Name: "a", Max: 2, Players: 3},
		{Name: "a", Max: 2, Players: -1},
		{Name: "a\x07", Max: 2},
		{Name: strings.Repeat("a", 33), Max: 2},
		{Name: "a", Max: 2, Pow: -1},
		{Name: "a", Max: 2, Pow: maxPow + 1},
	}
	for _, l := range bad {
		if _, err := NewHost(HostOptions{App: "test", OnOffer: nilOffer, Bus: MemoryHub(), Listed: &l}); err == nil {
			t.Errorf("accepted %+v", l)
		}
	}
	d := &hostDirectory{pwSet: true}
	r, err := d.resolve(Listing{Name: "a", Max: 2})
	if err != nil || r.Pow != DefaultHostPow || !*r.Password {
		t.Errorf("defaults %+v %v", r, err)
	}
	no := false
	r, _ = d.resolve(Listing{Name: "a", Max: 2, Password: &no})
	if *r.Password {
		t.Error("an explicit password flag was overridden")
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
		Listed:    &Listing{Name: "x", Max: 2, Pow: 8, DirBus: dir},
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

// SetListing announces changes at once, unlisting sends gone, and listing
// again brings the room back.
func TestHostSetListingAndUnlist(t *testing.T) {
	dir := DirMemoryHub()
	lister, err := ListRooms(context.Background(), ListOptions{App: "test", MinPow: 8, Bus: dir})
	if err != nil {
		t.Fatal(err)
	}
	defer lister.Close()
	host, err := NewHost(HostOptions{
		App: "test", Password: "pw", Bus: MemoryHub(), OnOffer: nilOffer,
		Listed: &Listing{Name: "A", Max: 2, Players: 1, Pow: 8, DirBus: dir},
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

	no := false
	if err := host.SetListing(&Listing{Name: "B", Max: 2, Players: 2, Pow: 8, Password: &no}); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "the change is announced", func() bool {
		r := find(lister.Rooms(), code)
		return r != nil && r.Name == "B" && r.Players == 2 && !r.Password
	})

	if err := host.SetListing(nil); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "unlisting sends gone", func() bool { return find(lister.Rooms(), code) == nil })

	if err := host.SetListing(&Listing{Name: "C", Max: 2, Pow: 8}); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "listed again", func() bool {
		r := find(lister.Rooms(), code)
		return r != nil && r.Name == "C"
	})
	if err := host.SetListing(&Listing{Name: "\x01", Max: 2}); err == nil {
		t.Error("a bad listing was accepted")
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
		Listed: &Listing{Name: "Sala do Gustavo", Max: 2, Players: 1, Pow: 8, DirBus: dir},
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
	if _, err := ListRooms(context.Background(), ListOptions{App: "test", MinPow: 41}); err == nil {
		t.Error("minPow 41")
	}
}
