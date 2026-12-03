# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# The Nostr transport of a room (spec section 8): one topic on several public
# relays at once. Publishes events signed (BIP-340) by a key drawn for this
# bus, and hands over every new protocol message of the topic. Poll it every
# frame: WebSocketPeer has no thread of its own.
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
signal log_line(text: String)

var topic: String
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


func _init(topic_: String, relays: Array = []) -> void:
	topic = topic_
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


func _send(text: String) -> void:
	if _closed:
		return
	for r: Relay in _relays:
		if r.retry_at == 0 and not r.retired and r.ws.get_ready_state() == WebSocketPeer.STATE_OPEN:
			r.ws.send_text(text)


func close() -> void:
	if _closed:
		return
	_closed = true
	_jobs.clear()
	for r: Relay in _relays:
		if r.ws and r.ws.get_ready_state() == WebSocketPeer.STATE_OPEN:
			r.ws.send_text(JSON.stringify(["CLOSE", _sub]))
			r.ws.close()
