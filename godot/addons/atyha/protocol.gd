# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# Atyha v1 (spec/atyha-v1.md): room codes (3), topic (4), CPace with
# ristretto255 and SHA-512 (5), keys and sealing (5), messages (6).
extends RefCounted

const Bytes := preload("res://addons/atyha/crypto/bytes.gd")
const Sha512 := preload("res://addons/atyha/crypto/sha512.gd")
const R255 := preload("res://addons/atyha/crypto/ristretto255.gd")
const Aead := preload("res://addons/atyha/crypto/chacha20poly1305.gd")

const LABEL := "atyha/1"
const KIND := 21490
const ALPHABET := "ABCDEFHJKMNPRTUVWXYZ34579"
const CODE_LENGTH := 8
const DSI := "CPaceRistretto255"
const S_IN_BYTES := 128


# ---------------------------------------------------------------- codes

static func generate_code() -> String:
	var out := ""
	while out.length() < CODE_LENGTH:
		for b in Bytes.random(16):
			if b < 250 and out.length() < CODE_LENGTH:
				out += ALPHABET[b % 25]
	return out


## the canonical code of what a person typed, or "" when it is not a code
static func parse_code(text: String) -> String:
	var s := text.strip_edges()
	var re := RegEx.create_from_string("^[A-Za-z][A-Za-z0-9+.-]*://")
	var m := re.search(s)
	if m:
		s = s.substr(m.get_end())
	s = s.replace("-", "").replace(" ", "").replace("\t", "")
	var up := ""
	for ch in s:
		up += ch.to_upper() if (ch >= "a" and ch <= "z") else ch
	if up.length() != CODE_LENGTH:
		return ""
	for ch in up:
		if ALPHABET.find(ch) < 0:
			return ""
	return up


static func display_code(code: String) -> String:
	return code.substr(0, 4) + "-" + code.substr(4) if code.length() == CODE_LENGTH else code


static func check_app(app: String) -> bool:
	var n := app.to_utf8_buffer().size()
	return n >= 1 and n <= 64


static func topic(app: String, code: String) -> String:
	return Bytes.hex(Bytes.sha256(Bytes.lv_cat(["atyha/1 topic", app, code])))


# ---------------------------------------------------------------- CPace

static func prs(code: String, password: String) -> PackedByteArray:
	return Bytes.lv_cat([code, password])


static func ci(app: String) -> PackedByteArray:
	return Bytes.lv_cat([LABEL, app])


static func generator_string(prs_: PackedByteArray, ci_: PackedByteArray, sid: PackedByteArray) -> PackedByteArray:
	var dsi := DSI.to_utf8_buffer()
	var zpad: int = max(0, S_IN_BYTES - 1 - Bytes.prepend_len(prs_).size() - Bytes.prepend_len(dsi).size())
	var zeros := PackedByteArray()
	zeros.resize(zpad)
	return Bytes.lv_cat([dsi, prs_, zeros, ci_, sid])


static func generator(prs_: PackedByteArray, ci_: PackedByteArray, sid: PackedByteArray) -> Array:
	return R255.from_uniform_bytes(Sha512.hash(generator_string(prs_, ci_, sid)))


static func sample_scalar() -> PackedByteArray:
	while true:
		var b := Bytes.random(32)
		b[31] &= 0x0f
		if R255.scalar_ok(b):
			return b
	return PackedByteArray()


## [y, Y]: the secret scalar and the encoded share
static func share(prs_: PackedByteArray, ci_: PackedByteArray, sid: PackedByteArray, y: PackedByteArray = PackedByteArray()) -> Array:
	if y.is_empty():
		y = sample_scalar()
	return [y, R255.encode(R255.scalar_mult(generator(prs_, ci_, sid), y))]


## K, or null when the peer's share does not decode or K is the identity
static func scalar_mult_vfy(y: PackedByteArray, X: PackedByteArray) -> Variant:
	var P = R255.decode(X)
	if P == null or not R255.scalar_ok(y):
		return null
	var K := R255.encode(R255.scalar_mult(P, y))
	if K == R255.gf_zero_bytes():
		return null
	return K


static func isk(sid: PackedByteArray, K: PackedByteArray, Ya: PackedByteArray, Yb: PackedByteArray) -> PackedByteArray:
	var empty := PackedByteArray()
	var m := Bytes.lv_cat([(DSI + "_ISK").to_utf8_buffer(), sid, K])
	m.append_array(Bytes.lv_cat([Ya, empty]))
	m.append_array(Bytes.lv_cat([Yb, empty]))
	return Sha512.hash(m)


## {"hj": k_hj, "jh": k_jh}
static func keys(isk_: PackedByteArray, sid: PackedByteArray) -> Dictionary:
	return {
		"hj": Bytes.hkdf(isk_, sid, "atyha/1 host to joiner".to_utf8_buffer(), 32),
		"jh": Bytes.hkdf(isk_, sid, "atyha/1 joiner to host".to_utf8_buffer(), 32),
	}


# ---------------------------------------------------------------- sealing

static func _nonce(n: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(12)
	out[11] = n
	return out


static func seal_text(key: PackedByteArray, n: int, t: String, sid: PackedByteArray, plaintext: String) -> String:
	return Bytes.b64u(Aead.seal(key, _nonce(n), Bytes.lv_cat([LABEL, t, sid]), plaintext.to_utf8_buffer()))


static func seal(key: PackedByteArray, n: int, t: String, sid: PackedByteArray, payload: Dictionary) -> String:
	return seal_text(key, n, t, sid, JSON.stringify(payload))


## the payload Dictionary, or null when it does not open
static func open(key: PackedByteArray, n: int, t: String, sid: PackedByteArray, c: String) -> Variant:
	var bytes = Bytes.unb64u(c)
	if bytes == null or bytes.size() < 16:
		return null
	var plain = Aead.open(key, _nonce(n), Bytes.lv_cat([LABEL, t, sid]), bytes)
	if plain == null:
		return null
	var parsed = JSON.parse_string(plain.get_string_from_utf8())
	return parsed if parsed is Dictionary else null


# ---------------------------------------------------------------- messages

static func _id16(v) -> bool:
	if not v is String:
		return false
	var b = Bytes.unb64u(v)
	return b != null and b.size() == 16


## a valid message as a Dictionary, or null (section 6: anything else is ignored)
static func parse_message(text: String) -> Variant:
	var m = JSON.parse_string(text)
	if not m is Dictionary:
		return null
	if not (m.get("v") is float or m.get("v") is int) or float(m["v"]) != 1.0:
		return null
	var t = m.get("t")
	if not t in ["hello", "pake", "offer", "answer", "reject"]:
		return null
	if not _id16(m.get("sid")) or not _id16(m.get("from")):
		return null
	if t != "hello" and not _id16(m.get("to")):
		return null
	if t == "hello" or t == "pake":
		var y = m.get("Y")
		var yb = Bytes.unb64u(y) if y is String else null
		if yb == null or yb.size() != 32:
			return null
	if t != "hello":
		var c = m.get("c")
		if not c is String or Bytes.unb64u(c) == null:
			return null
	return m
