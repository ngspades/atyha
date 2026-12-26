# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# The Nostr transport (spec section 8): one topic on several public relays at
# once. Publishes events signed (BIP-340) by a key drawn for this bus. A room's
# bus hands over protocol messages (message); a directory bus (dir = true, spec
# 11) hands over raw text whose event id, proof of work and signature were
# checked (raw), and mines a proof of work when asked. Poll it every frame:
# WebSocketPeer has no thread of its own.
extends RefCounted

const Bytes := preload("res://addons/atyha/crypto/bytes.gd")
const Secp := preload("res://addons/atyha/crypto/secp256k1.gd")
const Protocol := preload("res://addons/atyha/protocol.gd")
const Jobs := preload("res://addons/atyha/jobs.gd")

const DEFAULT_RELAYS := [
	"wss://nos.lol",
	"wss://relay.primal.net",
	"wss://relay.nostr.net",
	"wss://relay.snort.social",
	"wss://nostr.mom",
	"wss://nostr.overmind.lol",
	"wss://bucket.coracle.social",
]
const SKEW_S := 60

## the first relay confirmed the subscription
signal ready
## a valid protocol message (a Dictionary, spec section 6)
signal message(m: Dictionary)
## directory bus: an event's content, its id checked and its signature verified; info {id, pubkey, created_at, pow}
signal raw(content: String, info: Dictionary)
signal log_line(text: String)

var topic: String
var dir := false
var _finishing := false
var _gen := 0  # cancel_pending() bumps it: publishes of an older generation are dropped
var _finish_deadline := 0
var _sk: PackedByteArray
var _pubkey := ""
var _sub := Bytes.hex(Bytes.random(8))
var _relays: Array = []  # Relay
var _seen := {}
var _seen_order: Array = []
var _ready := false
var _closed := false
var _jobs := Jobs.new()
var _key := {"pk": ""}  # written by the first job, on a worker; read by the later ones


class Relay extends RefCounted:
	var url: String
	var ws: WebSocketPeer
	var attempt := 0
	var retry_at := 0  # ms; 0: connected or connecting
	var retired := false
	var subscribed := false
	var wait := 2000


func _init(topic_: String, relays: Array = [], dir_: bool = false) -> void:
	topic = topic_
	dir = dir_
	_sk = Secp.new_secret()
	var sk := _sk
	var key := _key
	_jobs.add(func():
		key["pk"] = Bytes.hex(Secp.pubkey(sk))
		return key["pk"],
		func(pk): _pubkey = pk)
	for url in (relays if not relays.is_empty() else DEFAULT_RELAYS):
		var r := Relay.new()
		r.url = url
		_relays.append(r)
		_connect(r)


func _log(t: String) -> void:
	log_line.emit(t)


func _connect(r: Relay) -> void:
	r.ws = WebSocketPeer.new()
	r.ws.inbound_buffer_size = 1 << 20
	r.subscribed = false
	r.retry_at = 0
	if r.ws.connect_to_url(r.url) != OK:
		_schedule(r)


func _schedule(r: Relay) -> void:
	r.retry_at = Time.get_ticks_msec() + r.wait
	r.attempt += 1
	r.wait = min(30000, 2000 * (1 << min(r.attempt, 4)))


func poll() -> void:
	if _closed:
		return
	_jobs.poll()
	var now := Time.get_ticks_msec()
	for r: Relay in _relays:
		if r.retired:
			continue
		if r.retry_at > 0:
			if now >= r.retry_at:
				_connect(r)
			continue
		r.ws.poll()
		var state := r.ws.get_ready_state()
		if state == WebSocketPeer.STATE_OPEN:
			if not r.subscribed:
				r.subscribed = true
				r.attempt = 0
				r.wait = 2000
				var since := int(Time.get_unix_time_from_system()) - SKEW_S
				r.ws.send_text(JSON.stringify(["REQ", _sub, {"kinds": [Protocol.KIND], "#x": [topic], "since": since}]))
			while r.ws.get_available_packet_count() > 0:
				_on_text(r, r.ws.get_packet().get_string_from_utf8())
		elif state == WebSocketPeer.STATE_CLOSED:
			_log("%s: closed" % r.url)
			if not r.retired:
				_schedule(r)


