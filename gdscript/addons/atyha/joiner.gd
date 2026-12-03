# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# Joining a room by its code (spec section 7.1), in pure GDScript. The same
# signals and methods as the GDExtension's AtyhaJoiner:
#
#   var j := preload("res://addons/atyha/joiner.gd").new()
#   j.need_offer.connect(func(ice, host_meta): j.set_offer(make_offer(ice)))
#   j.answered.connect(func(sdp): pc.set_remote_description("answer", sdp))
#   j.failed.connect(func(error_name, reason): ...)
#   j.join("my-game-<random>", "HK4M-7TRW", "password or empty", {"player": "p1"})
#   # every frame: j.poll()
#
# Error names: bad_code, no_relay, no_room, wrong_password, rejected (reason:
# the host's text), no_answer, cancelled.
extends RefCounted

const Bytes := preload("res://addons/atyha/crypto/bytes.gd")
const Protocol := preload("res://addons/atyha/protocol.gd")
const Nostr := preload("res://addons/atyha/nostr.gd")
const Jobs := preload("res://addons/atyha/jobs.gd")

## the password is right: make the peer connection (with ice when non-empty), gather, then set_offer(sdp)
signal need_offer(ice: Array, host_meta: Dictionary)
## the host's answer SDP: set it as the remote description; the joiner is done
signal answered(sdp: String)
signal failed(error_name: String, reason: String)
signal log_line(text: String)

var relays: PackedStringArray = PackedStringArray()

var _app := ""
var _code := ""
var _password := ""
var _meta: Dictionary = {}
var _timeout := 25000
var _sid := PackedByteArray()
var _sid_b64 := ""
var _me := ""
var _A: Array = []  # [ya, Ya]
var _hello: Dictionary = {}
var _bus: Nostr
var _jobs := Jobs.new()
var _ready := false
var _host := ""
var _keys: Dictionary = {}
var _offer: Dictionary = {}
var _bad_pake_at := 0
var _pakes: Array = []
var _repeat: Dictionary = {}
var _repeat_at := 0
var _t0 := 0
var _hello_at := 0
var _need_offer_at := 0
var _offer_at := 0
var _done := false
var _error := ["", ""]


## starts joining; the result comes as answered or failed (from poll)
func join(app: String, code: String, password: String = "", meta: Dictionary = {}, timeout_ms: int = 25000) -> Error:
	_t0 = Time.get_ticks_msec()
	if not Protocol.check_app(app):
		return ERR_INVALID_PARAMETER
	_code = Protocol.parse_code(code)
	if _code == "":
		_error = ["bad_code", "that is not a room code"]
		return OK
	_app = app
	_password = password
	_meta = meta
	_timeout = timeout_ms
	_sid = Bytes.random(16)
	_sid_b64 = Bytes.b64u(_sid)
	_me = Bytes.b64u(Bytes.random(16))
	var prs := Protocol.prs(_code, password)
	var ci := Protocol.ci(app)
	var sid := _sid
	var ya := Protocol.sample_scalar()
	_jobs.add(func(): return Protocol.share(prs, ci, sid, ya), func(A):
		_A = A
		_hello = {"v": 1, "t": "hello", "sid": _sid_b64, "from": _me, "Y": Bytes.b64u(A[1])}
		_maybe_hello())
	_bus = Nostr.new(Protocol.topic(app, _code), Array(relays))
	_bus.ready.connect(func():
		_ready = true
		_maybe_hello())
	_bus.message.connect(_on_message)
	_bus.log_line.connect(func(t): log_line.emit(t))
	return OK


func is_done() -> bool:
	return _done


func cancel() -> void:
	if not _done:
		_error = ["cancelled", "cancelled"]


func close() -> void:
	_done = true
	_jobs.clear()
	if _bus:
		_bus.close()
		_bus = null


