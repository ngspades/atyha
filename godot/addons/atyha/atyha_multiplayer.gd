# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# Godot's high-level multiplayer over atyha: one player hosts a room and gets a
# code, the others join by the code, and the game uses Godot's own API as with
# ENet: @rpc, MultiplayerSpawner, MultiplayerSynchronizer, peer_connected,
# server_disconnected... No server of your own: the WebRTC offer and answer go
# through public Nostr relays (host.gd, joiner.gd), and the game traffic goes
# straight between the players over a WebRTCMultiplayerPeer.
#
#   const AtyhaMultiplayer := preload("res://addons/atyha/atyha_multiplayer.gd")
#   var net := AtyhaMultiplayer.new()
#   add_child(net)
#   net.room_opened.connect(func(code): $Code.text = code)        # host: "HK4M-7TRW"
#   net.join_failed.connect(func(error, reason): $Status.text = error)
#   net.host_game(APP_ID, {"max_players": 4})     # sets multiplayer.multiplayer_peer
#   net.join_game(APP_ID, "hk4m 7trw")            # then multiplayer.connected_to_server
#
# The host is peer 1 (the server); joiners connect to it only, and Godot relays
# between them (SceneMultiplayer.server_relay, on by default), as with ENet.
# These connections use the channels WebRTCMultiplayerPeer makes, not atyha's
# "reliable"/"unreliable" profile, so they talk to Godot games only (an RPC game
# does anyway). For raw channels that interoperate with every atyha client, use
# atyha_peers.gd instead.
#
# Pure GDScript (no native code of its own). WebRTC: the webrtc-native plugin on
# desktop and mobile (addons/webrtc_native, "WebRTC plugin" in the Asset
# Library); web exports use the browser's WebRTC.
extends Node

const AtyhaPeers := preload("res://addons/atyha/atyha_peers.gd")
const AtyhaHost := preload("res://addons/atyha/host.gd")
const AtyhaJoiner := preload("res://addons/atyha/joiner.gd")
const DEFAULT_ICE := [{"urls": ["stun:stun.l.google.com:19302"]}]
const GATHER_MS := 5000
const CONNECT_MS := 20000
const ID_KEY := "godot_peer_id"
const VERSION_KEY := "godot_protocol"

## host: the room is reachable; show this code to the players ("HK4M-7TRW")
signal room_opened(code: String)
## joiner: connected to the host (multiplayer.connected_to_server fires too)
signal joined
## joiner: could not join. error: an atyha error name (bad_code, no_relay,
## no_room, wrong_password, rejected, no_answer, cancelled), or "webrtc" /
## "timeout" when the direct connection did not open. reason: details (for
## "rejected", the host's own text: "room full"...)
signal join_failed(error: String, reason: String)
## a log line of the signalling (relays, attempts), for debugging
signal log_line(text: String)

## the MultiplayerAPI to drive; default: the scene tree's
var api: MultiplayerAPI
## the WebRTCMultiplayerPeer in use (null when idle)
var peer: WebRTCMultiplayerPeer
## the atyha host while hosting (null otherwise); to list or unlist the room use list() and unlist() below
var room: AtyhaHost

var _joiner: AtyhaJoiner
var _ice: Array = []
var _max_players := 0
var _protocol := ""
var _pending: Array[Pending] = []
var _join_pending: Pending
var _connect_deadline := 0
var _metas := {}
var _listed: Dictionary = {}
var _has_password := false


# a connection being negotiated: its description, its candidates, its deadlines
class Pending extends RefCounted:
	var pc: WebRTCPeerConnection
	var id := 0
	var attempt := ""
	var local_sdp := ""
	var candidates: Array = []
	var t0 := 0
	var created := Time.get_ticks_msec()
	var remote_set := false

	func unhook() -> void:
		if pc == null:
			return
		for sig in ["session_description_created", "ice_candidate_created"]:
			for c in pc.get_signal_connection_list(sig):
				pc.disconnect(sig, c["callable"])


## Opens a room and makes this game the server (peer 1). Options, all optional:
##   password (String), meta (Dictionary sent to joiners), max_players (int,
##   the host included; 0: no limit), ice (Array of ICE servers, sent to the
##   joiners: add TURN here), protocol (String: joiners with another one are
##   refused, put your game's network version here), code (String: reopen a
##   known code), listed (Dictionary {name, max}: list the room in the public
##   directory of the app; the player count follows the connected peers).
## Returns OK, or an error when the room could not be opened.
func host_game(app: String, options: Dictionary = {}) -> Error:
	close()
	_ice = options.get("ice", [])
	_max_players = int(options.get("max_players", 0))
	_protocol = String(options.get("protocol", ""))
	peer = WebRTCMultiplayerPeer.new()
	var err := peer.create_server()
	if err != OK:
		peer = null
		return err
	room = AtyhaHost.new()
	_listed = options.get("listed", {})
	_has_password = String(options.get("password", "")) != ""
	room.opened.connect(_on_room_opened)
	room.offer_received.connect(_on_offer)
	room.log_line.connect(func(t): log_line.emit(t))
	var meta: Dictionary = options.get("meta", {}).duplicate()
	meta[VERSION_KEY] = _protocol
	err = room.open(app, String(options.get("code", "")), String(options.get("password", "")), _ice, meta)
	if err != OK:
		close()
		return err
	if not _listed.is_empty():
		var l := _listed
		_listed = {}
		err = list(l)
		if err != OK:
			log_line.emit("listing refused: %s (name at most 32 characters, max 1..255)" % error_string(err))
	_api().multiplayer_peer = peer
	peer.peer_connected.connect(func(_id): _update_listing())
	peer.peer_disconnected.connect(_on_peer_disconnected)
	return OK


