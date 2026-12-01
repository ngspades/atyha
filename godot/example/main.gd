# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# The atyha example. With a window: Host (optional password) shows the code;
# Join takes a code and the password. Headless, the same lines as the
# TypeScript reference peer (ts/tools/peer.ts), for interop tests:
#
#   godot --headless --audio-driver Dummy --path example -- host [--app A] [--password P]
#       prints "CODE XXXX-XXXX", then "PEER <meta>" per joiner; echoes a text
#       "x" on reliable as "echo x" and binary back on its channel
#   godot --headless --audio-driver Dummy --path example -- join <code> [--app A] [--password P]
#       sends "hi" (reliable) and the bytes 1,2,3 (unreliable); prints
#       CONNECTED <meta>, RELIABLE echo hi, UNRELIABLE 1,2,3 and exits 0, or
#       FAILED <code> <why> and exits 2
#   godot --headless --audio-driver Dummy --path example -- list [--app A] [--seconds N]
#       listens N seconds (default 10) for the directory (spec section 11), then
#       prints ROOM <code> "<name>" <players>/<max> pw=<true|false> pow=<bits>
#   host ... --list "<name>" [--max N]  also lists the room in the directory
#   ATYHA_LOG=1 prints the relay log on stderr, ATYHA_SDP=1 the SDP sent.
extends Control

const AtyhaPeers := preload("res://addons/atyha/atyha_peers.gd")
const DEFAULT_APP := "atyha-example"
const ECHO_MS := 10000

var peers: AtyhaPeers
var hosting := false
var cli := false
# joiner side of the echo contract
var me: AtyhaPeers.Peer
var got_text := ""
var got_bin := PackedByteArray()
var echo_t0 := 0
var last_bin_send := 0

# directory: the listing this host publishes, and the lister of "list"
var listing_name := ""
var listing_max := 4
var listing_password := false
var lister: AtyhaLister
var list_t0 := 0
var list_ms := 0

var ui_password: LineEdit
var ui_code: LineEdit
var ui_status: Label
var ui_log: RichTextLabel


func _ready() -> void:
	peers = AtyhaPeers.new()
	add_child(peers)
	peers.opened.connect(_on_opened)
	peers.peer_connected.connect(_on_peer)
	peers.failed.connect(_on_failed)
	if OS.get_environment("ATYHA_LOG") != "":
		peers.log_line.connect(func(t): printerr("atyha: ", t))
	if OS.get_environment("ATYHA_SDP") != "":
		peers.local_sdp_sent.connect(func(sdp): printerr("local SDP:\n", sdp))
	var args := OS.get_cmdline_user_args()
	if args.size() > 0:
		cli = true
		_run_cli(args)
	else:
		_build_ui()


func _opt(args: PackedStringArray, name: String, default: String) -> String:
	var i := args.find("--" + name)
	return args[i + 1] if i >= 0 and i + 1 < args.size() else default


func _run_cli(args: PackedStringArray) -> void:
	var app := _opt(args, "app", DEFAULT_APP)
	var password := _opt(args, "password", "")
	listing_name = _opt(args, "list", "")
	listing_max = int(_opt(args, "max", str(listing_max)))
	if args[0] == "host":
		_start_host(app, password)
	elif args[0] == "join" and args.size() > 1:
		_start_join(app, args[1], password)
	elif args[0] == "list":
		_start_list(app, float(_opt(args, "seconds", "10")))
	else:
		printerr("usage: godot --headless --path example -- host|join <code>|list [--app A] [--password P] [--list NAME] [--seconds N]")
		get_tree().quit(64)


func _start_host(app: String, password: String) -> void:
	hosting = true
	listing_password = password != ""
	var err := peers.host(app, "", password, {"name": "godot host"})
	if err != OK:
		_say("FAILED host %s" % error_string(err))
		if cli:
			get_tree().quit(2)


func _start_join(app: String, code: String, password: String) -> void:
	hosting = false
	var err := peers.join(app, code, password, {"player": "godot joiner"})
	if err != OK:
		_on_failed("bad_config", error_string(err))


func _on_opened(display_code: String) -> void:
	_say("CODE %s" % display_code)
	_update_listing()
	if ui_code:
		ui_code.text = display_code
		ui_status.text = "Hosting %s: waiting for joiners" % display_code


func _on_peer(peer: AtyhaPeers.Peer) -> void:
	if hosting:
		_say("PEER %s" % _json(peer.meta))
		_update_listing()
		return
	me = peer
	_say("CONNECTED %s" % _json(peer.meta))
	AtyhaPeers.Peer.send_text(peer.reliable, "hi")
	echo_t0 = Time.get_ticks_msec()


# the directory entry of a listed host: players = joiners connected now
func _update_listing() -> void:
	if listing_name == "" or not hosting or not peers.host_obj or not peers.host_obj.is_open():
		return
	# players is 0..max: a full room is listed as full, never above max
	var players := mini(peers.peers.size(), listing_max)
	var err := peers.host_obj.set_listing(listing_name, players, listing_max, listing_password)
	if err != OK:
		_say("FAILED listing %s (--max must be 1..255, --list at most 32 characters)" % error_string(err))


