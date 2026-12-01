package atyha

// The directory (spec section 11): hosts list their rooms on a second topic
// of the Nostr transport, listers read the list. Nothing here touches the
// exchange of section 7.

import (
	"context"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"math/bits"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode"
	"unicode/utf8"
)

// Directory message types (section 11.2).
const (
	DirRoom = "room"
	DirGone = "gone"
	DirLs   = "ls"
)

// Proof of work in bits (section 11.3).
const (
	// DefaultHostPow is what a host mines (Listing.Pow zero).
	DefaultHostPow = 18
	// DefaultMinPow is what a lister accepts (ListOptions.MinPow zero).
	DefaultMinPow = 16
	// maxPow bounds the bits a host mines or a lister asks for: the search
	// takes 2^bits hashes.
	maxPow = 40
)

// Lister and host timing (section 11), and the caps of section 11.5.
const (
	dirMaxName       = 32
	dirMaxEntries    = 256
	dirPerPubkey     = 4
	dirLifetime      = 75 * time.Second
	dirSkew          = 60 // seconds
	dirAnnounceEvery = 30 * time.Second
	dirLsEvery       = 20 * time.Second
	dirReplyGap      = 10 * time.Second
	dirReplyDelay    = 2 * time.Second
)

// DirTopicOf is the topic of an application's directory (section 11.1).
func DirTopicOf(app string) string {
	h := sha256.Sum256(LvCat([]byte("atyha/1 directory"), []byte(app)))
	return hex.EncodeToString(h[:])
}

// LeadingZeroBits counts the leading zero bits of a hex id (0 when it is not
// hex).
func LeadingZeroBits(id string) int {
	b, err := hex.DecodeString(id)
	if err != nil {
		return 0
	}
	n := 0
	for _, c := range b {
		if c == 0 {
			n += 8
			continue
		}
		return n + bits.LeadingZeros8(c)
	}
	return n
}

// mineTags appends a NIP-13 nonce tag ["nonce", n, bits] to base, with the
// smallest n from 0 whose event id has bits leading zero bits. It gives up
// (false) when ctx ends. bits 0 means no proof: base is returned as it is.
func mineTags(ctx context.Context, pubkey string, createdAt int64, base [][]string, content string, want int) ([][]string, bool) {
	if want <= 0 {
		return base, true
	}
	target := strconv.Itoa(want)
	for n := 0; ; n++ {
		if n&1023 == 0 && ctx.Err() != nil {
			return nil, false
		}
		tags := make([][]string, len(base)+1)
		copy(tags, base)
		tags[len(base)] = []string{"nonce", strconv.Itoa(n), target}
		if LeadingZeroBits(EventID(pubkey, createdAt, Kind, tags, content)) >= want {
			return tags, true
		}
	}
}

// validName: at most 32 code points, no control characters (section 11.2).
func validName(s string) bool {
	if utf8.RuneCountInString(s) > dirMaxName {
		return false
	}
	for _, r := range s {
		if unicode.IsControl(r) {
			return false
		}
	}
	return true
}

// DirMessage is a directory message (section 11.2). Only the fields of its
// type are used: Code for room and gone; Name, N, Max and PW for room.
type DirMessage struct {
	T      string
	Code   string
	Name   string
	N, Max int
	PW     bool
}

// Encode returns the compact JSON text, fields in the order of section 11.2.
func (m DirMessage) Encode() string {
	var b strings.Builder
	b.WriteString(`{"v":1,"t":`)
	writeJSONString(&b, m.T)
	switch m.T {
	case DirRoom:
		b.WriteString(`,"code":`)
		writeJSONString(&b, m.Code)
		b.WriteString(`,"name":`)
		writeJSONString(&b, m.Name)
		fmt.Fprintf(&b, `,"n":%d,"max":%d,"pw":%t`, m.N, m.Max, m.PW)
	case DirGone:
		b.WriteString(`,"code":`)
		writeJSONString(&b, m.Code)
	}
	b.WriteByte('}')
	return b.String()
}

var uintText = regexp.MustCompile(`^(0|[1-9][0-9]{0,4})$`)

