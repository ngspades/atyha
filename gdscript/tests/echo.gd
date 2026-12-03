# The echo contract of every atyha example (ts/tools/peer.ts), on atyha_peers.gd:
#   godot --headless --audio-driver Dummy --path gdscript res://tests/echo.tscn -- host [--app A] [--password P]
#   godot --headless --audio-driver Dummy --path gdscript res://tests/echo.tscn -- join <code> [--app A] [--password P]
# The host prints CODE, PEER <meta>, echoes "x" on reliable as "echo x" and binary back.
# The joiner prints CONNECTED <meta>, RELIABLE echo hi, UNRELIABLE 1,2,3 (exit 0), or FAILED.
extends Node

const AtyhaPeers := preload("res://addons/atyha/atyha_peers.gd")

var peers: AtyhaPeers
var hosting := false
var me: AtyhaPeers.Peer
var got_text := ""
var got_bin := PackedByteArray()
var t0 := 0
var last_bin := 0


func _ready() -> void:
	var args := OS.get_cmdline_user_args()
	var opt := func(flag: String, def: String) -> String:
		var i := args.find(flag)
		return args[i + 1] if i >= 0 and i + 1 < args.size() else def
	peers = AtyhaPeers.new()
	add_child(peers)
	peers.opened.connect(func(code): print("CODE ", code))
	peers.peer_connected.connect(_on_peer)
	peers.failed.connect(func(e, r): print("FAILED ", e, " ", r); get_tree().quit(2))
	if OS.get_environment("ATYHA_LOG") != "":
		peers.log_line.connect(func(t): printerr("atyha: ", t))
	var app: String = opt.call("--app", "atyha-example")
	var pw: String = opt.call("--password", "")
	if args.size() > 0 and args[0] == "host":
		hosting = true
		peers.host(app, "", pw, {"name": "gdscript echo host"})
	elif args.size() > 1 and args[0] == "join":
		peers.join(app, args[1], pw, {"player": "gdscript echo joiner"})
	get_tree().create_timer(90.0).timeout.connect(func(): get_tree().quit(3))


func _on_peer(p: AtyhaPeers.Peer) -> void:
	if hosting:
		print("PEER ", JSON.stringify(p.meta))
		return
	me = p
	print("CONNECTED ", JSON.stringify(p.meta))
	AtyhaPeers.Peer.send_text(p.reliable, "hi")
	t0 = Time.get_ticks_msec()


func _process(_delta: float) -> void:
	if hosting:
		for p in peers.peers:
			for ch in [p.reliable, p.unreliable]:
				while ch.get_available_packet_count() > 0:
					var pkt: PackedByteArray = ch.get_packet()
					if ch.was_string_packet():
						var text := pkt.get_string_from_utf8()
						AtyhaPeers.Peer.send_text(ch, ("echo " + text) if ch == p.reliable else text)
					else:
						AtyhaPeers.Peer.send_bytes(ch, pkt)
	elif me:
		var now := Time.get_ticks_msec()
		while me.reliable.get_available_packet_count() > 0:
			var pkt := me.reliable.get_packet()
			if got_text == "":
				got_text = pkt.get_string_from_utf8()
		while me.unreliable.get_available_packet_count() > 0:
			var pkt := me.unreliable.get_packet()
			if got_bin.is_empty():
				got_bin = pkt
		if got_text != "" and got_bin.is_empty() and now - last_bin > 1000:
			AtyhaPeers.Peer.send_bytes(me.unreliable, PackedByteArray([1, 2, 3]))
			last_bin = now
		if got_text != "" and not got_bin.is_empty():
			print("RELIABLE ", got_text)
			print("UNRELIABLE ", ",".join(Array(got_bin).map(func(b): return str(b))))
			me.close()
			get_tree().quit(0 if got_text == "echo hi" else 1)
			me = null
		elif now - t0 > 10000:
			print("FAILED timeout no echo")
			get_tree().quit(2)
			me = null
