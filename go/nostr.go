package atyha

// The Nostr transport (spec section 8): one room's topic on several public
// relays at once. Publishes atyha messages as ephemeral events signed by a
// key drawn for this bus, and hands every new message of the topic over.

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"math"
	"strings"
	"sync"
	"time"

	"github.com/coder/websocket"
)

// DefaultRelays are the relays of spec section 8.
var DefaultRelays = []string{
	"wss://nos.lol",
	"wss://relay.primal.net",
	"wss://relay.nostr.net",
	"wss://relay.snort.social",
	"wss://nostr.mom",
	"wss://nostr.overmind.lol",
	"wss://bucket.coracle.social",
}

// NostrOptions configures NostrBus.
type NostrOptions struct {
	// Relays to use; DefaultRelays when empty.
	Relays []string
	// VerifySignatures checks every received message event's id and
	// signature. Not needed for security (section 5 authenticates every
	// message that matters), so off by default. Directory events are always
	// checked (NostrDirBus).
	VerifySignatures bool
	// DialTimeout per connection attempt; 10 s when zero.
	DialTimeout time.Duration
}

const skewSeconds = 60

// NostrBus returns a factory of buses on public Nostr relays.
func NostrBus(opts NostrOptions) BusFactory {
	return func(topic string, h BusHandlers) (Bus, error) {
		b, err := newNostrBus(opts, topic, relayHooks{
			event: func(ev Event) {
				if m, ok := ParseMessage([]byte(ev.Content)); ok && h.Message != nil {
					h.Message(m)
				}
			},
			ready: h.Ready,
			log:   h.Log,
		})
		if err != nil {
			return nil, err
		}
		return &messageBus{b}, nil
	}
}

// NostrDirBus returns a factory of directory buses (spec section 11) on
// public Nostr relays: events are checked (id recomputed, BIP-340 signature
// verified, always) and handed over with their proof of work.
func NostrDirBus(opts NostrOptions) DirBusFactory {
	return func(topic string, h DirBusHandlers) (DirBus, error) {
		b, err := newNostrBus(opts, topic, relayHooks{
			event: func(ev Event) {
				info, ok := dirEventInfo(ev)
				if ok && h.Message != nil {
					h.Message(ev.Content, info)
				}
			},
			ready: h.Ready,
			log:   h.Log,
		})
		if err != nil {
			return nil, err
		}
		return &dirNostrBus{nostrBus: b}, nil
	}
}

// dirEventInfo checks the event (section 11.3: its id is recomputed from the
// event and its BIP-340 signature is verified, always: the directory keys
// its rules on pubkey) and counts the leading zero bits of its id.
func dirEventInfo(ev Event) (EventInfo, bool) {
	if VerifyEvent(ev) != nil {
		return EventInfo{}, false
	}
	return EventInfo{ID: ev.ID, Pubkey: ev.Pubkey, CreatedAt: ev.CreatedAt, Pow: LeadingZeroBits(ev.ID)}, true
}

// relayHooks are what the relay core reports to its user.
type relayHooks struct {
	event func(ev Event) // a new, checked event of the topic
	ready func()         // called once, when the first relay confirmed the subscription
	log   func(relay, what string)
}

func newNostrBus(opts NostrOptions, topic string, hooks relayHooks) (*nostrBus, error) {
	relays := opts.Relays
	if len(relays) == 0 {
		relays = DefaultRelays
	}
	if len(relays) == 0 {
		return nil, errors.New("atyha: no relays")
	}
	sub := make([]byte, 8)
	if _, err := rand.Read(sub); err != nil {
		return nil, err
	}
	ctx, cancel := context.WithCancel(context.Background())
	b := &nostrBus{
		topic:  topic,
		hooks:  hooks,
		opts:   opts,
		signer: NewSigner(),
		sub:    hex.EncodeToString(sub),
		ctx:    ctx,
		cancel: cancel,
		conns:  map[*websocket.Conn]chan []byte{},
		seen:   map[string]struct{}{},
	}
	for _, url := range relays {
		b.wg.Add(1)
		go b.run(url)
	}
	return b, nil
}

// messageBus is a nostrBus carrying atyha messages (section 8).
type messageBus struct{ *nostrBus }

// dirNostrBus is a nostrBus carrying directory messages (section 11).
type dirNostrBus struct {
	*nostrBus
	queue jobQueue
}

