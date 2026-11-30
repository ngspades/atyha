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
	// VerifySignatures checks every received event's id and signature. Not
	// needed for security (section 5 authenticates every message that
	// matters), so off by default.
	VerifySignatures bool
	// DialTimeout per connection attempt; 10 s when zero.
	DialTimeout time.Duration
}

const skewSeconds = 60

// NostrBus returns a factory of buses on public Nostr relays.
func NostrBus(opts NostrOptions) BusFactory {
	return func(topic string, h BusHandlers) (Bus, error) {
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
			h:      h,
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
}

type nostrBus struct {
	topic  string
	h      BusHandlers
	opts   NostrOptions
	signer *Signer
	sub    string
	ctx    context.Context
	cancel context.CancelFunc
	wg     sync.WaitGroup

	mu        sync.Mutex
	conns     map[*websocket.Conn]chan []byte
	seen      map[string]struct{}
	seenOrder []string
	ready     bool
	closed    bool
}

func (b *nostrBus) log(url, what string) {
	if b.h.Log != nil {
		b.h.Log(url, what)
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
			if first && b.h.Ready != nil {
				b.h.Ready()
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
	if m, ok := ParseMessage([]byte(ev.Content)); ok && b.h.Message != nil {
		b.h.Message(m)
	}
}

func (b *nostrBus) Publish(m Message) {
	ev, err := b.signer.Sign(time.Now().Unix(), Kind, [][]string{{"x", b.topic}}, string(m.Encode()))
	if err != nil {
		return
	}
	text, err := marshalJSON([]any{"EVENT", ev})
	if err != nil {
		return
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return
	}
	for _, out := range b.conns {
		select {
		case out <- text:
		default: // a stuck relay; the message is sent again soon anyway
		}
	}
}

func (b *nostrBus) Close() {
	b.mu.Lock()
	if b.closed {
		b.mu.Unlock()
		return
	}
	b.closed = true
	conns := make([]*websocket.Conn, 0, len(b.conns))
	for c := range b.conns {
		conns = append(conns, c)
	}
	b.mu.Unlock()
	closeMsg, _ := json.Marshal([]any{"CLOSE", b.sub})
	// say goodbye in the background: Close never blocks its caller
	go func() {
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
	}()
}
