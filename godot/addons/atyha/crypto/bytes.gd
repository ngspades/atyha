# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# Byte helpers: hex, base64url without padding, lv_cat (draft-irtf-cfrg-cpace
# A.1), concatenation, random bytes, HKDF-SHA-256 (RFC 5869).
extends RefCounted

const B64U := "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"

static var _crypto := Crypto.new()


static func hex(b: PackedByteArray) -> String:
	return b.hex_encode()


static func unhex(s: String) -> PackedByteArray:
	return s.hex_decode()


static func utf8(s: String) -> PackedByteArray:
	return s.to_utf8_buffer()


static func random(n: int) -> PackedByteArray:
	return _crypto.generate_random_bytes(n)


static func concat(parts: Array) -> PackedByteArray:
	var out := PackedByteArray()
	for p in parts:
		out.append_array(p)
	return out


static func leb128(n: int) -> PackedByteArray:
	var out := PackedByteArray()
	while true:
		var b := n & 0x7f
		n >>= 7
		if n > 0:
			b |= 0x80
		out.append(b)
		if n == 0:
			break
	return out


static func prepend_len(data: PackedByteArray) -> PackedByteArray:
	var out := leb128(data.size())
	out.append_array(data)
	return out


## lv_cat(a, b, ...): each argument preceded by its length in LEB128
static func lv_cat(args: Array) -> PackedByteArray:
	var out := PackedByteArray()
	for a in args:
		out.append_array(prepend_len(a if a is PackedByteArray else utf8(String(a))))
	return out


static func b64u(bytes: PackedByteArray) -> String:
	var s := ""
	var i := 0
	var n := bytes.size()
	while i + 3 <= n:
		var v := bytes[i] << 16 | bytes[i + 1] << 8 | bytes[i + 2]
		s += B64U[v >> 18] + B64U[(v >> 12) & 63] + B64U[(v >> 6) & 63] + B64U[v & 63]
		i += 3
	var rest := n - i
	if rest == 1:
		var v := bytes[i] << 16
		s += B64U[v >> 18] + B64U[(v >> 12) & 63]
	elif rest == 2:
		var v := bytes[i] << 16 | bytes[i + 1] << 8
		s += B64U[v >> 18] + B64U[(v >> 12) & 63] + B64U[(v >> 6) & 63]
	return s


## base64url without padding; null on padding, a bad character or nonzero trailing bits
static func unb64u(s: String) -> Variant:
	if s.length() % 4 == 1:
		return null
	var out := PackedByteArray()
	var acc := 0
	var bits := 0
	for i in s.length():
		var v := B64U.find(s[i])
		if v < 0:
			return null
		acc = (acc << 6) | v
		bits += 6
		if bits >= 8:
			bits -= 8
			out.append((acc >> bits) & 0xff)
			acc &= (1 << bits) - 1
	if acc != 0:
		return null
	return out


static func sha256(data: PackedByteArray) -> PackedByteArray:
	var h := HashingContext.new()
	h.start(HashingContext.HASH_SHA256)
	h.update(data)
	return h.finish()


static func hmac_sha256(key: PackedByteArray, msg: PackedByteArray) -> PackedByteArray:
	return _crypto.hmac_digest(HashingContext.HASH_SHA256, key, msg)


## HKDF-SHA-256 (RFC 5869), L <= 255 * 32
static func hkdf(ikm: PackedByteArray, salt: PackedByteArray, info: PackedByteArray, length: int) -> PackedByteArray:
	if salt.is_empty():
		salt.resize(32)
	var prk := hmac_sha256(salt, ikm)
	var okm := PackedByteArray()
	var t := PackedByteArray()
	var i := 1
	while okm.size() < length:
		var m := t.duplicate()
		m.append_array(info)
		m.append(i)
		t = hmac_sha256(prk, m)
		okm.append_array(t)
		i += 1
	return okm.slice(0, length)


## constant-time comparison of two byte strings of the same length
static func equal(a: PackedByteArray, b: PackedByteArray) -> bool:
	if a.size() != b.size():
		return false
	var d := 0
	for i in a.size():
		d |= a[i] ^ b[i]
	return d == 0
