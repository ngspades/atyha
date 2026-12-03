# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# atyha's DataChannel profile (spec section 9) on Godot's WebRTCPeerConnection:
# the signalling of host.gd and joiner.gd (pure GDScript)
# plus the peer connections, so a game gets open channels.
#
#   var peers := preload("res://addons/atyha/atyha_peers.gd").new()
#   add_child(peers)                         # it polls everything in _process
#   peers.peer_connected.connect(func(p): ...)  # p.reliable, p.unreliable, p.meta
#   peers.host("my-game", "", "secret")      # -> opened(display_code)
#   peers.join("my-game", "HK4M-7TRW", "secret")  # -> peer_connected / failed
#
# Profile: "reliable" (ordered, reliable) and "unreliable" (ordered = false,
# maxRetransmits = 0), both created by the joiner before its offer. No
# trickle ICE: atyha carries one complete offer and one complete answer.
#
# Godot's WebRTCPeerConnection is trickle-style: session_description_created
# hands over the SDP *before* gathering (no a=candidate lines in it), then
# ice_candidate_created fires once per candidate, and there is no way to read
# the local description back. So this script keeps the description, collects
# every candidate, waits until get_gathering_state() is COMPLETE (or 5 s
# passed), polls once more (the extension queues its signals and delivers
# them from poll(), so candidates found just before completion are flushed),
# then writes the candidates into the SDP itself: each "a=candidate:..." line
# goes at the end of the media section whose a=mid matches the candidate's
# mid (else the section at its m-line index), followed by
# "a=end-of-candidates" once gathering is complete.
#
# Pure GDScript signalling (host.gd, joiner.gd). WebRTC: the webrtc-native
# plugin on desktop and mobile (addons/webrtc_native, "WebRTC plugin" in the
# Asset Library); web exports use the browser's WebRTC, nothing to install.
extends Node

const AtyhaHost := preload("res://addons/atyha/host.gd")
const AtyhaJoiner := preload("res://addons/atyha/joiner.gd")
const DEFAULT_ICE := [{"urls": ["stun:stun.l.google.com:19302"]}]
const GATHER_MS := 5000
const OPEN_MS := 20000

## the host's room is reachable: show this code ("HK4M-7TRW")
signal opened(display_code: String)
## a joiner (on the host) or the host (on the joiner): both channels are open
signal peer_connected(peer: Peer)
## the joiner could not connect: error is an atyha error name ("no_room",
## "wrong_password"...) or "webrtc" / "timeout" for the connection itself
signal failed(error: String, reason: String)
## a log line of the signalling (relays, attempts)
signal log_line(text: String)
## the complete local description (candidates included) as it is sent
signal local_sdp_sent(sdp: String)


## one connection: the peer connection and the two channels of the profile
class Peer extends RefCounted:
	var pc: WebRTCPeerConnection
	var reliable: WebRTCDataChannel
	var unreliable: WebRTCDataChannel
	var meta: Dictionary = {}  # the other side's meta

	static func send_text(ch: WebRTCDataChannel, text: String) -> Error:
		ch.write_mode = WebRTCDataChannel.WRITE_MODE_TEXT
		return ch.put_packet(text.to_utf8_buffer())

	static func send_bytes(ch: WebRTCDataChannel, bytes: PackedByteArray) -> Error:
		ch.write_mode = WebRTCDataChannel.WRITE_MODE_BINARY
		return ch.put_packet(bytes)

	func is_connected_peer() -> bool:
		return pc != null and pc.get_connection_state() == WebRTCPeerConnection.STATE_CONNECTED

	func close() -> void:
		if pc:
			unhook()
			pc.close()

	# drops the signal connections this script made on pc: their callables
	# hold the connection's own state (pc -> callable -> Pending -> Peer -> pc),
	# a reference cycle that would keep the peer connection alive forever
	# (and webrtc-native's shutdown waits for every peer connection to go)
	func unhook() -> void:
		for sig in ["session_description_created", "ice_candidate_created", "data_channel_received"]:
			for c in pc.get_signal_connection_list(sig):
				pc.disconnect(sig, c["callable"])


# a connection being made: its description, candidates, deadlines
class Pending extends RefCounted:
	var peer := Peer.new()
	var attempt := ""      # host: the attempt to answer
	var local_sdp := ""    # the description, without candidates
	var candidates: Array = []  # [mid, index, line]
	var t0 := 0            # when gathering started (ms)
	var sent := false      # the SDP went out
	var t_sent := 0
	var remote_set := false
	var created := Time.get_ticks_msec()


var ice_servers: Array = []  # host: sent to joiners; both: used when the other side sends none
var host_obj: AtyhaHost
var joiner_obj: AtyhaJoiner
var peers: Array[Peer] = []  # connected peers, polled every frame until closed
var _pending: Array[Pending] = []
var _join_pending: Pending