type nostrBus struct {
	topic  string
	hooks  relayHooks
	opts   NostrOptions
	signer *Signer
	sub    string
	ctx    context.Context
	cancel context.CancelFunc
	wg     sync.WaitGroup
	// pending counts publishes still being mined; Close waits for them.
	pending sync.WaitGroup

	mu        sync.Mutex
	conns     map[*websocket.Conn]chan []byte
	seen      map[string]struct{}
	seenOrder []string
	ready     bool
	closed    bool
}

func (b *nostrBus) log(url, what string) {
	if b.hooks.log != nil {
		b.hooks.log(url, what)
	}
}

// run keeps one relay connected until the bus closes or the relay is retired.
func (b *nostrBus) run(url string) {
	defer b.wg.Done()
	attempt := 0
	for {
		retired, rateLimited, opened := b.session(url)
		if retired || b.ctx.Err() != nil {
			return
		}
		if opened {
			attempt = 0
		}
		wait := time.Duration(math.Min(30_000, 2_000*math.Pow(2, float64(attempt)))) * time.Millisecond
		if rateLimited {
			wait = 60 * time.Second
		}
		attempt++
		select {
		case <-b.ctx.Done():
			return
		case <-time.After(wait):
		}
	}
}

func refusal(why string) (retire, rateLimited bool) {
	for _, p := range []string{"blocked:", "restricted:", "auth-required:", "pow:"} {
		if strings.HasPrefix(why, p) {
			return true, false
		}
	}
	return false, strings.HasPrefix(why, "rate-limited:")
}

// session is one connection to a relay, until it ends.
func (b *nostrBus) session(url string) (retired, rateLimited, opened bool) {
	dt := b.opts.DialTimeout
	if dt == 0 {
		dt = 10 * time.Second
	}
	dctx, dcancel := context.WithTimeout(b.ctx, dt)
	conn, _, err := websocket.Dial(dctx, url, nil)
	dcancel()
	if err != nil {
		if b.ctx.Err() == nil {
			b.log(url, "connection error: "+err.Error())
		}
		return false, false, false
	}
	defer conn.CloseNow()
	conn.SetReadLimit(1 << 20)

	since := time.Now().Unix() - skewSeconds
	req, _ := json.Marshal([]any{"REQ", b.sub, map[string]any{"kinds": []int{Kind}, "#x": []string{b.topic}, "since": since}})
	wctx, wcancel := context.WithTimeout(b.ctx, dt)
	err = conn.Write(wctx, websocket.MessageText, req)
	wcancel()
	if err != nil {
		return false, false, false
	}

	out := make(chan []byte, 64)
	b.mu.Lock()
	if b.closed {
		b.mu.Unlock()
		return false, false, true
	}
	b.conns[conn] = out
	b.mu.Unlock()
	defer func() {
		b.mu.Lock()
		delete(b.conns, conn)
		b.mu.Unlock()
	}()

	// the writer: events published while this connection is up
	sctx, scancel := context.WithCancel(b.ctx)
	defer scancel()
	go func() {
		for {
			select {
			case <-sctx.Done():
				return
			case text := <-out:
				wctx, wcancel := context.WithTimeout(sctx, 10*time.Second)
				err := conn.Write(wctx, websocket.MessageText, text)
				wcancel()
				if err != nil {
					conn.CloseNow()
					return
				}
			}
		}
	}()

	for {
		_, data, err := conn.Read(b.ctx)
		if err != nil {
			return retired, rateLimited, true
		}
		var m []json.RawMessage
		if json.Unmarshal(data, &m) != nil || len(m) < 2 {
			continue
		}
		var typ, s1 string
		json.Unmarshal(m[0], &typ)
		json.Unmarshal(m[1], &s1)
		switch typ {
		case "EOSE":
			if s1 != b.sub {
				continue
			}
			b.log(url, "subscribed")
			b.mu.Lock()
			first := !b.ready && !b.closed
			b.ready = true
			b.mu.Unlock()
			if first && b.hooks.ready != nil {
				b.hooks.ready()
			}
		case "EVENT":
			if s1 == b.sub && len(m) >= 3 {
				b.event(m[2])
			}
		case "OK":
			var ok bool
			if len(m) < 3 || json.Unmarshal(m[2], &ok) != nil || ok {
				continue
			}
			var why string
			if len(m) >= 4 {
				json.Unmarshal(m[3], &why)
			}
			b.log(url, "refused: "+why)
			r, rl := refusal(why)
			rateLimited = rateLimited || rl
			if r {
				b.log(url, "dropped for this session")
				return true, rateLimited, true
			}
		case "CLOSED":
			if s1 != b.sub {
				continue
			}
			var why string
			if len(m) >= 3 {
				json.Unmarshal(m[2], &why)
			}
			b.log(url, "subscription closed: "+why)
			r, rl := refusal(why)
			return r, rateLimited || rl, true
		case "NOTICE":
			b.log(url, "notice: "+s1)
		}
	}
}

