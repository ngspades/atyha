package atyha

// The joiner side of the exchange (spec section 7.1): a code and a password
// become the host's answer SDP. The caller makes the offer and uses the answer.

import (
	"context"
	"crypto/rand"
	"errors"
	"fmt"
	"time"
)

// JoinErrorCode says why a join failed.
type JoinErrorCode string

// The join error codes.
const (
	CodeBadCode       JoinErrorCode = "bad_code"
	CodeNoRelay       JoinErrorCode = "no_relay"
	CodeNoRoom        JoinErrorCode = "no_room"
	CodeWrongPassword JoinErrorCode = "wrong_password"
	CodeRejected      JoinErrorCode = "rejected"
	CodeNoAnswer      JoinErrorCode = "no_answer"
	CodeCancelled     JoinErrorCode = "cancelled"
)

// JoinError is the error Join returns. errors.Is matches it against the Err*
// sentinels by code.
type JoinError struct {
	Code    JoinErrorCode
	Message string // for rejected: the host's reason
}

func (e *JoinError) Error() string { return string(e.Code) + ": " + e.Message }

// Is matches any *JoinError with the same code.
func (e *JoinError) Is(target error) bool {
	t, ok := target.(*JoinError)
	return ok && t.Code == e.Code
}

// Sentinels for errors.Is.
var (
	ErrBadCode       = &JoinError{CodeBadCode, "that is not a room code"}
	ErrNoRelay       = &JoinError{CodeNoRelay, "no relay could be reached"}
	ErrNoRoom        = &JoinError{CodeNoRoom, "nobody is hosting that code"}
	ErrWrongPassword = &JoinError{CodeWrongPassword, "wrong password"}
	ErrRejected      = &JoinError{CodeRejected, "refused"}
	ErrNoAnswer      = &JoinError{CodeNoAnswer, "the host did not answer"}
	ErrCancelled     = &JoinError{CodeCancelled, "cancelled"}
)

func joinErr(code JoinErrorCode, msg string) *JoinError { return &JoinError{code, msg} }

// JoinOptions configures Join.
type JoinOptions struct {
	App      string
	Code     string // as typed or pasted
	Password string
	// Meta is sent to the host with the offer (a player name, a version).
	Meta Meta
	// MakeOffer makes the peer connection with the host's ICE servers (nil
	// when it sent none) and returns its complete offer SDP.
	MakeOffer func(ctx context.Context, ice []IceServer, hostMeta Meta) (string, error)
	// Timeout for each of the two waits (pake, then answer); 25 s when zero.
	Timeout time.Duration
	// Bus is the transport; NostrBus on the default relays when nil.
	Bus BusFactory
	// Log receives diagnostic lines; may be nil.
	Log func(line string)
}

// Joined is the host's answer.
type Joined struct {
	SDP      string
	HostMeta Meta
}

const (
	retryInterval   = 2 * time.Second
	relayDeadline   = 10 * time.Second
	wrongPassWait   = 4 * time.Second
	defaultDeadline = 25 * time.Second
)

type offerResult struct {
	sdp string
	err error
}