// ParseDirMessage checks a directory message strictly: v is 1, t is a known
// type, and each field of that type is present with the right type and
// value. Unknown fields are ignored.
func ParseDirMessage(text string) (DirMessage, bool) {
	if !utf8.ValidString(text) {
		return DirMessage{}, false
	}
	var raw map[string]json.RawMessage
	if json.Unmarshal([]byte(text), &raw) != nil || raw == nil {
		return DirMessage{}, false
	}
	if string(raw["v"]) != "1" {
		return DirMessage{}, false
	}
	str := func(name string) (string, bool) {
		var s string
		if json.Unmarshal(raw[name], &s) != nil {
			return "", false
		}
		return s, true
	}
	integer := func(name string) (int, bool) {
		s := string(raw[name])
		if !uintText.MatchString(s) {
			return 0, false
		}
		n, err := strconv.Atoi(s)
		return n, err == nil
	}
	code := func() (string, bool) {
		s, ok := str("code")
		if !ok {
			return "", false
		}
		if c, ok := ParseCode(s); !ok || c != s {
			return "", false
		}
		return s, true
	}
	t, ok := str("t")
	if !ok {
		return DirMessage{}, false
	}
	m := DirMessage{T: t}
	switch t {
	case DirLs:
		return m, true
	case DirGone:
		var ok bool
		if m.Code, ok = code(); !ok {
			return DirMessage{}, false
		}
		return m, true
	case DirRoom:
		var ok bool
		if m.Code, ok = code(); !ok {
			return DirMessage{}, false
		}
		if m.Name, ok = str("name"); !ok || !validName(m.Name) {
			return DirMessage{}, false
		}
		if m.N, ok = integer("n"); !ok {
			return DirMessage{}, false
		}
		if m.Max, ok = integer("max"); !ok || m.Max < 1 || m.Max > 255 || m.N > m.Max {
			return DirMessage{}, false
		}
		if err := json.Unmarshal(raw["pw"], &m.PW); err != nil {
			return DirMessage{}, false
		}
		return m, true
	}
	return DirMessage{}, false
}

// ---- the host side (section 11.4) ----

// Listing says how a host lists its room (HostOptions.Listed, SetListing).
type Listing struct {
	// Name is shown to listers: at most 32 code points, no control characters.
	Name string
	// Max is the room's size, 1 to 255; Players is how many are in it now.
	Max     int
	Players int
	// Password says whether the room has a password (shown as pw). Nil means
	// yes when HostOptions.Password is set.
	Password *bool
	// Pow is the proof of work in bits, 18 (DefaultHostPow) when zero.
	Pow int
	// DirBus is the transport of the directory; the default relays when nil.
	DirBus DirBusFactory
}

// ErrHostClosed is returned by SetListing after the host is closed.
var ErrHostClosed = errors.New("atyha: the host is closed")

func validateListing(l Listing) error {
	switch {
	case !validName(l.Name):
		return errors.New("atyha: a listing name is at most 32 characters with no control characters")
	case l.Max < 1 || l.Max > 255:
		return errors.New("atyha: a listing max is 1 to 255")
	case l.Players < 0 || l.Players > l.Max:
		return errors.New("atyha: a listing players is 0 to max")
	case l.Pow < 1 || l.Pow > maxPow:
		return fmt.Errorf("atyha: a listing pow is 1 to %d bits", maxPow)
	}
	return nil
}

// hostDirectory announces one room while it is listed and open.
type hostDirectory struct {
	code    string
	app     string
	pwSet   bool // HostOptions.Password is not empty
	ctx     context.Context
	factory DirBusFactory
	clock   func() time.Time
	jitter  func() time.Duration
	logf    func(line string)

	mu      sync.Mutex
	open    bool
	closed  bool
	cfg     *Listing // resolved; nil when not listed
	pow     int      // the proof of work of cfg, kept after unlisting for gone
	bus     DirBus   // nil until the room is open and listed
	ticking bool
	last    DirMessage // the room message last published
	lastAt  time.Time  // when it was published
	pending bool       // a reply to an ls is scheduled
}

