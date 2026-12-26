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
	// DefaultHostPow is what a host mines (Listing.Pow nil).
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
	dirMaxTombstones = 256
	dirLifetime      = 75 * time.Second
	dirSkew          = 60 // seconds
	dirAnnounceEvery = 30 * time.Second
	dirLsEvery       = 20 * time.Second
	dirReplyGap      = 10 * time.Second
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

// validName: at most 32 code points, valid UTF-8, no control characters
// (section 11.2).
func validName(s string) bool {
	if !utf8.ValidString(s) || utf8.RuneCountInString(s) > dirMaxName {
		return false
	}
	for _, r := range s {
		if unicode.IsControl(r) {
			return false
		}
	}
	return true
}

// isCanonicalCode: exactly 8 symbols of the alphabet, no dash, no lower case
// (section 11.2, section 3).
func isCanonicalCode(s string) bool {
	if len(s) != CodeLength {
		return false
	}
	for i := 0; i < len(s); i++ {
		if strings.IndexByte(Alphabet, s[i]) < 0 {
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

// maxJSONInt stands for any integer too large for the protocol's ranges.
const maxJSONInt = 1 << 20

// jsonInteger reads a JSON number whose value is an integer, whatever its
// spelling (1, 1.0, 1e0 are the same). It returns the value, clipped to
// -1 or maxJSONInt when it is outside the range the protocol can use, and
// false when raw is not a number or its value is not an integer.
func jsonInteger(raw json.RawMessage) (int, bool) {
	if len(raw) == 0 || raw[0] == '"' {
		return 0, false
	}
	var num json.Number
	if json.Unmarshal(raw, &num) != nil || num == "" {
		return 0, false
	}
	s := string(num)
	neg := strings.HasPrefix(s, "-")
	s = strings.TrimPrefix(s, "-")
	mant, exp := s, ""
	if i := strings.IndexAny(s, "eE"); i >= 0 {
		mant, exp = s[:i], s[i+1:]
	}
	whole, frac := mant, ""
	if i := strings.IndexByte(mant, '.'); i >= 0 {
		whole, frac = mant[:i], mant[i+1:]
	}
	digits := strings.TrimLeft(whole+frac, "0")
	if digits == "" {
		return 0, true // zero, whatever its spelling
	}
	e := 0
	if exp != "" {
		n, err := strconv.Atoi(exp)
		if err != nil || n > 100000 || n < -100000 {
			if strings.HasPrefix(exp, "-") {
				return 0, false // a tiny non-zero value is no integer
			}
			return sign(maxJSONInt, neg), true
		}
		e = n
	}
	// the value is digits * 10^shift
	shift := e - len(frac)
	L := len(digits)
	if shift >= 0 {
		if L+shift > 4 {
			return sign(maxJSONInt, neg), true
		}
		v, _ := strconv.Atoi(digits + strings.Repeat("0", shift))
		return sign(v, neg), true
	}
	k := -shift
	if k > L || strings.Trim(digits[L-k:], "0") != "" {
		return 0, false // a fraction
	}
	whole2 := digits[:L-k]
	if len(whole2) > 4 {
		return sign(maxJSONInt, neg), true
	}
	v, _ := strconv.Atoi(whole2)
	return sign(v, neg), true
}

// sign returns -1 for a negative value (any negative number is out of range
// for the protocol), v otherwise.
func sign(v int, neg bool) int {
	if neg {
		return -1
	}
	return v
}

// jsonString reads a JSON string (not null, not a number).
func jsonString(raw json.RawMessage) (string, bool) {
	if len(raw) == 0 || raw[0] != '"' {
		return "", false
	}
	var s string
	if json.Unmarshal(raw, &s) != nil {
		return "", false
	}
	return s, true
}

// hasLoneSurrogate reports whether a raw JSON string has a \uXXXX escape
// that is a surrogate not forming a high+low pair. encoding/json would turn
// such an escape into U+FFFD silently, so the raw text is scanned. A "\\"
// is an escaped backslash, never the start of an escape.
func hasLoneSurrogate(raw []byte) bool {
	unit := func(i int) (int, bool) {
		if i+6 > len(raw) || raw[i] != '\\' || raw[i+1] != 'u' {
			return 0, false
		}
		v, err := strconv.ParseUint(string(raw[i+2:i+6]), 16, 32)
		return int(v), err == nil
	}
	for i := 0; i < len(raw); {
		switch {
		case raw[i] != '\\':
			i++
		case i+1 < len(raw) && raw[i+1] == 'u':
			u, ok := unit(i)
			if !ok {
				return true
			}
			switch {
			case u >= 0xDC00 && u <= 0xDFFF:
				return true // a low surrogate without a high one
			case u >= 0xD800 && u <= 0xDBFF:
				lo, ok := unit(i + 6)
				if !ok || lo < 0xDC00 || lo > 0xDFFF {
					return true
				}
				i += 12
			default:
				i += 6
			}
		default:
			i += 2 // \\, \", \n and the like
		}
	}
	return false
}

// ParseDirMessage checks a directory message strictly (section 11.2): v is
// the number 1, t is a known type, and each field of that type is present
// with the right type and value. Unknown fields are ignored.
func ParseDirMessage(text string) (DirMessage, bool) {
	if !utf8.ValidString(text) {
		return DirMessage{}, false
	}
	var raw map[string]json.RawMessage
	if json.Unmarshal([]byte(text), &raw) != nil || raw == nil {
		return DirMessage{}, false
	}
	if v, ok := jsonInteger(raw["v"]); !ok || v != 1 {
		return DirMessage{}, false
	}
	t, ok := jsonString(raw["t"])
	if !ok {
		return DirMessage{}, false
	}
	code := func() (string, bool) {
		s, ok := jsonString(raw["code"])
		return s, ok && isCanonicalCode(s)
	}
	switch t {
	case DirLs:
		return DirMessage{T: t}, true
	case DirGone:
		c, ok := code()
		if !ok {
			return DirMessage{}, false
		}
		return DirMessage{T: t, Code: c}, true
	case DirRoom:
		c, ok := code()
		if !ok {
			return DirMessage{}, false
		}
		name, ok := jsonString(raw["name"])
		if !ok || !validName(name) || hasLoneSurrogate(raw["name"]) {
			return DirMessage{}, false
		}
		n, ok := jsonInteger(raw["n"])
		if !ok {
			return DirMessage{}, false
		}
		size, ok := jsonInteger(raw["max"])
		if !ok || size < 1 || size > 255 || n < 0 || n > size {
			return DirMessage{}, false
		}
		var pw bool
		switch string(raw["pw"]) {
		case "true":
			pw = true
		case "false":
			pw = false
		default:
			return DirMessage{}, false
		}
		return DirMessage{T: t, Code: c, Name: name, N: n, Max: size, PW: pw}, true
	}
	return DirMessage{}, false
}

// ---- the host side (section 11.4) ----

// Listing says how a host lists its room (HostOptions.Listed, List,
// SetListing).
// Max is required; the other fields may be left out, and then take the
// defaults of section 11.4.
type Listing struct {
	// Name is shown to listers: at most 32 code points, no control
	// characters. Empty by default.
	Name string
	// Max is the room's size, 1 to 255. Required.
	Max int
	// Players is how many are in the room now, 0 to Max. Nil means 1.
	Players *int
	// Password says whether the room has a password (shown as pw). Nil means
	// yes when HostOptions.Password is set.
	Password *bool
	// Pow is the proof of work in bits, 1 to 40. Nil means DefaultHostPow.
	Pow *int
	// DirBus is the transport of the directory; the default relays when nil.
	// Used when a listing starts (HostOptions.Listed, List).
	DirBus DirBusFactory
}

var (
	// ErrHostClosed is returned by List and SetListing after the host is
	// closed.
	ErrHostClosed = errors.New("atyha: the host is closed")
	// ErrNoListing: List(nil) on a host that never had a listing.
	ErrNoListing = errors.New("atyha: this host has no listing (set HostOptions.Listed, or pass one to List)")
	// ErrListed: List with a listing on a room that is listed.
	ErrListed = errors.New("atyha: the room is listed already (use SetListing, or Unlist first)")
)

// listing is a resolved Listing.
type listing struct {
	name    string
	max     int
	players int
	pw      bool
	pow     int
}

// resolveListing applies the defaults of section 11.4 and checks every
// value; nothing is clamped. pwSet is whether the host has a password.
func resolveListing(l Listing, pwSet bool) (listing, error) {
	players := 1
	if l.Players != nil {
		players = *l.Players
	}
	switch {
	case !validName(l.Name):
		return listing{}, errors.New("atyha: a listing name is at most 32 characters, with no control characters")
	case l.Max < 1 || l.Max > 255:
		return listing{}, errors.New("atyha: a listing max is required, 1 to 255")
	case players < 0 || players > l.Max:
		return listing{}, errors.New("atyha: a listing players is 0 to max")
	}
	pow := DefaultHostPow
	if l.Pow != nil {
		pow = *l.Pow
	}
	if pow < 1 || pow > maxPow {
		return listing{}, fmt.Errorf("atyha: a listing pow is 1 to %d bits", maxPow)
	}
	pw := pwSet
	if l.Password != nil {
		pw = *l.Password
	}
	return listing{name: l.Name, max: l.Max, players: players, pw: pw, pow: pow}, nil
}

// hostDirectory announces one room while it is listed and open.
type hostDirectory struct {
	code   string
	app    string
	pwSet  bool // HostOptions.Password is not empty
	ctx    context.Context
	clock  func() time.Time
	jitter func() time.Duration
	logf   func(line string)

	mu      sync.Mutex
	open    bool
	closed  bool
	listed  bool
	cfg     *listing      // the last listing, kept while unlisted; nil when there never was one
	factory DirBusFactory // of the last listing
	run     *dirRun       // nil unless the room is open and listed

	// gone is closed once the gone of the listing before was sent or given
	// up; nil when there is none to wait for
	gone <-chan struct{}
}

// dirRun is one listing on the air: its own subscription, and so its own key
// (section 11.4, step 5). What outlives it (a timer, a late message) finds
// that it is no longer hostDirectory.run, and does nothing.
type dirRun struct {
	bus    DirBus
	stop   context.CancelFunc // ends announceUntil
	held   bool               // the gone of the listing before was not sent yet: publish nothing
	last   DirMessage         // the room message last published
	lastAt time.Time          // when it was published
}

func (d *hostDirectory) roomLocked() DirMessage {
	c := d.cfg
	return DirMessage{T: DirRoom, Code: d.code, Name: c.name, N: c.players, Max: c.max, PW: c.pw}
}

// list starts a listing: l, or the last one when l is nil. Before the room
// is open it only stores it. An error changes nothing.
func (d *hostDirectory) list(l *Listing) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	switch {
	case d.closed:
		return ErrHostClosed
	case d.listed && l != nil:
		return ErrListed
	case d.listed:
		return nil
	case l == nil && d.cfg == nil:
		return ErrNoListing
	}
	cfg, factory := d.cfg, d.factory
	if l != nil {
		c, err := resolveListing(*l, d.pwSet)
		if err != nil {
			return err
		}
		d.storeLocked(c, l.DirBus)
	}
	if d.open {
		if err := d.startLocked(); err != nil {
			d.cfg, d.factory = cfg, factory
			return err
		}
	}
	d.listed = true
	return nil
}

// storeLocked keeps the values of a new listing.
func (d *hostDirectory) storeLocked(c listing, factory DirBusFactory) {
	if factory == nil {
		factory = NostrDirBus(NostrOptions{})
	}
	d.cfg, d.factory = &c, factory
}

// change gives the listing a new name, players and max (pw and pow stay,
// though they are checked), and announces it at once when the room is open
// and listed. On a host that never had a listing it starts the first one,
// with every field.
func (d *hostDirectory) change(l Listing) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.closed {
		return ErrHostClosed
	}
	next, err := resolveListing(l, d.pwSet)
	if err != nil {
		return err
	}
	if d.cfg == nil {
		d.storeLocked(next, l.DirBus)
		d.listed = true
	} else {
		next.pw, next.pow = d.cfg.pw, d.cfg.pow
		d.cfg = &next
	}
	switch {
	case !d.open || !d.listed:
	case d.run == nil: // the first listing, or its subscription failed before
		if err := d.startLocked(); err != nil {
			d.logf("directory: " + err.Error())
		}
	case d.roomLocked() != d.run.last:
		d.announceLocked()
	}
	return nil
}

func (d *hostDirectory) isListed() bool {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.listed
}

// setOpen: the room is reachable; start its listing if it has one.
func (d *hostDirectory) setOpen() {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.open || d.closed {
		return
	}
	d.open = true
	if d.listed {
		if err := d.startLocked(); err != nil {
			d.logf("directory: " + err.Error())
		}
	}
}

// startLocked subscribes and publishes the room, once the gone of the
// listing before was sent: a lister that got the room first would keep the
// old entry and ignore the new key.
func (d *hostDirectory) startLocked() error {
	r := &dirRun{}
	bus, err := d.factory(DirTopicOf(d.app), DirBusHandlers{
		Message: func(text string, _ EventInfo) { d.onMessage(r, text) },
		// what was published before a relay was connected reached nobody
		Ready: func() { d.announce(r) },
		Log: func(relay, what string) {
			d.logf(relay + ": " + what)
		},
	})
	if err != nil {
		return err
	}
	ctx, stop := context.WithCancel(d.ctx)
	r.bus, r.stop = bus, stop
	d.run = r
	if d.gone != nil {
		select {
		case <-d.gone:
		default:
			r.held = true
		}
	}
	d.announceLocked()
	go d.announceUntil(ctx, r, d.gone)
	return nil
}

// announceLocked publishes the room now, unless it is held; the reply to ls
// counts it.
func (d *hostDirectory) announceLocked() {
	if d.run.held {
		return
	}
	m := d.roomLocked()
	d.run.bus.Publish(m.Encode(), d.cfg.pow)
	d.run.last = m
	d.run.lastAt = d.clock()
}

// announce publishes the room if r is still its listing.
func (d *hostDirectory) announce(r *dirRun) {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.run == r {
		d.announceLocked()
	}
}

// announceUntil releases r when it is held, then publishes the room every
// 30 s, until ctx ends.
func (d *hostDirectory) announceUntil(ctx context.Context, r *dirRun, gone <-chan struct{}) {
	if gone != nil {
		select {
		case <-ctx.Done():
			return
		case <-gone:
		}
		d.release(r)
	}
	t := time.NewTicker(dirAnnounceEvery)
	defer t.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-t.C:
			d.announce(r)
		}
	}
}