## the complete offer SDP, after need_offer; false when it is not the time
func set_offer(sdp: String) -> bool:
	if _done or _host == "" or not _offer.is_empty():
		return false
	var payload := {"sdp": sdp}
	if not _meta.is_empty():
		payload["meta"] = _meta
	_offer = {"v": 1, "t": "offer", "sid": _sid_b64, "from": _me, "to": _host,
		"c": Protocol.seal(_keys["jh"], 0, "offer", _sid, payload)}
	_offer_at = Time.get_ticks_msec()
	_every(_offer)
	return true


func poll() -> void:
	if _done:
		return
	if _error[0] != "":
		_finish_error(_error[0], _error[1])
		return
	if _bus:
		_bus.poll()
	if _done:
		return  # answered or failed inside the bus's poll
	_jobs.poll()
	if _done:
		return
	_next_pake()
	var now := Time.get_ticks_msec()
	if not _repeat.is_empty() and now >= _repeat_at:
		_bus.publish(_repeat)
		_repeat_at = now + 2000
	if not _ready and now - _t0 > 10000:
		_finish_error("no_relay", "no relay could be reached")
	elif _host == "":
		if _bad_pake_at > 0 and now - _bad_pake_at > 4000:
			_finish_error("wrong_password", "wrong password")
		elif _hello_at > 0 and now - _hello_at > _timeout:
			if _bad_pake_at > 0:
				_finish_error("wrong_password", "wrong password")
			else:
				_finish_error("no_room", "nobody is hosting that code")
	elif _offer.is_empty():
		if now - _need_offer_at > _timeout:
			_finish_error("no_answer", "no offer was made")
	elif now - _offer_at > _timeout:
		_finish_error("no_answer", "the host did not answer")


func _finish_error(e: String, why: String) -> void:
	if _done:
		return
	close()
	failed.emit(e, why)


func _every(m: Dictionary) -> void:
	_repeat = m
	_bus.publish(m)
	_repeat_at = Time.get_ticks_msec() + 2000


func _maybe_hello() -> void:
	if _ready and not _hello.is_empty() and _hello_at == 0 and not _done:
		_hello_at = Time.get_ticks_msec()
		_every(_hello)


func _on_message(m: Dictionary) -> void:
	if _done or m["sid"] != _sid_b64 or m.get("to") != _me:
		return
	if m["t"] == "pake" and _host == "":
		_pakes.append(m)
	elif (m["t"] == "answer" or m["t"] == "reject") and m["from"] == _host and not _offer.is_empty():
		var p = Protocol.open(_keys["hj"], 1, m["t"], _sid, m["c"])
		if p == null:
			return
		if m["t"] == "answer" and p.get("sdp") is String:
			var sdp: String = p["sdp"]
			close()
			answered.emit(sdp)
		elif m["t"] == "reject":
			var reason = p.get("reason")
			_finish_error("rejected", reason if reason is String else "refused")


# pakes one at a time, on a worker (CPace: K, ISK, keys)
func _next_pake() -> void:
	if _pakes.is_empty() or _jobs.busy() or _host != "" or _A.is_empty():
		return
	var m: Dictionary = _pakes.pop_front()
	var A := _A
	var sid := _sid
	var Yb: PackedByteArray = Bytes.unb64u(m["Y"])
	_jobs.add(func():
		var K = Protocol.scalar_mult_vfy(A[0], Yb)
		if K == null:
			return null
		return Protocol.keys(Protocol.isk(sid, K, A[1], Yb), sid),
		func(keys):
			if _done or _host != "":
				return
			var p = Protocol.open(keys["hj"], 0, "pake", sid, m["c"]) if keys != null else null
			if p == null:
				if _bad_pake_at == 0:
					_bad_pake_at = Time.get_ticks_msec()
				return
			_host = m["from"]
			_keys = keys
			_repeat = {}
			_need_offer_at = Time.get_ticks_msec()
			var ice = p.get("ice")
			var meta = p.get("meta")
			need_offer.emit(ice if ice is Array else [], meta if meta is Dictionary else {}))
