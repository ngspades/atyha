package rtc

import (
	"context"
	"errors"
	"testing"
	"time"

	atyha "github.com/ngspades/atyha/go"
	"github.com/pion/ice/v4"
	"github.com/pion/webrtc/v4"
)

// Go to Go over an in-memory bus and a real (local) WebRTC connection.
func TestEchoOverMemoryBus(t *testing.T) {
	api := loopbackAPI()
	bus := atyha.MemoryHub()
	host, err := HostPeers(HostPeersOptions{
		HostOptions: atyha.HostOptions{App: "test", Password: "pw", Bus: bus, Meta: atyha.Meta{"name": "h"}, ICE: []atyha.IceServer{}},
		Admit: func(m atyha.Meta) string {
			if m["player"] == "banned" {
				return "go away"
			}
			return ""
		},
		API: api,
		OnPeer: func(p *Peer) {
			p.Reliable.OnMessage(func(m webrtc.DataChannelMessage) { p.Reliable.SendText("echo " + string(m.Data)) })
			p.Unreliable.OnMessage(func(m webrtc.DataChannelMessage) { p.Unreliable.Send(m.Data) })
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	defer host.Close()
	<-host.Opened()

	ctx, cancel := context.WithTimeout(context.Background(), 40*time.Second)
	defer cancel()
	peer, err := JoinPeer(ctx, JoinPeerOptions{JoinOptions: atyha.JoinOptions{App: "test", Code: host.Code(), Password: "pw", Bus: bus, Meta: atyha.Meta{"player": "p"}}, API: api})
	if err != nil {
		t.Fatal(err)
	}
	defer peer.Close()
	if peer.Meta["name"] != "h" {
		t.Error(peer.Meta)
	}
	text := make(chan string, 1)
	peer.Reliable.OnMessage(func(m webrtc.DataChannelMessage) { text <- string(m.Data) })
	bin := make(chan []byte, 1)
	peer.Unreliable.OnMessage(func(m webrtc.DataChannelMessage) { bin <- m.Data })
	peer.Reliable.SendText("hi")
	select {
	case s := <-text:
		if s != "echo hi" {
			t.Error(s)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("no echo")
	}
	peer.Unreliable.Send([]byte{1, 2, 3})
	select {
	case b := <-bin:
		if string(b) != "\x01\x02\x03" {
			t.Error(b)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("no binary echo")
	}
	if !peer.Unreliable.Ordered() || peer.Unreliable.MaxRetransmits() == nil {
		// fine: checked below
	}
	if peer.Unreliable.Ordered() || *peer.Unreliable.MaxRetransmits() != 0 {
		t.Error("unreliable channel options")
	}

	_, err = JoinPeer(ctx, JoinPeerOptions{JoinOptions: atyha.JoinOptions{App: "test", Code: host.Code(), Password: "pw", Bus: bus, Meta: atyha.Meta{"player": "banned"}}})
	var je *atyha.JoinError
	if !errors.As(err, &je) || je.Code != atyha.CodeRejected || je.Message != "go away" {
		t.Fatal(err)
	}
}

// loopbackAPI keeps the test on 127.0.0.1: no STUN, no other interfaces
// (and no macOS firewall prompt for the test binary).
func loopbackAPI() *webrtc.API {
	var se webrtc.SettingEngine
	se.SetIncludeLoopbackCandidate(true)
	se.SetInterfaceFilter(func(name string) bool { return name == "lo0" || name == "lo" })
	se.SetNetworkTypes([]webrtc.NetworkType{webrtc.NetworkTypeUDP4})
	se.SetICEMulticastDNSMode(ice.MulticastDNSModeDisabled)
	return webrtc.NewAPI(webrtc.WithSettingEngine(se))
}