## opens a room (code "" makes a fresh one); returns OK or an error
func host(app: String, code: String = "", password: String = "", meta: Dictionary = {}, ice: Array = []) -> Error:
	close()
	ice_servers = ice
	host_obj = AtyhaHost.new()
	host_obj.opened.connect(func(): opened.emit(host_obj.get_display_code()))
	host_obj.offer_received.connect(_on_offer)
	host_obj.log_line.connect(func(t): log_line.emit(t))
	return host_obj.open(app, code, password, ice, meta)


## joins a room by its code as typed
func join(app: String, code: String, password: String = "", meta: Dictionary = {}, ice: Array = []) -> Error:
	close()
	ice_servers = ice
	joiner_obj = AtyhaJoiner.new()
	joiner_obj.need_offer.connect(_on_need_offer)
	joiner_obj.answered.connect(_on_answered)
	joiner_obj.failed.connect(_on_join_failed)
	joiner_obj.log_line.connect(func(t): log_line.emit(t))
	return joiner_obj.join(app, code, password, meta)


## closes the room or the join, and every peer
func close() -> void:
	if host_obj:
		host_obj.close()
		host_obj = null
	if joiner_obj:
		joiner_obj.close()
		joiner_obj = null
	for p in _pending:
		p.peer.close()
	_pending.clear()
	if _join_pending:
		_join_pending.peer.close()
		_join_pending = null
	for p in peers:
		p.close()
	peers.clear()


func _exit_tree() -> void:
	close()


func _process(_delta: float) -> void:
	if host_obj:
		host_obj.poll()
	if joiner_obj:
		joiner_obj.poll()
	var now := Time.get_ticks_msec()
	for p: Pending in _pending.duplicate():
		_step_host(p, now)
	if _join_pending:
		_step_join(_join_pending, now)
	for p: Peer in peers.duplicate():
		p.pc.poll()
		var st := p.pc.get_connection_state()
		if st == WebRTCPeerConnection.STATE_CLOSED or st == WebRTCPeerConnection.STATE_FAILED:
			peers.erase(p)


# ---------------------------------------------------------------- shared

func _new_pc(ice: Array, pending: Pending) -> Error:
	var pc := WebRTCPeerConnection.new()
	var servers := ice if not ice.is_empty() else (ice_servers if not ice_servers.is_empty() else DEFAULT_ICE)
	var err := pc.initialize({"iceServers": servers})
	if err != OK:
		return err
	pending.peer.pc = pc
	pc.session_description_created.connect(func(type: String, sdp: String):
		pc.set_local_description(type, sdp)  # a no-op in webrtc-native, required on the web
		pending.local_sdp = sdp
		pending.t0 = Time.get_ticks_msec())
	pc.ice_candidate_created.connect(func(mid: String, index: int, name: String):
		pending.candidates.append([mid, index, name]))
	return OK


# the complete SDP once gathering is done or GATHER_MS passed; "" not yet
func _gathered_sdp(p: Pending, now: int) -> String:
	if p.local_sdp == "":
		return ""
	var complete := p.peer.pc.get_gathering_state() == WebRTCPeerConnection.GATHERING_STATE_COMPLETE
	if not complete and now - p.t0 < GATHER_MS:
		return ""
	p.peer.pc.poll()  # flush the candidates queued before the state changed
	var sdp := with_candidates(p.local_sdp, p.candidates, complete)
	local_sdp_sent.emit(sdp)
	return sdp


## writes the trickled candidates into a description (see the top of the file)
static func with_candidates(sdp: String, candidates: Array, complete: bool) -> String:
	var lines := Array(sdp.replace("\r\n", "\n").split("\n"))
	while not lines.is_empty() and lines[-1] == "":
		lines.pop_back()
	# sections: [start, end) of every m= block, and their mids
	var starts: Array[int] = []
	var mids: Array[String] = []
	for i in lines.size():
		if lines[i].begins_with("m="):
			starts.append(i)
			mids.append("")
		elif lines[i].begins_with("a=mid:") and not starts.is_empty():
			mids[-1] = lines[i].substr(6).strip_edges()
	if starts.is_empty():
		return sdp
	var extra: Array = []  # per section, lines to append
	for _i in starts.size():
		extra.append([])
	for c in candidates:
		var line: String = String(c[2]).strip_edges()
		if line == "":
			continue
		if not line.begins_with("a="):
			line = "a=" + line
		if line in lines:
			continue
		var s := mids.find(String(c[0]))
		if s < 0:
			s = int(c[1]) if int(c[1]) >= 0 and int(c[1]) < starts.size() else 0
		if not line in extra[s]:
			extra[s].append(line)
	if complete:
		for s in starts.size():
			var end := starts[s + 1] if s + 1 < starts.size() else lines.size()
			if not "a=end-of-candidates" in lines.slice(starts[s], end):
				extra[s].append("a=end-of-candidates")
	# insert from the last section backwards so the indices stay right
	for s in range(starts.size() - 1, -1, -1):
		var end := starts[s + 1] if s + 1 < starts.size() else lines.size()
		for k in range(extra[s].size() - 1, -1, -1):
			lines.insert(end, extra[s][k])
	return "\r\n".join(PackedStringArray(lines)) + "\r\n"