// Join runs one join attempt. Cancelling ctx gives ErrCancelled.
func Join(ctx context.Context, opts JoinOptions) (Joined, error) {
	code, ok := ParseCode(opts.Code)
	if !ok {
		return Joined{}, joinErr(CodeBadCode, "that is not a room code")
	}
	if err := checkApp(opts.App); err != nil {
		return Joined{}, err
	}
	if opts.MakeOffer == nil {
		return Joined{}, errors.New("atyha: JoinOptions.MakeOffer is required")
	}
	deadline := opts.Timeout
	if deadline == 0 {
		deadline = defaultDeadline
	}
	logf := func(line string) {
		if opts.Log != nil {
			opts.Log(line)
		}
	}

	sidBytes := make([]byte, 16)
	meBytes := make([]byte, 16)
	if _, err := rand.Read(sidBytes); err != nil {
		return Joined{}, err
	}
	if _, err := rand.Read(meBytes); err != nil {
		return Joined{}, err
	}
	sid, me := B64u(sidBytes), B64u(meBytes)
	A := JoinerStart(opts.App, code, opts.Password, sidBytes, nil)
	hello := Message{V: 1, T: THello, Sid: sid, From: me, Y: B64u(A.Public)}

	messages := make(chan Message, 256)
	ready := make(chan struct{}, 1)
	factory := opts.Bus
	if factory == nil {
		factory = NostrBus(NostrOptions{})
	}
	bus, err := factory(TopicOf(opts.App, code), BusHandlers{
		Message: func(m Message) {
			select {
			case messages <- m:
			default:
			}
		},
		Ready: func() {
			select {
			case ready <- struct{}{}:
			default:
			}
		},
		Log: func(relay, what string) { logf(relay + ": " + what) },
	})
	if err != nil {
		return Joined{}, joinErr(CodeNoRelay, err.Error())
	}
	defer bus.Close()

	octx, ocancel := context.WithCancel(ctx)
	defer ocancel()

	var (
		host     string
		keys     Keys
		hostMeta Meta
		offer    *Message
		badPake  bool
		repeat   *Message // what is sent every 2 s
	)
	never := (<-chan time.Time)(nil)
	relayTimer := time.NewTimer(relayDeadline)
	defer relayTimer.Stop()
	pakeDeadline, answerDeadline, wrongPass := never, never, never
	ticker := time.NewTicker(retryInterval)
	defer ticker.Stop()
	offers := make(chan offerResult, 1)
	gotReady := false

	send := func(m Message) {
		repeat = &m
		bus.Publish(m)
		ticker.Reset(retryInterval)
	}

	for {
		select {
		case <-ctx.Done():
			return Joined{}, joinErr(CodeCancelled, "cancelled")

		case <-relayTimer.C:
			if !gotReady {
				return Joined{}, joinErr(CodeNoRelay, "no relay could be reached")
			}

		case <-ready:
			if gotReady {
				continue
			}
			gotReady = true
			send(hello)
			pakeDeadline = time.After(deadline)

		case <-ticker.C:
			if repeat != nil {
				bus.Publish(*repeat)
			}

		case <-pakeDeadline:
			if host == "" {
				if badPake {
					return Joined{}, joinErr(CodeWrongPassword, "wrong password")
				}
				return Joined{}, joinErr(CodeNoRoom, "nobody is hosting that code")
			}

		case <-wrongPass:
			if host == "" {
				return Joined{}, joinErr(CodeWrongPassword, "wrong password")
			}

		case <-answerDeadline:
			return Joined{}, joinErr(CodeNoAnswer, "the host did not answer")

		case r := <-offers:
			if r.err != nil {
				return Joined{}, joinErr(CodeNoAnswer, fmt.Sprintf("could not make the offer: %v", r.err))
			}
			payload := offerPayload{SDP: r.sdp, Meta: opts.Meta}
			c, err := Seal(keys.JH, 0, TOffer, sidBytes, payload)
			if err != nil {
				return Joined{}, joinErr(CodeNoAnswer, "could not encode the offer: "+err.Error())
			}
			offer = &Message{V: 1, T: TOffer, Sid: sid, From: me, To: host, C: c}
			send(*offer)
			answerDeadline = time.After(deadline)

		case m := <-messages:
			if m.Sid != sid || m.To != me {
				continue
			}
			switch {
			case m.T == TPake && host == "":
				Yb, _ := Unb64u(m.Y)
				k, err := JoinerFinish(A, sidBytes, Yb)
				var plain []byte
				if err == nil {
					plain, err = OpenBytes(k.HJ, 0, TPake, sidBytes, m.C)
				}
				if err != nil {
					if !badPake {
						badPake = true
						wrongPass = time.After(wrongPassWait)
					}
					continue
				}
				host, keys = m.From, k
				repeat = nil
				var ice []IceServer
				if !field(plain, "ice", &ice) || len(ice) == 0 {
					ice = nil
				}
				hostMeta = metaField(plain)
				go func(ice []IceServer, hm Meta) {
					sdp, err := opts.MakeOffer(octx, ice, hm)
					offers <- offerResult{sdp, err}
				}(ice, hostMeta)

			case (m.T == TAnswer || m.T == TReject) && host != "" && m.From == host && offer != nil:
				plain, err := OpenBytes(keys.HJ, 1, m.T, sidBytes, m.C)
				if err != nil {
					continue
				}
				if m.T == TAnswer {
					var sdp string
					if field(plain, "sdp", &sdp) {
						return Joined{SDP: sdp, HostMeta: hostMeta}, nil
					}
					continue
				}
				var reason string
				if !field(plain, "reason", &reason) {
					reason = "refused"
				}
				return Joined{}, joinErr(CodeRejected, reason)
			}
		}
	}
}
