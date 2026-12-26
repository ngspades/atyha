# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# The host of a room (spec section 7.2):
#
#   var host := preload("res://addons/atyha/host.gd").new()
#   host.opened.connect(func(): print(host.get_display_code()))
#   host.offer_received.connect(func(attempt, sdp, meta): host.answer(attempt, answer_sdp))
#   host.open("my-game-<random>", "", "password or empty", ice_servers, {"name": "my room"})
#   # every frame: host.poll();  host.close() ends the room
extends RefCounted

const Bytes := preload("res://addons/atyha/crypto/bytes.gd")
const Protocol := preload("res://addons/atyha/protocol.gd")
const Nostr := preload("res://addons/atyha/nostr.gd")
const Jobs := preload("res://addons/atyha/jobs.gd")
const Directory := preload("res://addons/atyha/directory.gd")

## the room is reachable (a relay confirmed the subscription): show the code
signal opened
## a joiner whose password was right sent its offer: answer(attempt, sdp) or reject(attempt, reason)
signal offer_received(attempt: String, sdp: String, meta: Dictionary)
signal log_line(text: String)

## relays to use in place of the defaults (set before open)
var relays: PackedStringArray = PackedStringArray()
var hello_budget := 20

var _app := ""
var _code := ""
var _password := ""
var _ice: Array = []
var _meta: Dictionary = {}
var _id := ""
var _bus: Nostr
var _jobs := Jobs.new()
var _attempts := {}  # sid (b64u) -> {joiner, keys, pake, reply, busy, at, sid_bytes}
var _hellos: Array = []
var _open := false
var _closed := false
var _last_sweep := 0
# the directory listing (spec 11.4): null until the first list or set_listing, kept by unlist
var _listing = null  # {name, players, max, pw, pow}
var _listed := false
var _dir: Nostr  # null while the room is not listed
var _leaving: Array = []  # directory buses of ended listings, still sending their gone
var _dir_ready := false
var _announced := false  # a room was published (or is being mined) in this listing
var _last_room := -100000
var _room_pending := false
var _room_dirty := false
var _next_room := 0
var _reply_at := 0


## opens the room; code "" draws a new one. Returns OK or ERR_INVALID_PARAMETER.
func open(app: String, code: String = "", password: String = "", ice: Array = [], meta: Dictionary = {}) -> Error:
	if not Protocol.check_app(app):
		return ERR_INVALID_PARAMETER
	var c := Protocol.generate_code() if code == "" else Protocol.parse_code(code)
	if c == "":
		return ERR_INVALID_PARAMETER
	_app = app
	_code = c
	_password = password
	_ice = ice
	_meta = meta
	_id = Bytes.b64u(Bytes.random(16))
	_bus = Nostr.new(Protocol.topic(app, c), Array(relays))
	_bus.ready.connect(_on_ready)
	_bus.message.connect(_on_message)
	_bus.log_line.connect(func(t): log_line.emit(t))
	return OK


func get_code() -> String:
	return _code


func get_display_code() -> String:
	return Protocol.display_code(_code)


func is_open() -> bool:
	return _open and not _closed


func poll() -> void:
	if _closed or _bus == null:
		return
	_bus.poll()
	_jobs.poll()
	var now := Time.get_ticks_msec()
	if _dir:
		_dir.poll()
		if _dir_ready and now >= _next_room:
			_announce()
		if _reply_at > 0 and now >= _reply_at:
			_reply_at = 0
			if now - _last_room >= Directory.REPLY_GAP_MS:
				_announce()
	if now - _last_sweep > 10000:
		_last_sweep = now
		for sid in _attempts.keys():
			if now - int(_attempts[sid]["at"]) > 60000:
				_attempts.erase(sid)


func close() -> void:
	if _closed:
		return
	_closed = true
	_jobs.clear()
	if _bus:
		_bus.close()
		_bus = null  # its signals hold callables of this host: drop the cycle
	unlist()


## whether the room is listed in the directory now (or will be, once it opens)
func is_listed() -> bool:
	return _listed