func (b *nostrBus) event(raw json.RawMessage) {
	var ev Event
	if json.Unmarshal(raw, &ev) != nil || ev.ID == "" {
		return
	}
	if ev.Kind != Kind {
		return
	}
	hasTopic := false
	for _, t := range ev.Tags {
		if len(t) >= 2 && t[0] == "x" && t[1] == b.topic {
			hasTopic = true
		}
	}
	if !hasTopic {
		return
	}
	now := time.Now().Unix()
	if ev.CreatedAt > now+skewSeconds || ev.CreatedAt < now-skewSeconds {
		return
	}
	b.mu.Lock()
	if _, dup := b.seen[ev.ID]; dup || b.closed {
		b.mu.Unlock()
		return
	}
	b.seen[ev.ID] = struct{}{}
	b.seenOrder = append(b.seenOrder, ev.ID)
	if len(b.seenOrder) > 4096 {
		for _, id := range b.seenOrder[:len(b.seenOrder)-1024] {
			delete(b.seen, id)
		}
		b.seenOrder = append([]string(nil), b.seenOrder[len(b.seenOrder)-1024:]...)
	}
	b.mu.Unlock()
	if ev.Pubkey == b.signer.Pubkey {
		return // our own, echoed back
	}
	if b.opts.VerifySignatures && VerifyEvent(ev) != nil {
		return
	}
	if b.hooks.event != nil {
		b.hooks.event(ev)
	}
}

// broadcast sends an event to every connected relay; a stuck relay misses
// it, and the message is sent again soon anyway.
func (b *nostrBus) broadcast(ev Event) {
	text, err := marshalJSON([]any{"EVENT", ev})
	if err != nil {
		return
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	for _, out := range b.conns {
		select {
		case out <- text:
		default:
		}
	}
}

// Publish sends an atyha message as an event signed by this bus's key.
func (b *messageBus) Publish(m Message) {
	b.mu.Lock()
	closed := b.closed
	b.mu.Unlock()
	if closed {
		return
	}
	ev, err := b.signer.Sign(time.Now().Unix(), Kind, [][]string{{"x", b.topic}}, string(m.Encode()))
	if err != nil {
		return
	}
	b.broadcast(ev)
}

// Publish mines the proof of work of text in the background and sends it:
// tags [["x", topic], ["nonce", n, pow]] (NIP-13), or no nonce when pow is 0.
func (b *dirNostrBus) Publish(text string, pow int) {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return
	}
	b.pending.Add(1)
	b.queue.add(func() {
		defer b.pending.Done()
		createdAt := time.Now().Unix()
		tags, ok := mineTags(b.ctx, b.signer.Pubkey, createdAt, [][]string{{"x", b.topic}}, text, pow)
		if !ok {
			return
		}
		ev, err := b.signer.Sign(createdAt, Kind, tags, text)
		if err != nil {
			return
		}
		b.broadcast(ev)
	})
}

// Flushed: as DirBusFlusher.
func (b *dirNostrBus) Flushed() <-chan struct{} {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.queue.flushed()
}

// Close ends the subscription. It never blocks its caller: publishes still
// being mined are sent first (for at most 10 s), then the relays are told
// goodbye.
func (b *nostrBus) Close() {
	b.mu.Lock()
	if b.closed {
		b.mu.Unlock()
		return
	}
	b.closed = true
	b.mu.Unlock()
	go b.shutdown()
}

func (b *nostrBus) shutdown() {
	done := make(chan struct{})
	go func() {
		b.pending.Wait()
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(10 * time.Second):
	}
	b.mu.Lock()
	conns := make([]*websocket.Conn, 0, len(b.conns))
	for c := range b.conns {
		conns = append(conns, c)
	}
	b.mu.Unlock()
	closeMsg, _ := json.Marshal([]any{"CLOSE", b.sub})
	var wg sync.WaitGroup
	for _, c := range conns {
		wg.Add(1)
		go func(c *websocket.Conn) {
			defer wg.Done()
			ctx, cancel := context.WithTimeout(context.Background(), time.Second)
			c.Write(ctx, websocket.MessageText, closeMsg)
			cancel()
			c.CloseNow()
		}(c)
	}
	wg.Wait()
	b.cancel()
}
