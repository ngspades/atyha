package atyha

// The host side of the exchange (spec section 7.2), over any Bus. Nothing
// here knows WebRTC: the application turns an offer SDP into an answer SDP.

import (
	"context"
	"crypto/rand"
	"errors"
	"sync"
	"time"
)

// OfferInfo is a joiner's offer whose code and password were right.
type OfferInfo struct {
	SDP    string
	Meta   Meta   // the joiner's meta, nil when it sent none
	Joiner string // the joiner's peer id for this attempt
}

// OfferReply is an answer SDP, or a refusal (Reject non-empty) the joiner is
// shown.
type OfferReply struct {
	SDP    string
	Reject string
}

// HostOptions configures a Host.
type HostOptions struct {
	// App is the application id (non-empty, at most 64 bytes).
	App string
	// Code is canonical or typed; a fresh one when empty.
	Code string
	// Password: "" means the code alone opens the room.
	Password string
	// ICE is sent to joiners so they use the same STUN/TURN.
	ICE []IceServer
	// Meta is sent to every joiner whose password was right.
	Meta Meta
	// OnOffer is the application's answer to an offer. It runs on its own
	// goroutine; ctx ends when the host closes. An error becomes a refusal.
	OnOffer func(ctx context.Context, offer OfferInfo) (OfferReply, error)
	// OnOpen: the room is reachable (a relay confirmed the subscription).
	OnOpen func()
	// HelloBudget is the number of hellos answered per minute (spec 7.4); 20
	// when zero.
	HelloBudget int
	// Bus is the transport; NostrBus on the default relays when nil.
	Bus BusFactory
	// Log receives diagnostic lines; may be nil.
	Log func(line string)
	// Listed lists the room in the directory (spec section 11) once it is
	// open; nil keeps it unlisted. List, Unlist and SetListing change that
	// later.
	Listed *Listing

	dirClock  func() time.Time     // tests inject one; time.Now when nil
	dirJitter func() time.Duration // tests inject one; randomDelay when nil
}

type attempt struct {
	joiner string
	sid    []byte
	keys   Keys
	pake   Message
	reply  *Message
	busy   bool
	at     time.Time
}

// Host is an open room.
type Host struct {
	code   string
	opts   HostOptions
	id     string
	bus    Bus
	ctx    context.Context
	cancel context.CancelFunc
	opened chan struct{}

	dir *hostDirectory

	mu       sync.Mutex
	attempts map[string]*attempt
	hellos   []time.Time
	isOpen   bool
}

// ErrNotACode: the code given is not a room code.
var ErrNotACode = errors.New("atyha: not a room code")

func checkApp(app string) error {
	if app == "" || len(app) > 64 {
		return errors.New("atyha: the application id must be 1 to 64 bytes")
	}
	return nil
}

// NewHost opens a room. Close it when done.
func NewHost(opts HostOptions) (*Host, error) {
	if err := checkApp(opts.App); err != nil {
		return nil, err
	}
	if opts.OnOffer == nil {
		return nil, errors.New("atyha: HostOptions.OnOffer is required")
	}
	code := GenerateCode()
	if opts.Code != "" {
		var ok bool
		if code, ok = ParseCode(opts.Code); !ok {
			return nil, ErrNotACode
		}
	}
	if opts.HelloBudget == 0 {
		opts.HelloBudget = 20
	}
	id := make([]byte, 16)
	if _, err := rand.Read(id); err != nil {
		return nil, err
	}
	ctx, cancel := context.WithCancel(context.Background())
	h := &Host{code: code, opts: opts, id: B64u(id), ctx: ctx, cancel: cancel, opened: make(chan struct{}), attempts: map[string]*attempt{}}
	h.dir = newHostDirectory(h, opts)
	if opts.Listed != nil {
		if err := h.dir.list(opts.Listed); err != nil {
			cancel()
			return nil, err
		}
	}
	factory := opts.Bus
	if factory == nil {
		factory = NostrBus(NostrOptions{})
	}
	bus, err := factory(TopicOf(opts.App, code), BusHandlers{
		Message: h.onMessage,
		Ready:   h.onReady,
		Log: func(relay, what string) {
			h.log(relay + ": " + what)
		},
	})
	if err != nil {
		cancel()
		return nil, err
	}
	h.mu.Lock()
	h.bus = bus
	h.mu.Unlock()
	go h.sweep()
	return h, nil
}

// List lists the room in the directory (spec section 11.4): now when it is
// open, else when it opens. With nil it lists again what was listed before
// Unlist, with the changes SetListing made since (ErrNoListing when there
// never was a listing); on a room that is listed, nil does nothing and a
// listing is ErrListed. Each listing is a new directory subscription with a
// new key, announced once the gone of the one before was sent (List does not
// wait for that). An error, a bad value included, changes nothing.
func (h *Host) List(l *Listing) error { return h.dir.list(l) }

// Unlist stops listing the room and keeps it open: it sends gone (best
// effort) and ends the directory subscription. Joining by code still works.
// Nothing happens when the room is not listed.
func (h *Host) Unlist() { h.dir.unlist() }

// Listed reports whether the room is listed now (or will be, once it opens).
func (h *Host) Listed() bool { return h.dir.isListed() }

// SetListing changes the listing's Name, Players and Max (Max is required,
// nil Players means 1); Password and Pow stay as they were when the listing
// started (they are only checked). The room is announced at once when they
// differ; after Unlist, or before the room is open, the change is only kept.
// On a host that never had a listing it starts the first one, with every
// field of l. A bad value is an error and changes nothing.
func (h *Host) SetListing(l Listing) error { return h.dir.change(l) }