func _channels_open(peer: Peer) -> bool:
	return peer.reliable != null and peer.unreliable != null \
		and peer.reliable.get_ready_state() == WebRTCDataChannel.STATE_OPEN \
		and peer.unreliable.get_ready_state() == WebRTCDataChannel.STATE_OPEN


# ---------------------------------------------------------------- host

func _on_offer(attempt: String, sdp: String, meta: Dictionary) -> void:
	var p := Pending.new()
	p.attempt = attempt
	p.peer.meta = meta
	if _new_pc(ice_servers, p) != OK:
		host_obj.reject(attempt, "webrtc unavailable")
		return
	p.peer.pc.data_channel_received.connect(_on_channel.bind(p))
	# webrtc-native creates the answer itself when the remote offer is set
	if p.peer.pc.set_remote_description("offer", sdp) != OK:
		host_obj.reject(attempt, "bad offer")
		p.peer.close()
		return
	_pending.append(p)


func _on_channel(ch: WebRTCDataChannel, p: Pending) -> void:
	if ch.get_label() == "reliable":
		p.peer.reliable = ch
	elif ch.get_label() == "unreliable":
		p.peer.unreliable = ch
	else:
		ch.close()


func _step_host(p: Pending, now: int) -> void:
	p.peer.pc.poll()
	if not p.sent:
		var sdp := _gathered_sdp(p, now)
		if sdp != "":
			p.sent = true
			p.t_sent = now
			if host_obj:
				host_obj.answer(p.attempt, sdp)
		elif now - p.created > GATHER_MS + 5000:  # no description came at all
			_pending.erase(p)
			p.peer.close()
			if host_obj:
				host_obj.reject(p.attempt, "the host could not answer")
		return
	if _channels_open(p.peer):
		_pending.erase(p)
		p.peer.unhook()
		peers.append(p.peer)
		peer_connected.emit(p.peer)
	elif now - p.t_sent > OPEN_MS + 10000 or p.peer.pc.get_connection_state() == WebRTCPeerConnection.STATE_FAILED:
		_pending.erase(p)
		p.peer.close()


# ---------------------------------------------------------------- joiner

func _on_need_offer(ice: Array, host_meta: Dictionary) -> void:
	var p := Pending.new()
	p.peer.meta = host_meta
	if _new_pc(ice, p) != OK:
		_fail("webrtc", "WebRTCPeerConnection.initialize failed (is addons/webrtc_native installed?)")
		return
	p.peer.reliable = p.peer.pc.create_data_channel("reliable", {})
	p.peer.unreliable = p.peer.pc.create_data_channel("unreliable", {"ordered": false, "maxRetransmits": 0})
	if p.peer.reliable == null or p.peer.unreliable == null or p.peer.pc.create_offer() != OK:
		p.peer.close()
		_fail("webrtc", "could not create the channels or the offer")
		return
	_join_pending = p


func _on_answered(sdp: String) -> void:
	var p := _join_pending
	if p == null:
		return
	if p.peer.pc.set_remote_description("answer", sdp) != OK:
		_fail("webrtc", "the host's answer was refused")
		return
	p.remote_set = true
	p.t_sent = Time.get_ticks_msec()


func _on_join_failed(error_name: String, reason: String) -> void:
	_fail(error_name, reason)


func _step_join(p: Pending, now: int) -> void:
	p.peer.pc.poll()
	if not p.sent:
		var sdp := _gathered_sdp(p, now)
		if sdp != "":
			p.sent = true
			if joiner_obj:
				joiner_obj.set_offer(sdp)
		elif now - p.created > GATHER_MS + 5000:
			_fail("webrtc", "no offer was created")
		return
	if not p.remote_set:
		return
	if _channels_open(p.peer):
		_join_pending = null
		p.peer.unhook()
		peers.append(p.peer)
		peer_connected.emit(p.peer)
	elif now - p.t_sent > OPEN_MS or p.peer.pc.get_connection_state() == WebRTCPeerConnection.STATE_FAILED:
		_fail("timeout", "the channels did not open")


func _fail(error_name: String, reason: String) -> void:
	if _join_pending:
		_join_pending.peer.close()
		_join_pending = null
	failed.emit(error_name, reason)