// release publishes the room if r was held and is still its listing.
func (d *hostDirectory) release(r *dirRun) {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.run == r && r.held {
		r.held = false
		d.announceLocked()
	}
}

// onMessage answers an ls: a room is published after a random delay, unless
// one was published in the 10 s before (checked now and when the delay ends).
func (d *hostDirectory) onMessage(r *dirRun, text string) {
	m, ok := ParseDirMessage(text)
	if !ok || m.T != DirLs {
		return
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.run != r || d.clock().Sub(r.lastAt) < dirReplyGap {
		return
	}
	time.AfterFunc(d.jitter(), func() { d.reply(r) })
}

func (d *hostDirectory) reply(r *dirRun) {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.run != r || d.clock().Sub(r.lastAt) < dirReplyGap {
		return
	}
	d.announceLocked()
}

// unlist publishes gone (best effort) and closes the subscription; the
// listing is kept for the next list.
func (d *hostDirectory) unlist() { d.end(false) }

// close is unlist for good.
func (d *hostDirectory) close() { d.end(true) }

func (d *hostDirectory) end(closing bool) {
	d.mu.Lock()
	d.closed = d.closed || closing
	d.listed = false
	r := d.run
	d.run = nil
	if r != nil {
		r.stop()
		// a held listing published nothing to take back, and the next one
		// still waits for the gone it waited for
		if !r.held {
			r.bus.Publish(DirMessage{T: DirGone, Code: d.code}.Encode(), d.cfg.pow)
			d.gone = nil
			if f, ok := r.bus.(DirBusFlusher); ok {
				d.gone = f.Flushed()
			}
		}
	}
	d.mu.Unlock()
	if r != nil {
		r.bus.Close()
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
	// MinPow is the least proof of work accepted, 1 to 40 bits; 16
	// (DefaultMinPow) when zero.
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

// tombstone is an accepted gone (section 11.5, step 4), kept 75 s so that
// older room messages of the same key (relays replay newest first) stay out.
type tombstone struct {
	code      string
	pubkey    string
	createdAt int64
	seen      time.Time
}

type tombKey struct{ code, pubkey string }

// Lister follows the directory of an application.
type Lister struct {
	opts   ListOptions
	now    func() time.Time
	ctx    context.Context
	cancel context.CancelFunc

	mu      sync.Mutex
	bus     DirBus
	entries map[string]*dirEntry
	tombs   map[tombKey]*tombstone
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
		l.buryLocked(m.Code, ev.Pubkey, ev.CreatedAt, now)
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

// roomLocked: a room no newer than a gone of its key is ignored; first seen
// pubkey wins; the same pubkey replaces its entry; a full list gives its
// place to a room with more proof of work only.
func (l *Lister) roomLocked(m DirMessage, ev EventInfo, now time.Time) bool {
	// the room closed after this was sent: its gone came first (a relay
	// replays newest first), or in the same second
	if t, ok := l.tombs[tombKey{m.Code, ev.Pubkey}]; ok && ev.CreatedAt <= t.createdAt {
		return false
	}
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
// oldest, then the lowest code: the code breaks a tie in the time).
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

// buryLocked records the tombstone of a gone, whether or not it removed an
// entry: a repeat keeps the larger created_at and is seen now; at most 256,
// the one seen first (then the lowest code, then pubkey) goes.
func (l *Lister) buryLocked(code, pubkey string, createdAt int64, now time.Time) {
	k := tombKey{code, pubkey}
	if t, ok := l.tombs[k]; ok {
		if createdAt > t.createdAt {
			t.createdAt = createdAt
		}
		t.seen = now
		return
	}
	if l.tombs == nil {
		l.tombs = map[tombKey]*tombstone{}
	}
	if len(l.tombs) >= dirMaxTombstones {
		var low *tombstone
		for _, t := range l.tombs {
			if low == nil || t.seen.Before(low.seen) ||
				t.seen.Equal(low.seen) && (t.code < low.code || t.code == low.code && t.pubkey < low.pubkey) {
				low = t
			}
		}
		delete(l.tombs, tombKey{low.code, low.pubkey})
	}
	l.tombs[k] = &tombstone{code: code, pubkey: pubkey, createdAt: createdAt, seen: now}
}

// pruneLocked drops the entries and tombstones whose lifetime (75 s) is
// over; true when an entry went.
func (l *Lister) pruneLocked(now time.Time) bool {
	for k, t := range l.tombs {
		if now.Sub(t.seen) >= dirLifetime {
			delete(l.tombs, k)
		}
	}
	changed := false
	for code, e := range l.entries {
		if now.Sub(e.Seen) >= dirLifetime {
			delete(l.entries, code)
			changed = true
		}
	}
	return changed
}

// Rooms is the list now, sorted by code (byte order). A listing is a hint:
// the room may be gone or full, and joining (Join) tells.
func (l *Lister) Rooms() []RoomEntry {
	l.mu.Lock()
	changed := l.pruneLocked(l.now())
	out := make([]RoomEntry, 0, len(l.entries))
	for _, e := range l.entries {
		out = append(out, e.RoomEntry)
	}
	l.mu.Unlock()
	if changed {
		l.notify()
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
	clock := opts.dirClock
	if clock == nil {
		clock = time.Now
	}
	jitter := opts.dirJitter
	if jitter == nil {
		jitter = randomDelay
	}
	return &hostDirectory{
		code:   h.code,
		app:    opts.App,
		pwSet:  opts.Password != "",
		ctx:    h.ctx,
		clock:  clock,
		jitter: jitter,
		logf:   h.log,
	}
}