func _start_list(app: String, seconds: float) -> void:
	lister = AtyhaLister.new()
	var err := lister.open(app)
	if err != OK:
		_say("FAILED list %s" % error_string(err))
		lister = null
		get_tree().quit(2)
		return
	list_t0 = Time.get_ticks_msec()
	list_ms = int(seconds * 1000)


# every frame in the list mode: poll, and print the rooms when the time is up
func _poll_list() -> void:
	lister.poll()
	if Time.get_ticks_msec() - list_t0 < list_ms:
		return
	for r in lister.rooms():
		_say('ROOM %s "%s" %d/%d pw=%s pow=%d' % [Atyha.display_code(r.code), r.name, r.players, r.max,
				str(r.password).to_lower(), r.pow])
	lister.close()
	lister = null
	if cli:
		get_tree().quit(0)


func _on_failed(error: String, reason: String) -> void:
	_say("FAILED %s %s" % [error, reason])
	if cli:
		get_tree().quit(2)


func _json(meta: Dictionary) -> String:
	return "null" if meta.is_empty() else JSON.stringify(meta)


func _process(_delta: float) -> void:
	if lister:
		_poll_list()
	elif hosting:
		_echo_host()
	elif me:
		_echo_join()


# the host's half of the echo contract, for every connected peer
func _echo_host() -> void:
	for p in peers.peers:
		for ch in [p.reliable, p.unreliable]:
			while ch.get_available_packet_count() > 0:
				var pkt: PackedByteArray = ch.get_packet()
				if ch.was_string_packet():
					var text := pkt.get_string_from_utf8()
					if ch == p.reliable:
						AtyhaPeers.Peer.send_text(ch, "echo " + text)
					else:
						AtyhaPeers.Peer.send_text(ch, text)
					_log("got %s" % text)
				else:
					AtyhaPeers.Peer.send_bytes(ch, pkt)


# the joiner's half: "hi" on reliable, then 1,2,3 on unreliable (re-sent each
# second until it comes back: that channel may drop it)
func _echo_join() -> void:
	var now := Time.get_ticks_msec()
	while me.reliable.get_available_packet_count() > 0:
		var pkt := me.reliable.get_packet()
		if got_text == "":
			got_text = pkt.get_string_from_utf8()
			AtyhaPeers.Peer.send_bytes(me.unreliable, PackedByteArray([1, 2, 3]))
			last_bin_send = now
	while me.unreliable.get_available_packet_count() > 0:
		var pkt := me.unreliable.get_packet()
		if got_bin.is_empty():
			got_bin = pkt
	if got_text != "" and got_bin.is_empty() and now - last_bin_send > 1000:
		AtyhaPeers.Peer.send_bytes(me.unreliable, PackedByteArray([1, 2, 3]))
		last_bin_send = now
	if got_text != "" and not got_bin.is_empty():
		_say("RELIABLE %s" % got_text)
		var parts := PackedStringArray()
		for b in got_bin:
			parts.append(str(b))
		_say("UNRELIABLE %s" % ",".join(parts))
		var ok := got_text == "echo hi"
		me.close()
		me = null
		if cli:
			get_tree().quit(0 if ok else 1)
	elif now - echo_t0 > ECHO_MS:
		me.close()
		me = null
		_on_failed("timeout", "no echo")


# ---------------------------------------------------------------- the window

func _say(line: String) -> void:
	print(line)
	_log(line)


func _log(line: String) -> void:
	if ui_log:
		ui_log.append_text(line + "\n")


func _build_ui() -> void:
	var box := VBoxContainer.new()
	box.set_anchors_and_offsets_preset(Control.PRESET_FULL_RECT, Control.PRESET_MODE_MINSIZE, 16)
	add_child(box)
	ui_password = LineEdit.new()
	ui_password.placeholder_text = "password (optional)"
	ui_password.secret = true
	box.add_child(ui_password)
	var host_button := Button.new()
	host_button.text = "Host"
	host_button.pressed.connect(func():
		ui_status.text = "Opening the room..."
		_start_host(DEFAULT_APP, ui_password.text))
	box.add_child(host_button)
	ui_code = LineEdit.new()
	ui_code.placeholder_text = "room code (XXXX-XXXX)"
	box.add_child(ui_code)
	var join_button := Button.new()
	join_button.text = "Join"
	join_button.pressed.connect(func():
		ui_status.text = "Joining %s..." % ui_code.text
		_start_join(DEFAULT_APP, ui_code.text, ui_password.text))
	box.add_child(join_button)
	ui_status = Label.new()
	ui_status.text = "Host a room, or type a code and join."
	box.add_child(ui_status)
	ui_log = RichTextLabel.new()
	ui_log.size_flags_vertical = Control.SIZE_EXPAND_FILL
	ui_log.scroll_following = true
	box.add_child(ui_log)
