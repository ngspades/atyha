// Package rtc is atyha's recommended DataChannel profile (spec section 9) on
// Pion WebRTC: a "reliable" channel (ordered, reliable) and an "unreliable"
// one (unordered, no retransmits), created by the joiner before its offer.
// No trickle ICE: every candidate is in the SDP.
package rtc

import (
	"context"
	"errors"
	"fmt"
	"time"

	atyha "github.com/ngspades/atyha/go"
	"github.com/pion/webrtc/v4"
)

// DefaultICE is used when neither the host nor the options give ICE servers.
var DefaultICE = []atyha.IceServer{{URLs: []string{"stun:stun.l.google.com:19302"}}}

const (
	gatherTimeout = 5 * time.Second
	openTimeout   = 20 * time.Second
	hostGiveUp    = 30 * time.Second
)

// Peer is an open connection to the other side.
type Peer struct {
	PC *webrtc.PeerConnection
	// Reliable is channel 0: ordered and reliable.
	Reliable *webrtc.DataChannel
	// Unreliable is channel 1: unordered, no retransmits.
	Unreliable *webrtc.DataChannel
	// Meta is the other side's meta (the host's for a joiner, the joiner's
	// for a host).
	Meta atyha.Meta
}

// Close closes the peer connection.
func (p *Peer) Close() error { return p.PC.Close() }

func iceServers(list []atyha.IceServer) []webrtc.ICEServer {
	out := make([]webrtc.ICEServer, 0, len(list))
	for _, s := range list {
		w := webrtc.ICEServer{URLs: s.URLs, Username: s.Username}
		if s.Credential != "" {
			w.Credential = s.Credential
		}
		out = append(out, w)
	}
	return out
}

func newPC(api *webrtc.API, ice []atyha.IceServer) (*webrtc.PeerConnection, error) {
	cfg := webrtc.Configuration{ICEServers: iceServers(ice)}
	if api != nil {
		return api.NewPeerConnection(cfg)
	}
	return webrtc.NewPeerConnection(cfg)
}

// setLocal sets the local description and waits for ICE gathering to
// complete (at most 5 s), returning the complete SDP.
func setLocal(ctx context.Context, pc *webrtc.PeerConnection, desc webrtc.SessionDescription) (string, error) {
	gathered := webrtc.GatheringCompletePromise(pc)
	if err := pc.SetLocalDescription(desc); err != nil {
		return "", err
	}
	select {
	case <-gathered:
	case <-time.After(gatherTimeout):
	case <-ctx.Done():
		return "", ctx.Err()
	}
	return pc.LocalDescription().SDP, nil
}

// waitOpen waits until every channel is open, or the connection fails.
// (Pion calls OnOpen at once for a channel that is already open.)
func waitOpen(ctx context.Context, pc *webrtc.PeerConnection, channels ...*webrtc.DataChannel) error {
	opened := make(chan struct{}, len(channels))
	for _, ch := range channels {
		ch.OnOpen(func() { opened <- struct{}{} })
	}
	return waitChannels(ctx, pc, opened, len(channels))
}

// JoinPeerOptions configures JoinPeer: the join options (MakeOffer is set by
// JoinPeer and ignored here), plus WebRTC settings.
type JoinPeerOptions struct {
	atyha.JoinOptions
	// ICE servers when the host sends none; DefaultICE when empty.
	ICE []atyha.IceServer
	// API is the Pion API to make the peer connection with (settings, a
	// custom network); the default one when nil.
	API *webrtc.API
}

// JoinPeer joins a room and returns the open connection.
func JoinPeer(ctx context.Context, opts JoinPeerOptions) (*Peer, error) {
	var (
		pc                   *webrtc.PeerConnection
		reliable, unreliable *webrtc.DataChannel
		openedCount          = make(chan struct{}, 4)
	)
	jo := opts.JoinOptions
	jo.MakeOffer = func(ctx context.Context, ice []atyha.IceServer, _ atyha.Meta) (string, error) {
		if len(ice) == 0 {
			ice = opts.ICE
		}
		if len(ice) == 0 {
			ice = DefaultICE
		}
		var err error
		if pc, err = newPC(opts.API, ice); err != nil {
			return "", err
		}
		if reliable, err = pc.CreateDataChannel("reliable", nil); err != nil {
			return "", err
		}
		ordered, retransmits := false, uint16(0)
		if unreliable, err = pc.CreateDataChannel("unreliable", &webrtc.DataChannelInit{Ordered: &ordered, MaxRetransmits: &retransmits}); err != nil {
			return "", err
		}
		for _, ch := range []*webrtc.DataChannel{reliable, unreliable} {
			ch.OnOpen(func() { openedCount <- struct{}{} })
		}
		offer, err := pc.CreateOffer(nil)
		if err != nil {
			return "", err
		}
		return setLocal(ctx, pc, offer)
	}
	fail := func(err error) (*Peer, error) {
		if pc != nil {
			pc.Close()
		}
		return nil, err
	}
	joined, err := atyha.Join(ctx, jo)
	if err != nil {
		return fail(err)
	}
	if err := pc.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeAnswer, SDP: joined.SDP}); err != nil {
		return fail(fmt.Errorf("atyha: the host's answer: %w", err))
	}
	if err := waitChannels(ctx, pc, openedCount, 2); err != nil {
		return fail(err)
	}
	return &Peer{PC: pc, Reliable: reliable, Unreliable: unreliable, Meta: joined.HostMeta}, nil
}

