# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# The directory of open rooms (spec section 11): its topic, its messages and
# the lister's rules. The book (Book) is pure: the clock comes in, so the rules
# can be checked against the scenarios of vectors/atyha-v1.json.
extends RefCounted

const Bytes := preload("res://addons/atyha/crypto/bytes.gd")
const Protocol := preload("res://addons/atyha/protocol.gd")

const HOST_POW := 18
const LISTER_MIN_POW := 16
const MAX_POW := 40
const ANNOUNCE_MS := 30000
const REPLY_GAP_MS := 10000
const REPLY_JITTER_MS := 2000
const LS_MS := 20000
const LIFETIME_MS := 75000
const SKEW_S := 60
const MAX_ENTRIES := 256
const MAX_PER_PUBKEY := 4


static func dir_topic(app: String) -> String:
	return Bytes.hex(Bytes.sha256(Bytes.lv_cat(["atyha/1 directory", app])))


## at most 32 code points, no control character (U+0000..U+001F, U+007F..U+009F)
static func valid_name(name: String) -> bool:
	if name.length() > 32:
		return false
	for i in name.length():
		var c := name.unicode_at(i)
		if c <= 0x1f or (c >= 0x7f and c <= 0x9f) or (c >= 0xd800 and c <= 0xdfff):
			return false
	return true


## a whole number (JSON numbers arrive as floats)
static func is_int(v) -> bool:
	return (v is int) or (v is float and is_finite(v) and v == floorf(v))


static func _code_ok(v) -> bool:
	return v is String and v.length() == Protocol.CODE_LENGTH and Protocol.parse_code(v) == v


## a directory message ({t, code?, name?, n?, max?, pw?}), or null when it is not a valid one
static func parse(text: String) -> Variant:
	var j := JSON.new()
	if j.parse(text) != OK:
		return null  # Godot's parser also refuses a lone surrogate escape
	var m = j.data
	if not m is Dictionary or not is_int(m.get("v")) or int(m["v"]) != 1:
		return null
	match m.get("t"):
		"ls":
			return {"t": "ls"}
		"gone":
			return {"t": "gone", "code": m["code"]} if _code_ok(m.get("code")) else null
		"room":
			if not _code_ok(m.get("code")) or not m.get("name") is String or not valid_name(m["name"]):
				return null
			if not is_int(m.get("n")) or not is_int(m.get("max")) or not m.get("pw") is bool:
				return null
			var n := int(m["n"])
			var mx := int(m["max"])
			if mx < 1 or mx > 255 or n < 0 or n > mx:
				return null
			return {"t": "room", "code": m["code"], "name": m["name"], "n": n, "max": mx, "pw": m["pw"]}
	return null


static func room_text(code: String, name: String, n: int, mx: int, pw: bool) -> String:
	return JSON.stringify({"v": 1, "t": "room", "code": code, "name": name, "n": n, "max": mx, "pw": pw}, "", false)


static func gone_text(code: String) -> String:
	return JSON.stringify({"v": 1, "t": "gone", "code": code}, "", false)


static func ls_text() -> String:
	return JSON.stringify({"v": 1, "t": "ls"}, "", false)


## OK, or ERR_INVALID_PARAMETER when a listing is out of the ranges of 11.2 and 11.3
static func check_listing(name: String, players: int, mx: int, pow: int) -> Error:
	if not valid_name(name) or mx < 1 or mx > 255 or players < 0 or players > mx or pow < 1 or pow > MAX_POW:
		return ERR_INVALID_PARAMETER
	return OK