func _on_text(r: Relay, text: String) -> void:
	var m = JSON.parse_string(text)
	if not m is Array or m.is_empty():
		return
	var kind = m[0]
	if kind == "EOSE" and m.size() > 1 and m[1] == _sub:
		_log("%s: subscribed" % r.url)
		if not _ready:
			_ready = true
			ready.emit()
	elif kind == "EVENT" and m.size() > 2 and m[1] == _sub and m[2] is Dictionary:
		_on_event(m[2])
	elif kind == "OK" and m.size() > 3 and m[2] == false:
		var why := str(m[3])
		_log("%s: refused: %s" % [r.url, why])
		_refusal(r, why)
	elif kind == "CLOSED" and m.size() > 1 and m[1] == _sub:
		var why := str(m[2]) if m.size() > 2 else ""
		_log("%s: subscription closed: %s" % [r.url, why])
		if not _refusal(r, why):
			r.ws.close()


# a refusal with a machine-readable prefix closes the relay (for good, or for 60 s)
func _refusal(r: Relay, why: String) -> bool:
	for p in ["blocked:", "restricted:", "auth-required:", "pow:"]:
		if why.begins_with(p):
			r.retired = true
			r.ws.close()
			return true
	if why.begins_with("rate-limited:"):
		r.ws.close()
		r.retry_at = Time.get_ticks_msec() + 60000
		return true
	return false


func _on_event(ev: Dictionary) -> void:
	var id = ev.get("id")
	if not id is String or _seen.has(id):
		return
	_seen[id] = true
	_seen_order.append(id)
	if _seen_order.size() > 2048:
		for old in _seen_order.slice(0, 1024):
			_seen.erase(old)
		_seen_order = _seen_order.slice(1024)
	if dir:
		_on_dir_event(ev)
		return
	if int(ev.get("kind", 0)) != Protocol.KIND or not ev.get("content") is String:
		return
	var tagged := false
	for t in ev.get("tags", []):
		if t is Array and t.size() > 1 and t[0] == "x" and t[1] == topic:
			tagged = true
	if not tagged:
		return
	var at = ev.get("created_at")
	if not (at is float or at is int) or abs(float(at) - Time.get_unix_time_from_system()) > SKEW_S:
		return
	if ev.get("pubkey") == _pubkey:
		return  # our own, echoed back
	var msg = Protocol.parse_message(ev["content"])
	if msg != null:
		message.emit(msg)


static func _hex64(v) -> bool:
	if not v is String or v.length() != 64:
		return false
	for ch in v:
		if "0123456789abcdef".find(ch) < 0:
			return false
	return true


# a directory event: its fields, its id, its proof; then its signature on a worker
func _on_dir_event(ev: Dictionary) -> void:
	if not _hex64(ev.get("id")) or not _hex64(ev.get("pubkey")) or not ev.get("content") is String:
		return
	var at = ev.get("created_at")
	var kind = ev.get("kind")
	if not (at is float or at is int) or float(at) != floorf(float(at)):
		return
	if not (kind is float or kind is int) or int(kind) != Protocol.KIND:
		return
	var tags = ev.get("tags")
	if not tags is Array:
		return
	var tagged := false
	for t in tags:
		if not t is Array:
			return
		for x in t:
			if not x is String:
				return
		if t.size() > 1 and t[0] == "x" and t[1] == topic:
			tagged = true
	if not tagged or ev["pubkey"] == _pubkey:
		return
	var id: String = ev["id"]
	if event_id_tags(ev["pubkey"], int(at), tags, ev["content"]) != id:
		return
	var sig = ev.get("sig")
	if not sig is String or sig.length() != 128:
		return
	var info := {"id": id, "pubkey": ev["pubkey"], "created_at": int(at), "pow": leading_zero_bits(id)}
	var content: String = ev["content"]
	var pk := Bytes.unhex(info["pubkey"])
	var msg := Bytes.unhex(id)
	var sigb := Bytes.unhex(sig)
	_jobs.add(func(): return Secp.verify(pk, msg, sigb), func(ok):
		if ok and not _closed:
			raw.emit(content, info))


