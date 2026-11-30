package atyha

import (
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