## Lists the room in the directory of its app (spec 11.4): now when the room is open, else when it opens.
## listing: {max (1..255), name ("", at most 32 characters), players (1; 0..max), password (whether the room has
## one, by default as it is), pow (bits of proof of work, 1..40; 18)}. Empty: lists again what was listed before
## unlist(), with the changes set_listing made meanwhile. Each listing is a new directory subscription with a new key.
## Returns OK (also when listed already and listing is empty), ERR_INVALID_PARAMETER (out of range: nothing changes),
## ERR_ALREADY_EXISTS (listed already: use set_listing, or unlist first), ERR_DOES_NOT_EXIST (empty and never listed)
## or ERR_UNCONFIGURED (before open() or after close()).
func list(listing: Dictionary = {}) -> Error:
	if _closed or _bus == null:
		return ERR_UNCONFIGURED
	if _listed:
		return OK if listing.is_empty() else ERR_ALREADY_EXISTS
	if not listing.is_empty():
		var name = listing.get("name", "")
		var players = listing.get("players", 1)
		var max_players = listing.get("max")
		var password = listing.get("password", _password != "")
		var pow = listing.get("pow", Directory.HOST_POW)
		if not name is String or not password is bool:
			return ERR_INVALID_PARAMETER
		for v in [players, max_players, pow]:
			if not Directory.is_int(v):
				return ERR_INVALID_PARAMETER
		if Directory.check_listing(name, int(players), int(max_players), int(pow)) != OK:
			return ERR_INVALID_PARAMETER
		_listing = {"name": name, "players": int(players), "max": int(max_players), "pw": password, "pow": int(pow)}
	elif _listing == null:
		return ERR_DOES_NOT_EXIST
	_listed = true
	if _open:
		_start_listing()
	return OK


## Stops listing the room and keeps it open (spec 11.4): sends a gone (best effort) and closes the directory
## subscription. Joining by code still works. Nothing happens when the room is not listed.
func unlist() -> void:
	_listed = false
	if _dir == null:
		return
	var dir := _dir
	_dir = null
	for c in dir.ready.get_connections():
		dir.ready.disconnect(c["callable"])
	for c in dir.raw.get_connections():
		dir.raw.disconnect(c["callable"])
	dir.cancel_pending()  # a room still being mined must not go out after the gone
	if _announced:
		# gone (best effort): mined and sent after this returns, then the directory bus closes itself
		dir.publish_raw(Directory.gone_text(_code), int(_listing["pow"]))
		dir.close_when_done()
		_leaving.append(dir)
	else:
		dir.close()  # nothing was announced with this key
	_dir_ready = false
	_announced = false
	_room_pending = false
	_room_dirty = false
	_reply_at = 0


## Changes what the directory shows (name, players, max), at once; while the room is not listed after unlist() the
## change is kept for the next list() and nothing is sent. On a room that never had a listing it makes the first one,
## as list() does, once opened. Arguments as in list(); password and pow count only in that first call.
## Returns OK, ERR_INVALID_PARAMETER (out of range) or ERR_UNCONFIGURED (closed, or no listing yet and not open).
func set_listing(name: String, players: int, max_players: int, password: bool, pow: int = Directory.HOST_POW) -> Error:
	if Directory.check_listing(name, players, max_players, pow) != OK:
		return ERR_INVALID_PARAMETER
	if _closed or (_listing == null and not _open):
		return ERR_UNCONFIGURED
	if _listing == null:
		return list({"name": name, "players": players, "max": max_players, "password": password, "pow": pow})
	_listing["name"] = name
	_listing["players"] = players
	_listing["max"] = max_players
	if _dir_ready:
		_announce()
	return OK


# a new directory subscription (and key) for this listing
func _start_listing() -> void:
	_last_room = -100000
	_dir = Nostr.new(Directory.dir_topic(_app), Array(relays), true)
	_dir.ready.connect(func():
		_dir_ready = true
		_announce())
	_dir.raw.connect(func(content: String, _info: Dictionary):
		var m = Directory.parse(content)
		if m != null and m["t"] == "ls" and _reply_at == 0 and Time.get_ticks_msec() - _last_room >= Directory.REPLY_GAP_MS:
			_reply_at = Time.get_ticks_msec() + randi() % Directory.REPLY_JITTER_MS)
	_dir.log_line.connect(func(t): log_line.emit("directory " + t))