## Joins a room by its code as typed (any case, spaces or dash). Options, all
## optional: password, meta (Dictionary sent to the host), protocol (must equal
## the host's), ice. The result comes as joined (and
## multiplayer.connected_to_server) or join_failed.
func join_game(app: String, code: String, options: Dictionary = {}) -> Error:
	close()
	_ice = options.get("ice", [])
	var my_id := _random_id()
	peer = WebRTCMultiplayerPeer.new()
	var err := peer.create_client(my_id)
	if err != OK:
		peer = null
		return err
	_joiner = AtyhaJoiner.new()
	_joiner.need_offer.connect(_on_need_offer)
	_joiner.answered.connect(_on_answered)
	_joiner.failed.connect(_fail)
	_joiner.log_line.connect(func(t): log_line.emit(t))
	var meta: Dictionary = options.get("meta", {}).duplicate()
	meta[ID_KEY] = my_id
	meta[VERSION_KEY] = String(options.get("protocol", ""))
	err = _joiner.join(app, code, String(options.get("password", "")), meta)
	if err != OK:
		close()
		return err
	_api().multiplayer_peer = peer
	return OK


## Leaves: closes the room (host) or the connection (joiner), and puts the
## MultiplayerAPI back offline.
func close() -> void:
	if room:
		room.close()
		room = null
	if _joiner:
		_joiner.close()
		_joiner = null
	for p in _pending:
		p.unhook()
	_pending.clear()
	if _join_pending:
		_join_pending.unhook()
		_join_pending = null
	_connect_deadline = 0
	if peer:
		if _api().multiplayer_peer == peer:
			_api().multiplayer_peer = OfflineMultiplayerPeer.new()
		peer.close()
		peer = null


## Lists the hosted room in the public directory: listed is {name, max} as in host_game; the player count follows
## the connected peers. Empty: lists again what was listed before unlist(). Host only; errors as in host.gd's list().
func list(listed: Dictionary = {}) -> Error:
	if room == null:
		return ERR_UNCONFIGURED
	if listed.is_empty():
		return room.list()
	var mx := _listed_max(listed)
	var err := room.list({"name": String(listed.get("name", "")), "players": _player_count(mx), "max": mx, "password": _has_password})
	if err == OK:
		_listed = listed.duplicate()
	return err


## Takes the hosted room off the directory; it stays open, and joining by code still works.
func unlist() -> void:
	if room:
		room.unlist()


## Whether the hosted room is listed now (or will be, once it opens).
func is_listed() -> bool:
	return room != null and room.is_listed()


## The joiner's meta as the host received it, by peer id (host only).
func peer_meta(id: int) -> Dictionary:
	return _metas.get(id, {})



func _exit_tree() -> void:
	close()


func _api() -> MultiplayerAPI:
	if api:
		return api
	if is_inside_tree():
		return get_tree().get_multiplayer()
	# not added to the tree yet (host_game right after new()): the main loop's
	return (Engine.get_main_loop() as SceneTree).get_multiplayer()


func _process(_delta: float) -> void:
	if room:
		room.poll()
	if _joiner:
		_joiner.poll()
	var now := Time.get_ticks_msec()
	for p: Pending in _pending.duplicate():
		_step_host(p, now)
	if _join_pending:
		_step_join(_join_pending, now)
	if _connect_deadline and peer:
		if peer.get_connection_status() == MultiplayerPeer.CONNECTION_CONNECTED:
			_connect_deadline = 0
			joined.emit()
		elif now > _connect_deadline:
			_fail("timeout", "the connection to the host did not open (a strict network may need a TURN server)")


func _random_id() -> int:
	return 2 + (randi() % 0x7ffffffd)