static func tags_json(tags: Array) -> String:
	var parts := PackedStringArray()
	for t in tags:
		var items := PackedStringArray()
		for x in t:
			items.append(json_string(String(x)))
		parts.append("[" + ",".join(items) + "]")
	return "[" + ",".join(parts) + "]"


static func event_id_tags(pubkey: String, created_at: int, tags: Array, content: String) -> String:
	return event_id(pubkey, created_at, tags_json(tags), content)


static func leading_zero_bits(id_hex: String) -> int:
	var n := 0
	for i in range(0, id_hex.length() - 1, 2):
		var b := id_hex.substr(i, 2).hex_to_int()
		if b == 0:
			n += 8
			continue
		var k := 7
		while k >= 0 and (b >> k) & 1 == 0:
			n += 1
			k -= 1
		return n
	return n


## NIP-13: the first counter in [start, start + count) whose event id has bits leading zero bits:
## [counter, id], or null. The nonce tag ["nonce", counter, bits] follows the x tag.
static func mine_range(pubkey: String, created_at: int, topic_: String, content: String, bits: int, start: int, count: int) -> Variant:
	var head := "[0,%s,%d,%d,[[%s,%s],[%s,\"" % [json_string(pubkey), created_at, Protocol.KIND, json_string("x"), json_string(topic_), json_string("nonce")]
	var tail := "\",\"%d\"]],%s]" % [bits, json_string(content)]
	var h := HashingContext.new()
	var full := bits >> 3
	var rest := bits & 7
	for counter in range(start, start + count):
		h.start(HashingContext.HASH_SHA256)
		h.update((head + str(counter) + tail).to_utf8_buffer())
		var d := h.finish()
		var ok := true
		for i in full:
			if d[i] != 0:
				ok = false
				break
		if ok and rest > 0 and (d[full] >> (8 - rest)) != 0:
			ok = false
		if ok:
			return [counter, Bytes.hex(d)]
	return null


## NIP-01 serialization of a string (as JSON.stringify writes it)
static func json_string(s: String) -> String:
	var out := "\""
	for ch in s:
		var c := ch.unicode_at(0)
		match ch:
			"\"":
				out += "\\\""
			"\\":
				out += "\\\\"
			"\n":
				out += "\\n"
			"\r":
				out += "\\r"
			"\t":
				out += "\\t"
			_:
				if c == 8:
					out += "\\b"
				elif c == 12:
					out += "\\f"
				elif c < 0x20:
					out += "\\u%04x" % c
				else:
					out += ch
	return out + "\""


static func event_id(pubkey: String, created_at: int, tags_json: String, content: String) -> String:
	var ser := "[0,%s,%d,%d,%s,%s]" % [json_string(pubkey), created_at, Protocol.KIND, tags_json, json_string(content)]
	return Bytes.hex(Bytes.sha256(ser.to_utf8_buffer()))


## sends a protocol message (a Dictionary) as a new signed event to every connected relay
func publish(msg: Dictionary) -> void:
	if _closed:
		return
	var content := JSON.stringify(msg, "", false)
	var created := int(Time.get_unix_time_from_system())
	var sk := _sk
	var aux := Bytes.random(32)
	var tp := topic
	var key := _key
	# the signature runs on a worker, after the pubkey job (the queue is FIFO)
	_jobs.add(func():
		var pk := String(key["pk"])
		var tags := "[[%s,%s]]" % [json_string("x"), json_string(tp)]
		var id := event_id(pk, created, tags, content)
		var sig := Bytes.hex(Secp.sign(sk, Bytes.unhex(id), aux))
		return {"id": id, "pubkey": pk, "created_at": created, "kind": Protocol.KIND, "tags": [["x", tp]], "content": content, "sig": sig},
		func(ev):
			_send(JSON.stringify(["EVENT", ev], "", false)))