// resolve applies the defaults and checks a listing.
func (d *hostDirectory) resolve(l Listing) (*Listing, error) {
	if l.Pow == 0 {
		l.Pow = DefaultHostPow
	}
	if l.Password == nil {
		pw := d.pwSet
		l.Password = &pw
	} else {
		pw := *l.Password
		l.Password = &pw
	}
	if err := validateListing(l); err != nil {
		return nil, err
	}
	return &l, nil
}

func (d *hostDirectory) roomLocked() DirMessage {
	return DirMessage{T: DirRoom, Code: d.code, Name: d.cfg.Name, N: d.cfg.Players, Max: d.cfg.Max, PW: *d.cfg.Password}
}

// set applies a listing (nil unlists). Before the room is open it only
// stores it.
func (d *hostDirectory) set(l *Listing) error {
	var cfg *Listing
	if l != nil {
		var err error
		if cfg, err = d.resolve(*l); err != nil {
			return err
		}
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.closed {
		return ErrHostClosed
	}
	d.cfg = cfg
	if cfg != nil {
		d.pow = cfg.Pow
	}
	if !d.open {
		return nil
	}
	switch {
	case cfg == nil:
		if d.bus != nil {
			d.bus.Publish(DirMessage{T: DirGone, Code: d.code}.Encode(), d.pow)
			d.bus.Close()
			d.bus = nil
		}
	case d.bus == nil:
		d.startLocked()
	case d.roomLocked() != d.last:
		d.announceLocked()
	}
	return nil
}

// setOpen: the room is reachable; list it if it is listed.
func (d *hostDirectory) setOpen() {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.open || d.closed {
		return
	}
	d.open = true
	if d.cfg != nil {
		d.startLocked()
	}
}

func (d *hostDirectory) startLocked() {
	bus, err := d.factory(DirTopicOf(d.app), DirBusHandlers{
		Message: d.onMessage,
		Log: func(relay, what string) {
			d.logf(relay + ": " + what)
		},
	})
	if err != nil {
		d.logf("directory: " + err.Error())
		return
	}
	d.bus = bus
	d.announceLocked()
	if !d.ticking {
		d.ticking = true
		go d.tick()
	}
}

// announceLocked publishes the room now; the 30 s timer and the reply to ls
// count it.
func (d *hostDirectory) announceLocked() {
	m := d.roomLocked()
	d.bus.Publish(m.Encode(), d.pow)
	d.last = m
	d.lastAt = d.clock()
}

func (d *hostDirectory) tick() {
	t := time.NewTicker(dirAnnounceEvery)
	defer t.Stop()
	for {
		select {
		case <-d.ctx.Done():
			return
		case <-t.C:
			d.mu.Lock()
			if d.bus != nil && !d.closed {
				d.announceLocked()
			}
			d.mu.Unlock()
		}
	}
}

// onMessage answers an ls: at most once per 10 s, after a random delay.
func (d *hostDirectory) onMessage(text string, _ EventInfo) {
	m, ok := ParseDirMessage(text)
	if !ok || m.T != DirLs {
		return
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.bus == nil || d.closed || d.pending || d.clock().Sub(d.lastAt) < dirReplyGap {
		return
	}
	d.pending = true
	time.AfterFunc(d.jitter(), d.reply)
}

func (d *hostDirectory) reply() {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.pending = false
	if d.bus == nil || d.closed || d.clock().Sub(d.lastAt) < dirReplyGap {
		return
	}
	d.announceLocked()
}

// close publishes gone (best effort) and closes the subscription.
func (d *hostDirectory) close() {
	d.mu.Lock()
	if d.closed {
		d.mu.Unlock()
		return
	}
	d.closed = true
	bus, pow := d.bus, d.pow
	d.bus = nil
	d.mu.Unlock()
	if bus != nil {
		bus.Publish(DirMessage{T: DirGone, Code: d.code}.Encode(), pow)
		bus.Close()
	}
}

// randomDelay is a uniform delay in [0, 2 s].
func randomDelay() time.Duration {
	var b [4]byte
	if _, err := rand.Read(b[:]); err != nil {
		return 0
	}
	return time.Duration(binary.BigEndian.Uint32(b[:])%2001) * time.Millisecond
}

// ---- the lister (section 11.5) ----

// RoomEntry is a listed room as a lister shows it.
type RoomEntry struct {
	Code     string
	Name     string
	Players  int
	Max      int
	Password bool
	Pow      int       // proof-of-work bits of its latest room message
	Seen     time.Time // when its latest room message arrived
}

// ListOptions configures ListRooms.
type ListOptions struct {
	// App is the application id; the directory is per application.
	App string
	// MinPow is the least proof of work accepted, 16 (DefaultMinPow) when zero.
	MinPow int
	// Bus is the directory transport; the default relays when nil.
	Bus DirBusFactory
	// Relays for the default transport; DefaultRelays when empty.
	Relays []string
	// Log receives diagnostic lines; may be nil.
	Log func(line string)
	// OnChange is called (not under a lock) when the list changes, including
	// when an entry expires. May be nil.
	OnChange func()

	clock func() time.Time // tests inject one; time.Now when nil
}

type dirEntry struct {
	RoomEntry
	pubkey string
}

// Lister follows the directory of an application.
type Lister struct {
	opts   ListOptions
	now    func() time.Time
	ctx    context.Context
	cancel context.CancelFunc

	mu      sync.Mutex
	bus     DirBus
	entries map[string]*dirEntry
	ready   bool
	lastLs  time.Time
	closed  bool
}

// ListRooms subscribes to the directory of opts.App and asks the hosts for
// their rooms. Close the Lister when done; cancelling ctx closes it too.
func ListRooms(ctx context.Context, opts ListOptions) (*Lister, error) {
	if err := checkApp(opts.App); err != nil {
		return nil, err
	}
	if opts.MinPow == 0 {
		opts.MinPow = DefaultMinPow
	}
	if opts.MinPow < 1 || opts.MinPow > maxPow {
		return nil, fmt.Errorf("atyha: MinPow is 1 to %d bits", maxPow)
	}
	factory := opts.Bus
	if factory == nil {
		factory = NostrDirBus(NostrOptions{Relays: opts.Relays})
	}
	now := opts.clock
	if now == nil {
		now = time.Now
	}
	lctx, cancel := context.WithCancel(ctx)
	l := &Lister{opts: opts, now: now, ctx: lctx, cancel: cancel, entries: map[string]*dirEntry{}}
	l.mu.Lock()
	bus, err := factory(DirTopicOf(opts.App), DirBusHandlers{
		Message: l.onMessage,
		Ready:   l.onReady,
		Log: func(relay, what string) {
			if opts.Log != nil {
				opts.Log(relay + ": " + what)
			}
		},
	})
	if err != nil {
		l.mu.Unlock()
		cancel()
		return nil, err
	}
	l.bus = bus
	l.mu.Unlock()
	go l.loop()
	return l, nil
}

func (l *Lister) notify() {
	if l.opts.OnChange != nil {
		l.opts.OnChange()
	}
}

// onReady: subscribed on one relay; ask for the rooms.
func (l *Lister) onReady() {
	l.mu.Lock()
	defer l.mu.Unlock()
	if l.ready || l.closed {
		return
	}
	l.ready = true
	l.sendLsLocked()
}

func (l *Lister) sendLsLocked() {
	l.bus.Publish(DirMessage{T: DirLs}.Encode(), 0)
	l.lastLs = l.now()
}

// loop expires entries every second and asks again every 20 s.
func (l *Lister) loop() {
	defer l.Close()
	t := time.NewTicker(time.Second)
	defer t.Stop()
	for {
		select {
		case <-l.ctx.Done():
			return
		case <-t.C:
			l.mu.Lock()
			changed := l.pruneLocked(l.now())
			if l.ready && !l.closed && l.now().Sub(l.lastLs) >= dirLsEvery {
				l.sendLsLocked()
			}
			l.mu.Unlock()
			if changed {
				l.notify()
			}
		}
	}
}

// onMessage applies one directory event (section 11.5, steps 2 to 5).
func (l *Lister) onMessage(text string, ev EventInfo) {
	if ev.Pow < l.opts.MinPow {
		return
	}
	now := l.now()
	if d := ev.CreatedAt - now.Unix(); d < -dirSkew || d > dirSkew {
		return
	}
	m, ok := ParseDirMessage(text)
	if !ok {
		return
	}
	l.mu.Lock()
	if l.closed {
		l.mu.Unlock()
		return
	}
	changed := l.pruneLocked(now)
	switch m.T {
	case DirRoom:
		changed = l.roomLocked(m, ev, now) || changed
	case DirGone:
		if e, ok := l.entries[m.Code]; ok && e.pubkey == ev.Pubkey {
			delete(l.entries, m.Code)
			changed = true
		}
	}
	l.mu.Unlock()
	if changed {
		l.notify()
	}
}

// roomLocked: first seen pubkey wins; the same pubkey replaces its entry;
// a full list gives its place to a room with more proof of work only.
func (l *Lister) roomLocked(m DirMessage, ev EventInfo, now time.Time) bool {
	entry := RoomEntry{Code: m.Code, Name: m.Name, Players: m.N, Max: m.Max, Password: m.PW, Pow: ev.Pow, Seen: now}
	if e, ok := l.entries[m.Code]; ok {
		if e.pubkey != ev.Pubkey {
			return false
		}
		e.RoomEntry = entry
		return true
	}
	mine := 0
	for _, e := range l.entries {
		if e.pubkey == ev.Pubkey {
			mine++
		}
	}
	if mine >= dirPerPubkey {
		return false
	}
	if len(l.entries) >= dirMaxEntries {
		weakest := l.weakestLocked()
		if ev.Pow <= weakest.Pow {
			return false
		}
		delete(l.entries, weakest.Code)
	}
	l.entries[m.Code] = &dirEntry{RoomEntry: entry, pubkey: ev.Pubkey}
	return true
}

// weakestLocked is the entry with the fewest proof-of-work bits (then the
// oldest, then the lowest code).
func (l *Lister) weakestLocked() RoomEntry {
	var w *dirEntry
	for _, e := range l.entries {
		if w == nil || e.Pow < w.Pow ||
			e.Pow == w.Pow && (e.Seen.Before(w.Seen) || e.Seen.Equal(w.Seen) && e.Code < w.Code) {
			w = e
		}
	}
	return w.RoomEntry
}

// pruneLocked drops the entries whose lifetime (75 s) is over.
func (l *Lister) pruneLocked(now time.Time) bool {
	changed := false
	for code, e := range l.entries {
		if now.Sub(e.Seen) >= dirLifetime {
			delete(l.entries, code)
			changed = true
		}
	}
	return changed
}

// Rooms is the list now, sorted by code. A listing is a hint: the room may
// be gone or full, and joining (Join) tells.
func (l *Lister) Rooms() []RoomEntry {
	now := l.now()
	l.mu.Lock()
	defer l.mu.Unlock()
	out := make([]RoomEntry, 0, len(l.entries))
	for _, e := range l.entries {
		if now.Sub(e.Seen) < dirLifetime {
			out = append(out, e.RoomEntry)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Code < out[j].Code })
	return out
}

// Close stops listing. Rooms still returns the last list.
func (l *Lister) Close() {
	l.mu.Lock()
	if l.closed {
		l.mu.Unlock()
		return
	}
	l.closed = true
	bus := l.bus
	l.mu.Unlock()
	l.cancel()
	bus.Close()
}

func newHostDirectory(h *Host, opts HostOptions) *hostDirectory {
	factory := NostrDirBus(NostrOptions{})
	if opts.Listed != nil && opts.Listed.DirBus != nil {
		factory = opts.Listed.DirBus
	}
	clock := opts.dirClock
	if clock == nil {
		clock = time.Now
	}
	jitter := opts.dirJitter
	if jitter == nil {
		jitter = randomDelay
	}
	return &hostDirectory{
		code:    h.code,
		app:     opts.App,
		pwSet:   opts.Password != "",
		ctx:     h.ctx,
		factory: factory,
		clock:   clock,
		jitter:  jitter,
		logf:    h.log,
	}
}