func _new_pc(ice: Array, p: Pending) -> Error:
	var pc := WebRTCPeerConnection.new()
	var servers := ice if not ice.is_empty() else (_ice if not _ice.is_empty() else DEFAULT_ICE)
	var err := pc.initialize({"iceServers": servers})
	if err != OK:
		return err
	p.pc = pc
	# The lambdas capture p, which holds pc: unhook() breaks that cycle once the SDP is out.
	pc.session_description_created.connect(func(type: String, sdp: String):
		pc.set_local_description(type, sdp)
		p.local_sdp = sdp
		p.t0 = Time.get_ticks_msec())
	pc.ice_candidate_created.connect(func(mid: String, index: int, name: String):
		p.candidates.append([mid, index, name]))
	return OK


# the complete SDP once gathering is done (or GATHER_MS passed); "" not yet
func _gathered(p: Pending, now: int) -> String:
	if p.local_sdp == "":
		return ""
	var complete := p.pc.get_gathering_state() == WebRTCPeerConnection.GATHERING_STATE_COMPLETE
	if not complete and now - p.t0 < GATHER_MS:
		return ""
	p.pc.poll()
	return AtyhaPeers.with_candidates(p.local_sdp, p.candidates, complete)


# ---------------------------------------------------------------- host

func _on_room_opened() -> void:
	room_opened.emit(room.get_display_code())


func _listed_max(listed: Dictionary) -> int:
	return int(listed.get("max", _max_players if _max_players > 0 else 8))


# the host and its connected peers
func _player_count(mx: int) -> int:
	return min(peer.get_peers().size() + 1, mx)


# the directory entry follows the players (while the room is unlisted, the host keeps the count for the next list)
func _update_listing() -> void:
	if _listed.is_empty() or room == null or not room.is_open() or peer == null:
		return
	var mx := _listed_max(_listed)
	var err := room.set_listing(String(_listed.get("name", "")), _player_count(mx), mx, _has_password)
	if err != OK:
		log_line.emit("listing refused: %s (name at most 32 characters, max 1..255)" % error_string(err))


func _on_offer(attempt: String, sdp: String, meta: Dictionary) -> void:
	var id := int(meta.get(ID_KEY, 0))
	if id < 2:
		room.reject(attempt, "not a Godot client of this game")
		return
	if String(meta.get(VERSION_KEY, "")) != _protocol:
		room.reject(attempt, "different game version")
		return
	if peer.has_peer(id):
		room.reject(attempt, "player id already in the room")
		return
	if _max_players > 0 and peer.get_peers().size() + 1 >= _max_players:
		room.reject(attempt, "room full")
		return
	var p := Pending.new()
	p.id = id
	p.attempt = attempt
	if _new_pc(_ice, p) != OK:
		room.reject(attempt, "webrtc unavailable")
		return
	# add_peer before the remote description: it creates the negotiated channels
	if peer.add_peer(p.pc, id) != OK or p.pc.set_remote_description("offer", sdp) != OK:
		p.unhook()
		if peer.has_peer(id):
			peer.remove_peer(id)
		room.reject(attempt, "bad offer")
		return
	_metas[id] = meta
	_pending.append(p)


func _step_host(p: Pending, now: int) -> void:
	p.pc.poll()
	var sdp := _gathered(p, now)
	if sdp != "":
		_pending.erase(p)
		p.unhook()
		if room:
			room.answer(p.attempt, sdp)
	elif now - p.created > GATHER_MS + 5000:
		_pending.erase(p)
		p.unhook()
		if peer and peer.has_peer(p.id):
			peer.remove_peer(p.id)
		if room:
			room.reject(p.attempt, "the host could not answer")


func _on_peer_disconnected(id: int) -> void:
	_metas.erase(id)
	_update_listing.call_deferred()


# ---------------------------------------------------------------- joiner

func _on_need_offer(ice: Array, _host_meta: Dictionary) -> void:
	var p := Pending.new()
	if _new_pc(ice, p) != OK:
		_fail("webrtc", "WebRTCPeerConnection.initialize failed (is addons/webrtc_native installed?)")
		return
	if peer.add_peer(p.pc, 1) != OK or p.pc.create_offer() != OK:
		p.unhook()
		_fail("webrtc", "could not create the offer")
		return
	_join_pending = p


func _on_answered(sdp: String) -> void:
	var p := _join_pending
	if p == null:
		return
	if p.pc.set_remote_description("answer", sdp) != OK:
		_fail("webrtc", "the host's answer was refused")
		return
	_join_pending = null
	p.unhook()
	_connect_deadline = Time.get_ticks_msec() + CONNECT_MS


func _step_join(p: Pending, now: int) -> void:
	if p.remote_set:
		return
	p.pc.poll()
	if p.local_sdp != "" and _joiner and not _joiner.is_done():
		var sdp := _gathered(p, now)
		if sdp != "" and not p.remote_set:
			p.remote_set = true  # the offer is out; wait for the answer
			_joiner.set_offer(sdp)
	elif now - p.created > GATHER_MS + 5000:
		_fail("webrtc", "no offer was created")


func _fail(error_name: String, reason: String) -> void:
	close()
	join_failed.emit(error_name, reason)
