// The echo example, which follows the atyha echo contract:
//
//	go run ./examples/echo host [--app A] [--password P]
//	    prints "CODE XXXX-XXXX", then "PEER <meta>" per joiner; answers a text
//	    "x" on reliable with "echo x" and sends any other message back on the
//	    channel it came by
//	go run ./examples/echo join <code> [--app A] [--password P]
//	    sends "hi" (reliable) and 3 bytes (unreliable), prints CONNECTED,
//	    RELIABLE and UNRELIABLE, exits 0 on success; prints "FAILED <code>
//	    <message>" and exits 2 when the join fails
//
// --relays wss://a,wss://b replaces the default relays; -v logs to stderr;
// --loopback keeps WebRTC on 127.0.0.1 (two processes on one machine whose
// firewall blocks incoming UDP for unsigned binaries, as macOS's may).
package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"os/signal"
	"strings"
	"syscall"
	"time"

	atyha "github.com/ngspades/atyha/go"
	"github.com/ngspades/atyha/go/rtc"
	"github.com/pion/webrtc/v4"
)

func main() {
	args := os.Args[1:]
	opt := func(name, def string) string {
		for i, a := range args {
			if a == "--"+name && i+1 < len(args) {
				return args[i+1]
			}
		}
		return def
	}
	verbose, loopback := false, false
	for _, a := range args {
		if a == "-v" {
			verbose = true
		}
		if a == "--loopback" {
			loopback = true
		}
	}
	if loopback {
		var se webrtc.SettingEngine
		se.SetIncludeLoopbackCandidate(true)
		se.SetInterfaceFilter(func(name string) bool { return name == "lo0" || name == "lo" })
		se.SetNetworkTypes([]webrtc.NetworkType{webrtc.NetworkTypeUDP4})
		api = webrtc.NewAPI(webrtc.WithSettingEngine(se))
	}
	app := opt("app", "atyha-example")
	password := opt("password", "")
	var relays []string
	if r := opt("relays", ""); r != "" {
		relays = strings.Split(r, ",")
	}
	var logf func(string)
	if verbose {
		logf = func(line string) { fmt.Fprintf(os.Stderr, "%s %s\n", time.Now().Format("15:04:05.000"), line) }
	}
	bus := atyha.NostrBus(atyha.NostrOptions{Relays: relays})

	switch {
	case len(args) >= 1 && args[0] == "host":
		host(app, password, bus, logf)
	case len(args) >= 2 && args[0] == "join":
		os.Exit(join(app, args[1], password, bus, logf))
	default:
		fmt.Fprintln(os.Stderr, "usage: echo host|join <code> [--app A] [--password P] [--relays URLS] [-v]")
		os.Exit(64)
	}
}

var api *webrtc.API // nil: Pion's default

func metaJSON(m atyha.Meta) string {
	if m == nil {
		return "null"
	}
	var buf bytes.Buffer
	enc := json.NewEncoder(&buf)
	enc.SetEscapeHTML(false)
	enc.Encode(m)
	return strings.TrimSpace(buf.String())
}

func host(app, password string, bus atyha.BusFactory, logf func(string)) {
	var h *atyha.Host
	opened := make(chan struct{})
	h, err := rtc.HostPeers(rtc.HostPeersOptions{
		HostOptions: atyha.HostOptions{
			App: app, Password: password, Bus: bus, Log: logf,
			Meta:   atyha.Meta{"name": "go echo host"},
			OnOpen: func() { close(opened) },
		},
		API: api,
		OnPeer: func(p *rtc.Peer) {
			fmt.Printf("PEER %s\n", metaJSON(p.Meta))
			p.Reliable.OnMessage(func(m webrtc.DataChannelMessage) {
				if m.IsString {
					p.Reliable.SendText("echo " + string(m.Data))
				} else {
					p.Reliable.Send(m.Data)
				}
			})
			p.Unreliable.OnMessage(func(m webrtc.DataChannelMessage) {
				if m.IsString {
					p.Unreliable.SendText(string(m.Data))
				} else {
					p.Unreliable.Send(m.Data)
				}
			})
		},
	})
	if err != nil {
		fmt.Printf("FAILED %v\n", err)
		os.Exit(2)
	}
	sig := make(chan os.Signal, 1)
	signal.Notify(sig, syscall.SIGINT, syscall.SIGTERM)
	select {
	case <-opened:
		fmt.Printf("CODE %s\n", atyha.DisplayCode(h.Code()))
	case <-sig:
		h.Close()
		return
	}
	<-sig
	h.Close()
}

func join(app, code, password string, bus atyha.BusFactory, logf func(string)) int {
	ctx, cancel := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer cancel()
	peer, err := rtc.JoinPeer(ctx, rtc.JoinPeerOptions{JoinOptions: atyha.JoinOptions{
		App: app, Code: code, Password: password, Bus: bus, Log: logf,
		Meta: atyha.Meta{"player": "go echo joiner"},
	}, API: api})
	if err != nil {
		var je *atyha.JoinError
		if errors.As(err, &je) {
			fmt.Printf("FAILED %s %s\n", je.Code, je.Message)
		} else {
			fmt.Printf("FAILED  %v\n", err)
		}
		return 2
	}
	defer peer.Close()
	fmt.Printf("CONNECTED %s\n", metaJSON(peer.Meta))

	text := make(chan string, 1)
	peer.Reliable.OnMessage(func(m webrtc.DataChannelMessage) { text <- string(m.Data) })
	bin := make(chan []byte, 1)
	peer.Unreliable.OnMessage(func(m webrtc.DataChannelMessage) { bin <- m.Data })

	peer.Reliable.SendText("hi")
	var got string
	select {
	case got = <-text:
	case <-time.After(10 * time.Second):
		fmt.Println("FAILED no_echo nothing came back on reliable")
		return 1
	}
	peer.Unreliable.Send([]byte{1, 2, 3})
	var back []byte
	select {
	case back = <-bin:
	case <-time.After(10 * time.Second):
		fmt.Println("FAILED no_echo nothing came back on unreliable")
		return 1
	}
	nums := make([]string, len(back))
	for i, b := range back {
		nums[i] = fmt.Sprint(b)
	}
	fmt.Printf("RELIABLE %s\n", got)
	fmt.Printf("UNRELIABLE %s\n", strings.Join(nums, ","))
	if got != "echo hi" {
		return 1
	}
	return 0
}
