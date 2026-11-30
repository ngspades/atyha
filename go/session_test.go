package atyha

import (
	"context"
	"errors"
	"reflect"
	"strings"
	"testing"
	"time"
)

func room(t *testing.T, password string, reply func(sdp string) OfferReply) (BusFactory, *Host) {
	t.Helper()
	if reply == nil {
		reply = func(sdp string) OfferReply { return OfferReply{SDP: "answer to " + sdp} }
	}
	bus := MemoryHub()
	host, err := NewHost(HostOptions{
		App: "test", Password: password, Bus: bus,
		Meta: Meta{"name": "room"},
		ICE:  []IceServer{{URLs: []string{"stun:example.org"}}},
		OnOffer: func(ctx context.Context, o OfferInfo) (OfferReply, error) {
			return reply(o.SDP), nil
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(host.Close)
	select {
	case <-host.Opened():
	case <-time.After(time.Second):
		t.Fatal("host never opened")
	}
	return bus, host
}

func offerOf(sdp string) func(context.Context, []IceServer, Meta) (string, error) {
	return func(context.Context, []IceServer, Meta) (string, error) { return sdp, nil }
}

func TestRightPassword(t *testing.T) {
	bus, host := room(t, "123", nil)
	var seenICE []IceServer
	var seenMeta Meta
	got := make(chan OfferInfo, 1)
	host.opts.OnOffer = func(ctx context.Context, o OfferInfo) (OfferReply, error) {
		got <- o
		return OfferReply{SDP: "answer to " + o.SDP}, nil
	}
	r, err := Join(context.Background(), JoinOptions{
		App: "test", Code: strings.ToLower(DisplayCode(host.Code())), Password: "123", Bus: bus,
		Meta: Meta{"player": "p"},
		MakeOffer: func(ctx context.Context, ice []IceServer, hm Meta) (string, error) {
			seenICE, seenMeta = ice, hm
			return "OFFER", nil
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	if r.SDP != "answer to OFFER" {
		t.Error(r.SDP)
	}
	if !reflect.DeepEqual(r.HostMeta, Meta{"name": "room"}) || !reflect.DeepEqual(seenMeta, r.HostMeta) {
		t.Error(r.HostMeta, seenMeta)
	}
	if !reflect.DeepEqual(seenICE, []IceServer{{URLs: []string{"stun:example.org"}}}) {
		t.Error(seenICE)
	}
	o := <-got
	if !reflect.DeepEqual(o.Meta, Meta{"player": "p"}) || o.Joiner == "" {
		t.Error(o)
	}
}

func TestNoPassword(t *testing.T) {
	bus, host := room(t, "", nil)
	r, err := Join(context.Background(), JoinOptions{App: "test", Code: host.Code(), Bus: bus, MakeOffer: offerOf("X")})
	if err != nil || r.SDP != "answer to X" {
		t.Fatal(r, err)
	}
}

func TestWrongPassword(t *testing.T) {
	bus, host := room(t, "123", nil)
	start := time.Now()
	_, err := Join(context.Background(), JoinOptions{App: "test", Code: host.Code(), Password: "124", Bus: bus, MakeOffer: offerOf("X")})
	if !errors.Is(err, ErrWrongPassword) {
		t.Fatal(err)
	}
	if d := time.Since(start); d < 3*time.Second || d > 6*time.Second {
		t.Errorf("wrong password after %v, want about 4 s", d)
	}
	// a password on the joiner's side only is wrong too
	bus2, host2 := room(t, "", nil)
	_, err = Join(context.Background(), JoinOptions{App: "test", Code: host2.Code(), Password: "x", Bus: bus2, MakeOffer: offerOf("X")})
	if !errors.Is(err, ErrWrongPassword) {
		t.Fatal(err)
	}
}

func TestOtherApp(t *testing.T) {
	bus, host := room(t, "", nil)
	_, err := Join(context.Background(), JoinOptions{App: "other", Code: host.Code(), Bus: bus, Timeout: 300 * time.Millisecond, MakeOffer: offerOf("X")})
	if !errors.Is(err, ErrNoRoom) {
		t.Fatal(err)
	}
}

func TestRejected(t *testing.T) {
	bus, host := room(t, "", func(string) OfferReply { return OfferReply{Reject: "server full"} })
	_, err := Join(context.Background(), JoinOptions{App: "test", Code: host.Code(), Bus: bus, MakeOffer: offerOf("X")})
	var je *JoinError
	if !errors.As(err, &je) || je.Code != CodeRejected || je.Message != "server full" {
		t.Fatal(err)
	}
	if !errors.Is(err, ErrRejected) {
		t.Error("errors.Is")
	}
}

func TestOnOfferError(t *testing.T) {
	bus := MemoryHub()
	host, err := NewHost(HostOptions{App: "test", Bus: bus, OnOffer: func(context.Context, OfferInfo) (OfferReply, error) {
		return OfferReply{}, errors.New("boom")
	}})
	if err != nil {
		t.Fatal(err)
	}
	defer host.Close()
	_, err = Join(context.Background(), JoinOptions{App: "test", Code: host.Code(), Bus: bus, MakeOffer: offerOf("X")})
	if !errors.Is(err, ErrRejected) {
		t.Fatal(err)
	}
}

func TestHelloBudget(t *testing.T) {
	bus := MemoryHub()
	host, err := NewHost(HostOptions{App: "test", Password: "pw", Bus: bus, HelloBudget: 2, OnOffer: func(_ context.Context, o OfferInfo) (OfferReply, error) {
		return OfferReply{SDP: o.SDP}, nil
	}})
	if err != nil {
		t.Fatal(err)
	}
	defer host.Close()
	for _, pw := range []string{"a", "b"} {
		if _, err := Join(context.Background(), JoinOptions{App: "test", Code: host.Code(), Password: pw, Bus: bus, MakeOffer: offerOf("X")}); err == nil {
			t.Fatal("joined with a wrong password")
		}
	}
	// the right password, but the budget is spent: nobody answers
	_, err = Join(context.Background(), JoinOptions{App: "test", Code: host.Code(), Password: "pw", Bus: bus, Timeout: 300 * time.Millisecond, MakeOffer: offerOf("X")})
	if !errors.Is(err, ErrNoRoom) {
		t.Fatal(err)
	}
}

func TestBadCodeAndCancel(t *testing.T) {
	_, err := Join(context.Background(), JoinOptions{App: "test", Code: "HK4M-7TR0", Bus: MemoryHub(), MakeOffer: offerOf("X")})
	if !errors.Is(err, ErrBadCode) {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	time.AfterFunc(100*time.Millisecond, cancel)
	_, err = Join(ctx, JoinOptions{App: "test", Code: GenerateCode(), Bus: MemoryHub(), MakeOffer: offerOf("X")})
	if !errors.Is(err, ErrCancelled) {
		t.Fatal(err)
	}
}

// a hub that never becomes ready: no relay
func TestNoRelay(t *testing.T) {
	if testing.Short() {
		t.Skip("10 s")
	}
	dead := func(topic string, h BusHandlers) (Bus, error) { return nopBus{}, nil }
	_, err := Join(context.Background(), JoinOptions{App: "test", Code: GenerateCode(), Bus: dead, MakeOffer: offerOf("X")})
	if !errors.Is(err, ErrNoRelay) {
		t.Fatal(err)
	}
}

type nopBus struct{}

func (nopBus) Publish(Message) {}
func (nopBus) Close()          {}

// the host's replies are sent again for repeated messages, and a slow
// answer is not computed twice
func TestRepeatsAndOneAnswer(t *testing.T) {
	calls := 0
	bus, host := room(t, "", func(sdp string) OfferReply {
		calls++
		time.Sleep(2500 * time.Millisecond) // longer than the retry interval
		return OfferReply{SDP: "A"}
	})
	r, err := Join(context.Background(), JoinOptions{App: "test", Code: host.Code(), Bus: bus, MakeOffer: offerOf("X")})
	if err != nil || r.SDP != "A" {
		t.Fatal(r, err)
	}
	if calls != 1 {
		t.Errorf("OnOffer called %d times", calls)
	}
}

func TestTwoJoinersOneHost(t *testing.T) {
	bus, host := room(t, "pw", nil)
	errs := make(chan error, 2)
	for i := 0; i < 2; i++ {
		go func() {
			_, err := Join(context.Background(), JoinOptions{App: "test", Code: host.Code(), Password: "pw", Bus: bus, MakeOffer: offerOf("X")})
			errs <- err
		}()
	}
	for i := 0; i < 2; i++ {
		if err := <-errs; err != nil {
			t.Fatal(err)
		}
	}
}