# publishes a room now (one at a time: a change while one is mined is sent right after it)
func _announce() -> void:
	if _dir == null or _listing == null:
		return
	# the gone of the listing before goes first (11.4): a lister that got this room before it would keep the old
	# entry and ignore the new key. Until then poll() tries again.
	_leaving = _leaving.filter(func(b): return not b.is_closed())
	if not _leaving.is_empty():
		_next_room = 0
		return
	_next_room = Time.get_ticks_msec() + Directory.ANNOUNCE_MS
	if _room_pending:
		_room_dirty = true
		return
	_room_pending = true
	_announced = true
	var text := Directory.room_text(_code, _listing["name"], _listing["players"], _listing["max"], _listing["pw"])
	_dir.publish_raw(text, int(_listing["pow"]), func():
		_room_pending = false
		_last_room = Time.get_ticks_msec()
		if _room_dirty:
			_room_dirty = false
			_announce())


## sends the answer SDP for an attempt from offer_received; false when the attempt is unknown or answered
func answer(attempt: String, sdp: String) -> bool:
	return _reply(attempt, "answer", {"sdp": sdp})


## refuses an attempt; the joiner gets "rejected" with this reason
func reject(attempt: String, reason: String) -> bool:
	return _reply(attempt, "reject", {"reason": reason})


func _reply(attempt: String, t: String, payload: Dictionary) -> bool:
	var a = _attempts.get(attempt)
	if a == null or a["reply"] != null:
		return false
	a["reply"] = {"v": 1, "t": t, "sid": attempt, "from": _id, "to": a["joiner"],
		"c": Protocol.seal(a["keys"]["hj"], 1, t, a["sid_bytes"], payload)}
	a["at"] = Time.get_ticks_msec()
	_bus.publish(a["reply"])
	return true


func _on_ready() -> void:
	if not _open and not _closed:
		_open = true
		if _listed:
			_start_listing()
		opened.emit()


func _on_message(m: Dictionary) -> void:
	if m["t"] == "hello":
		_on_hello(m)
	elif m["t"] == "offer" and m.get("to") == _id:
		_on_offer(m)


func _on_hello(m: Dictionary) -> void:
	var sid: String = m["sid"]
	var known = _attempts.get(sid)
	if known != null:
		if known["joiner"] == m["from"] and known["pake"] != null:
			_bus.publish(known["pake"])
		return
	var now := Time.get_ticks_msec()
	_hellos = _hellos.filter(func(t): return t > now - 60000)
	if _hellos.size() >= hello_budget:
		log_line.emit("hello ignored: over the budget")
		return
	_hellos.append(now)
	var sid_bytes: PackedByteArray = Bytes.unb64u(sid)
	var Ya: PackedByteArray = Bytes.unb64u(m["Y"])
	var a := {"joiner": m["from"], "keys": null, "pake": null, "reply": null, "busy": false, "at": now, "sid_bytes": sid_bytes}
	_attempts[sid] = a
	var prs := Protocol.prs(_code, _password)
	var ci := Protocol.ci(_app)
	var yb := Protocol.sample_scalar()
	# CPace on a worker: Yb, K, ISK, the keys
	_jobs.add(func():
		var B := Protocol.share(prs, ci, sid_bytes, yb)
		var K = Protocol.scalar_mult_vfy(B[0], Ya)
		if K == null:
			return null
		return [B[1], Protocol.keys(Protocol.isk(sid_bytes, K, Ya, B[1]), sid_bytes)],
		func(r):
			if r == null or _closed:
				_attempts.erase(sid)
				return
			var payload := {}
			if not _ice.is_empty():
				payload["ice"] = _ice
			if not _meta.is_empty():
				payload["meta"] = _meta
			a["keys"] = r[1]
			a["pake"] = {"v": 1, "t": "pake", "sid": sid, "from": _id, "to": a["joiner"], "Y": Bytes.b64u(r[0]),
				"c": Protocol.seal(r[1]["hj"], 0, "pake", sid_bytes, payload)}
			_bus.publish(a["pake"]))


func _on_offer(m: Dictionary) -> void:
	var a = _attempts.get(m["sid"])
	if a == null or a["joiner"] != m["from"] or a["keys"] == null:
		return
	if a["reply"] != null:
		_bus.publish(a["reply"])
		return
	if a["busy"]:
		return
	var p = Protocol.open(a["keys"]["jh"], 0, "offer", a["sid_bytes"], m["c"])
	if p == null or not p.get("sdp") is String:
		return  # wrong password, or forged
	a["busy"] = true
	var meta = p.get("meta")
	offer_received.emit(m["sid"], p["sdp"], meta if meta is Dictionary else {})