// waitChannels waits for n signals on opened, or a failed connection.
func waitChannels(ctx context.Context, pc *webrtc.PeerConnection, opened <-chan struct{}, n int) error {
	failed := make(chan struct{}, 1)
	pc.OnConnectionStateChange(func(s webrtc.PeerConnectionState) {
		if s == webrtc.PeerConnectionStateFailed {
			select {
			case failed <- struct{}{}:
			default:
			}
		}
	})
	timer := time.NewTimer(openTimeout)
	defer timer.Stop()
	for i := 0; i < n; i++ {
		select {
		case <-opened:
		case <-failed:
			return errors.New("atyha: the connection failed (no route between the two: a TURN server may be needed)")
		case <-timer.C:
			return errors.New("atyha: the connection did not open")
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	return nil
}

// HostPeersOptions configures HostPeers: the host options (OnOffer is set
// by HostPeers and ignored here), plus what to do with each joiner.
type HostPeersOptions struct {
	atyha.HostOptions
	// OnPeer receives each new joiner, its channels open.
	OnPeer func(peer *Peer)
	// Admit may refuse a joiner before any connection is made (room full):
	// return the reason, or "" to admit.
	Admit func(meta atyha.Meta) string
	// API is the Pion API to make peer connections with; the default when nil.
	API *webrtc.API
}

// HostPeers hosts a room; every joiner whose code and password are right
// becomes a Peer. Close the returned Host to end the room (open peers stay).
func HostPeers(opts HostPeersOptions) (*atyha.Host, error) {
	if opts.OnPeer == nil {
		return nil, errors.New("atyha: HostPeersOptions.OnPeer is required")
	}
	ho := opts.HostOptions
	ice := ho.ICE
	if len(ice) == 0 {
		ice = DefaultICE
	}
	ho.OnOffer = func(ctx context.Context, o atyha.OfferInfo) (atyha.OfferReply, error) {
		if opts.Admit != nil {
			if reason := opts.Admit(o.Meta); reason != "" {
				return atyha.OfferReply{Reject: reason}, nil
			}
		}
		pc, err := newPC(opts.API, ice)
		if err != nil {
			return atyha.OfferReply{}, err
		}
		channels := make(chan *webrtc.DataChannel, 4)
		pc.OnDataChannel(func(ch *webrtc.DataChannel) {
			if ch.Label() == "reliable" || ch.Label() == "unreliable" {
				channels <- ch
			} else {
				ch.Close()
			}
		})
		if err := pc.SetRemoteDescription(webrtc.SessionDescription{Type: webrtc.SDPTypeOffer, SDP: o.SDP}); err != nil {
			pc.Close()
			return atyha.OfferReply{}, err
		}
		answer, err := pc.CreateAnswer(nil)
		if err != nil {
			pc.Close()
			return atyha.OfferReply{}, err
		}
		sdp, err := setLocal(ctx, pc, answer)
		if err != nil {
			pc.Close()
			return atyha.OfferReply{}, err
		}
		go func() {
			// both channels announced, then both open; else give up after 30 s
			giveUp := time.NewTimer(hostGiveUp)
			defer giveUp.Stop()
			var reliable, unreliable *webrtc.DataChannel
			for reliable == nil || unreliable == nil {
				select {
				case ch := <-channels:
					if ch.Label() == "reliable" {
						reliable = ch
					} else {
						unreliable = ch
					}
				case <-giveUp.C:
					pc.Close()
					return
				}
			}
			if err := waitOpen(context.Background(), pc, reliable, unreliable); err != nil {
				pc.Close()
				return
			}
			opts.OnPeer(&Peer{PC: pc, Reliable: reliable, Unreliable: unreliable, Meta: o.Meta})
		}()
		return atyha.OfferReply{SDP: sdp}, nil
	}
	return atyha.NewHost(ho)
}
