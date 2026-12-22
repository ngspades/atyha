package atyha

import (
	"context"
	"sync"
	"time"
)

// Bus is what the session layer needs of a transport: one room's topic.
// NostrBus is the real one; MemoryHub makes in-memory ones for tests.
type Bus interface {
	Publish(m Message)
	Close()
}

// BusHandlers are called by a bus, from its own goroutines.
type BusHandlers struct {
	// Message is a new message of the topic (not one this bus published).
	Message func(m Message)
	// Ready: the first relay confirmed the subscription, so messages published
	// from now on will be heard. Called once.
	Ready func()
	// Log is for logs: the relay url and what happened. May be nil.
	Log func(relay, what string)
}

// BusFactory opens a bus on a topic.
type BusFactory func(topic string, h BusHandlers) (Bus, error)

// MemoryHub returns a factory of in-memory buses: every bus made by one hub
// hears the others on the same topic. For tests.
func MemoryHub() BusFactory {
	var mu sync.Mutex
	members := map[*memBus]bool{}
	return func(topic string, h BusHandlers) (Bus, error) {
		b := &memBus{topic: topic, h: h}
		b.publish = func(m Message) {
			text := m.Encode()
			mu.Lock()
			var to []*memBus
			for o := range members {
				if o != b && o.topic == topic {
					to = append(to, o)
				}
			}
			mu.Unlock()
			for _, o := range to {
				if copy, ok := ParseMessage(text); ok {
					o := o
					time.AfterFunc(time.Millisecond, func() { o.deliver(copy) })
				}
			}
		}
		b.close = func() {
			mu.Lock()
			delete(members, b)
			mu.Unlock()
		}
		mu.Lock()
		members[b] = true
		mu.Unlock()
		go func() {
			if h.Ready != nil {
				h.Ready()
			}
		}()
		return b, nil
	}
}

type memBus struct {
	topic   string
	h       BusHandlers
	publish func(Message)
	close   func()
	mu      sync.Mutex
	closed  bool
}

func (b *memBus) deliver(m Message) {
	b.mu.Lock()
	closed := b.closed
	b.mu.Unlock()
	if !closed && b.h.Message != nil {
		b.h.Message(m)
	}
}

func (b *memBus) Publish(m Message) {
	b.mu.Lock()
	closed := b.closed
	b.mu.Unlock()
	if !closed {
		b.publish(m)
	}
}

func (b *memBus) Close() {
	b.mu.Lock()
	b.closed = true
	b.mu.Unlock()
	b.close()
}

// ---- the raw bus of the directory (spec section 11) ----

// EventInfo describes a received directory event. Pow is the number of
// leading zero bits of ID, counted after checking that ID is the event's
// NIP-01 id.
type EventInfo struct {
	ID        string
	Pubkey    string
	CreatedAt int64
	Pow       int
}

// DirBus carries directory messages: the text of a message, and the proof
// of work it must carry (0 for none, as with ls).
type DirBus interface {
	// Publish returns at once; the event is mined in the background, so the
	// caller never waits for the proof of work. Events are sent in the order
	// they were published.
	Publish(text string, pow int)
	// Close ends the subscription. Events still being mined are sent first
	// (for a bounded time), so a gone sent just before Close arrives.
	Close()
}

// DirBusFlusher is what a DirBus may have besides, as those of NostrDirBus
// and DirMemoryHub do. A host listed again uses it to publish the new room
// only after the gone of the listing before (section 11.4, step 5); with a
// DirBus that lacks it the host does not wait.
type DirBusFlusher interface {
	// Flushed returns a channel that is closed once every event published so
	// far was sent or, after Close, given up. It works on a closed bus too.
	Flushed() <-chan struct{}
}

// jobQueue runs jobs in the background, one at a time and in order: an event
// that is quick to mine must not overtake an older one. The zero value is
// ready; its user guards it with a lock.
type jobQueue struct{ last chan struct{} }

func (q *jobQueue) add(job func()) {
	prev, done := q.last, make(chan struct{})
	q.last = done
	go func() {
		defer close(done)
		if prev != nil {
			<-prev
		}
		job()
	}()
}

// flushed is closed once the jobs added so far have run.
func (q *jobQueue) flushed() <-chan struct{} {
	if q.last != nil {
		return q.last
	}
	none := make(chan struct{})
	close(none)
	return none
}

// DirBusHandlers are called by a DirBus, from its own goroutines.
type DirBusHandlers struct {
	// Message is a new event of the topic (not one this bus published).
	Message func(text string, ev EventInfo)
	// Ready: as BusHandlers.Ready.
	Ready func()
	// Log: as BusHandlers.Log. May be nil.
	Log func(relay, what string)
}

// DirBusFactory opens a DirBus on a topic.
type DirBusFactory func(topic string, h DirBusHandlers) (DirBus, error)

// DirMemoryHub returns a factory of in-memory directory buses, the raw
// counterpart of MemoryHub: each publish builds the same unsigned NIP-01
// event (same id, same mined nonce) as the Nostr bus would, and every other
// bus of the hub receives it. For tests, so proof of work is exercised
// without relays.
func DirMemoryHub() DirBusFactory {
	var mu sync.Mutex
	members := map[*memDirBus]bool{}
	return func(topic string, h DirBusHandlers) (DirBus, error) {
		ctx, cancel := context.WithCancel(context.Background())
		b := &memDirBus{topic: topic, h: h, pubkey: NewSigner().Pubkey, ctx: ctx, cancel: cancel}
		b.send = func(text string, pow int) {
			createdAt := time.Now().Unix()
			tags, ok := mineTags(ctx, b.pubkey, createdAt, [][]string{{"x", topic}}, text, pow)
			if !ok {
				return
			}
			id := EventID(b.pubkey, createdAt, Kind, tags, text)
			info := EventInfo{ID: id, Pubkey: b.pubkey, CreatedAt: createdAt, Pow: LeadingZeroBits(id)}
			mu.Lock()
			var to []*memDirBus
			for o := range members {
				if o != b && o.topic == topic {
					to = append(to, o)
				}
			}
			mu.Unlock()
			for _, o := range to {
				o.deliver(text, info) // in the background already (jobQueue), and in order
			}
		}
		b.stop = func() {
			mu.Lock()
			delete(members, b)
			mu.Unlock()
		}
		mu.Lock()
		members[b] = true
		mu.Unlock()
		go func() {
			if h.Ready != nil {
				h.Ready()
			}
		}()
		return b, nil
	}
}

type memDirBus struct {
	topic  string
	h      DirBusHandlers
	pubkey string
	ctx    context.Context
	cancel context.CancelFunc
	send   func(text string, pow int)
	stop   func()

	mu      sync.Mutex
	closed  bool
	queue   jobQueue
	pending sync.WaitGroup
}

func (b *memDirBus) deliver(text string, ev EventInfo) {
	b.mu.Lock()
	closed := b.closed
	b.mu.Unlock()
	if !closed && b.h.Message != nil {
		b.h.Message(text, ev)
	}
}

func (b *memDirBus) Publish(text string, pow int) {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return
	}
	b.pending.Add(1)
	b.queue.add(func() {
		defer b.pending.Done()
		b.send(text, pow)
	})
}

// Flushed: as DirBusFlusher.
func (b *memDirBus) Flushed() <-chan struct{} {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.queue.flushed()
}

func (b *memDirBus) Close() {
	b.mu.Lock()
	if b.closed {
		b.mu.Unlock()
		return
	}
	b.closed = true
	b.mu.Unlock()
	go func() {
		b.pending.Wait()
		b.stop()
		b.cancel()
	}()
}