## sends raw text as an event (directory bus): with pow > 0 it is mined first (NIP-13, in slices on the
## worker queue, so the frame is not blocked even without threads); sent() is called once it went out
func publish_raw(content: String, pow: int = 0, sent: Callable = Callable()) -> void:
	if _closed:
		return
	var created := int(Time.get_unix_time_from_system())
	var key := _key
	var tp := topic
	var sk := _sk
	var gen := _gen
	var finish := func(tags: Array, id_hint: String):
		if gen != _gen:
			return
		var aux := Bytes.random(32)
		_jobs.add(func():
			var pk := String(key["pk"])
			var id := id_hint if id_hint != "" else event_id_tags(pk, created, tags, content)
			return {"id": id, "pubkey": pk, "created_at": created, "kind": Protocol.KIND, "tags": tags, "content": content,
				"sig": Bytes.hex(Secp.sign(sk, Bytes.unhex(id), aux))},
			func(ev):
				if gen != _gen:
					return
				_send(JSON.stringify(["EVENT", ev], "", false))
				if sent.is_valid():
					sent.call())
	if pow <= 0:
		finish.call([["x", tp]], "")
		return
	_mine_from(0, created, content, pow, finish, gen)


## drops every publish_raw that has not gone out yet (a room being mined when the room closes)
func cancel_pending() -> void:
	_gen += 1


const MINE_SLICE := 4096


func _mine_from(start: int, created: int, content: String, pow: int, finish: Callable, gen: int) -> void:
	var key := _key
	var tp := topic
	_jobs.add(func(): return mine_range(String(key["pk"]), created, tp, content, pow, start, MINE_SLICE), func(r):
		if _closed or gen != _gen:
			return
		if r == null:
			_mine_from(start + MINE_SLICE, created, content, pow, finish, gen)
		else:
			finish.call([["x", tp], ["nonce", str(r[0]), str(pow)]], r[1]))


## closes once every queued publish went out (or after timeout_ms), polling itself from the scene tree:
## the room's gone is sent after the host closed
func close_when_done(timeout_ms: int = 15000) -> void:
	if _closed or _finishing:
		return
	_finishing = true
	_finish_deadline = Time.get_ticks_msec() + timeout_ms
	var tree := Engine.get_main_loop() as SceneTree
	if tree == null:
		close()
		return
	var self_ref := self
	var step := func(): self_ref._finish_step()
	tree.process_frame.connect(step)
	_finish_callable = step


var _finish_callable: Callable


func _finish_step() -> void:
	poll()
	if not _jobs.busy() or Time.get_ticks_msec() > _finish_deadline:
		var tree := Engine.get_main_loop() as SceneTree
		if tree and _finish_callable.is_valid() and tree.process_frame.is_connected(_finish_callable):
			tree.process_frame.disconnect(_finish_callable)
		_finish_callable = Callable()
		close()


func _send(text: String) -> void:
	if _closed:
		return
	for r: Relay in _relays:
		if r.retry_at == 0 and not r.retired and r.ws.get_ready_state() == WebSocketPeer.STATE_OPEN:
			r.ws.send_text(text)


func is_closed() -> bool:
	return _closed


func close() -> void:
	if _closed:
		return
	_closed = true
	_jobs.clear()
	for r: Relay in _relays:
		if r.ws and r.ws.get_ready_state() == WebSocketPeer.STATE_OPEN:
			r.ws.send_text(JSON.stringify(["CLOSE", _sub]))
			r.ws.close()