// Code is the room's canonical code (DisplayCode formats it).
func (h *Host) Code() string { return h.code }

// IsOpen reports whether a relay confirmed the subscription.
func (h *Host) IsOpen() bool {
	h.mu.Lock()
	defer h.mu.Unlock()
	return h.isOpen
}

// Opened is closed once the room is reachable.
func (h *Host) Opened() <-chan struct{} { return h.opened }

// Close ends the room, and its listing (gone) if it is listed.
func (h *Host) Close() {
	h.cancel()
	h.mu.Lock()
	bus := h.bus
	h.mu.Unlock()
	if bus != nil {
		bus.Close()
	}
	h.dir.close()
}

func (h *Host) log(line string) {
	if h.opts.Log != nil {
		h.opts.Log(line)
	}
}

func (h *Host) publish(m Message) {
	h.mu.Lock()
	bus := h.bus
	h.mu.Unlock()
	if bus != nil && h.ctx.Err() == nil {
		bus.Publish(m)
	}
}

func (h *Host) onReady() {
	h.mu.Lock()
	first := !h.isOpen
	h.isOpen = true
	h.mu.Unlock()
	if first {
		close(h.opened)
		h.dir.setOpen()
		if h.opts.OnOpen != nil {
			h.opts.OnOpen()
		}
	}
}

// sweep forgets attempts older than 60 s.
func (h *Host) sweep() {
	t := time.NewTicker(10 * time.Second)
	defer t.Stop()
	for {
		select {
		case <-h.ctx.Done():
			return
		case <-t.C:
			old := time.Now().Add(-60 * time.Second)
			h.mu.Lock()
			for sid, a := range h.attempts {
				if a.at.Before(old) {
					delete(h.attempts, sid)
				}
			}
			h.mu.Unlock()
		}
	}
}

func (h *Host) onMessage(m Message) {
	if h.ctx.Err() != nil {
		return
	}
	switch {
	case m.T == THello:
		h.onHello(m)
	case m.T == TOffer && m.To == h.id:
		h.onOffer(m)
	}
}

func (h *Host) onHello(m Message) {
	h.mu.Lock()
	if known, ok := h.attempts[m.Sid]; ok {
		h.mu.Unlock()
		if known.joiner == m.From {
			h.publish(known.pake)
		}
		return
	}
	now := time.Now()
	kept := h.hellos[:0]
	for _, t := range h.hellos {
		if t.After(now.Add(-60 * time.Second)) {
			kept = append(kept, t)
		}
	}
	h.hellos = kept
	if len(h.hellos) >= h.opts.HelloBudget {
		h.mu.Unlock()
		h.log("hello ignored: over the budget")
		return
	}
	h.hellos = append(h.hellos, now)
	sid, _ := Unb64u(m.Sid)
	Ya, _ := Unb64u(m.Y)
	Yb, keys, err := HostRespond(h.opts.App, h.code, h.opts.Password, sid, Ya, nil)
	if err != nil {
		h.mu.Unlock()
		return
	}
	payload := pakePayload{ICE: h.opts.ICE, Meta: h.opts.Meta}
	c, err := Seal(keys.HJ, 0, TPake, sid, payload)
	if err != nil {
		h.mu.Unlock()
		h.log("cannot encode the pake payload: " + err.Error())
		return
	}
	pake := Message{V: 1, T: TPake, Sid: m.Sid, From: h.id, To: m.From, Y: B64u(Yb), C: c}
	h.attempts[m.Sid] = &attempt{joiner: m.From, sid: sid, keys: keys, pake: pake, at: now}
	h.mu.Unlock()
	h.publish(pake)
}

func (h *Host) onOffer(m Message) {
	h.mu.Lock()
	a, ok := h.attempts[m.Sid]
	if !ok || a.joiner != m.From {
		h.mu.Unlock()
		return
	}
	if a.reply != nil {
		reply := *a.reply
		h.mu.Unlock()
		h.publish(reply)
		return
	}
	if a.busy {
		h.mu.Unlock()
		return
	}
	plain, err := OpenBytes(a.keys.JH, 0, TOffer, a.sid, m.C)
	var p offerPayload
	if err != nil || !field(plain, "sdp", &p.SDP) {
		h.mu.Unlock()
		return // wrong password, or forged
	}
	a.busy = true
	h.mu.Unlock()

	go func() {
		info := OfferInfo{SDP: p.SDP, Meta: metaField(plain), Joiner: m.From}
		reply, err := h.opts.OnOffer(h.ctx, info)
		if err != nil {
			h.log("OnOffer failed: " + err.Error())
			reply = OfferReply{Reject: "the host could not answer"}
		}
		base := Message{V: 1, Sid: m.Sid, From: h.id, To: m.From}
		if reply.Reject != "" {
			base.T = TReject
			base.C, err = Seal(a.keys.HJ, 1, TReject, a.sid, rejectPayload{Reason: reply.Reject})
		} else {
			base.T = TAnswer
			base.C, err = Seal(a.keys.HJ, 1, TAnswer, a.sid, answerPayload{SDP: reply.SDP})
		}
		if err != nil {
			return
		}
		h.mu.Lock()
		a.reply = &base
		a.at = time.Now()
		h.mu.Unlock()
		h.publish(base)
	}()
}
