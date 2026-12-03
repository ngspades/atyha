# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# ChaCha20-Poly1305 AEAD (RFC 8439). Poly1305 uses five 26-bit limbs
# (poly1305-donna), whose products fit in GDScript's 64-bit ints.
extends RefCounted

const M32 := 0xffffffff
const M26 := 0x3ffffff


static func _le32(b: PackedByteArray, i: int) -> int:
	return b[i] | (b[i + 1] << 8) | (b[i + 2] << 16) | (b[i + 3] << 24)


static func _rotl(x: int, n: int) -> int:
	return ((x << n) | (x >> (32 - n))) & M32


static func _block(key: PackedByteArray, counter: int, nonce: PackedByteArray) -> PackedByteArray:
	var s := PackedInt64Array([0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,
		_le32(key, 0), _le32(key, 4), _le32(key, 8), _le32(key, 12),
		_le32(key, 16), _le32(key, 20), _le32(key, 24), _le32(key, 28),
		counter & M32, _le32(nonce, 0), _le32(nonce, 4), _le32(nonce, 8)])
	var x := s.duplicate()
	for _i in 10:
		for q in [[0, 4, 8, 12], [1, 5, 9, 13], [2, 6, 10, 14], [3, 7, 11, 15],
				[0, 5, 10, 15], [1, 6, 11, 12], [2, 7, 8, 13], [3, 4, 9, 14]]:
			var a: int = q[0]
			var b: int = q[1]
			var c: int = q[2]
			var d: int = q[3]
			x[a] = (x[a] + x[b]) & M32
			x[d] = _rotl(x[d] ^ x[a], 16)
			x[c] = (x[c] + x[d]) & M32
			x[b] = _rotl(x[b] ^ x[c], 12)
			x[a] = (x[a] + x[b]) & M32
			x[d] = _rotl(x[d] ^ x[a], 8)
			x[c] = (x[c] + x[d]) & M32
			x[b] = _rotl(x[b] ^ x[c], 7)
	var out := PackedByteArray()
	out.resize(64)
	for i in 16:
		var v := (x[i] + s[i]) & M32
		out[i * 4] = v & 0xff
		out[i * 4 + 1] = (v >> 8) & 0xff
		out[i * 4 + 2] = (v >> 16) & 0xff
		out[i * 4 + 3] = (v >> 24) & 0xff
	return out


static func chacha20(key: PackedByteArray, counter: int, nonce: PackedByteArray, data: PackedByteArray) -> PackedByteArray:
	var out := data.duplicate()
	var i := 0
	while i < data.size():
		var ks := _block(key, counter, nonce)
		counter += 1
		for j in min(64, data.size() - i):
			out[i + j] = data[i + j] ^ ks[j]
		i += 64
	return out


static func poly1305(key: PackedByteArray, msg: PackedByteArray) -> PackedByteArray:
	var t0 := _le32(key, 0)
	var t1 := _le32(key, 4)
	var t2 := _le32(key, 8)
	var t3 := _le32(key, 12)
	var r0 := t0 & 0x3ffffff
	var r1 := ((t0 >> 26) | (t1 << 6)) & 0x3ffff03
	var r2 := ((t1 >> 20) | (t2 << 12)) & 0x3ffc0ff
	var r3 := ((t2 >> 14) | (t3 << 18)) & 0x3f03fff
	var r4 := (t3 >> 8) & 0x00fffff
	var s1 := r1 * 5
	var s2 := r2 * 5
	var s3 := r3 * 5
	var s4 := r4 * 5
	var h0 := 0
	var h1 := 0
	var h2 := 0
	var h3 := 0
	var h4 := 0
	var off := 0
	var n := msg.size()
	var blk := PackedByteArray()
	blk.resize(16)
	while off < n:
		var hibit := 1 << 24
		var take: int = min(16, n - off)
		blk.fill(0)
		for j in take:
			blk[j] = msg[off + j]
		if take < 16:
			blk[take] = 1
			hibit = 0
		var m0 := _le32(blk, 0)
		var m1 := _le32(blk, 4)
		var m2 := _le32(blk, 8)
		var m3 := _le32(blk, 12)
		h0 += m0 & M26
		h1 += ((m0 >> 26) | (m1 << 6)) & M26
		h2 += ((m1 >> 20) | (m2 << 12)) & M26
		h3 += ((m2 >> 14) | (m3 << 18)) & M26
		h4 += (m3 >> 8) | hibit
		var d0 := h0 * r0 + h1 * s4 + h2 * s3 + h3 * s2 + h4 * s1
		var d1 := h0 * r1 + h1 * r0 + h2 * s4 + h3 * s3 + h4 * s2
		var d2 := h0 * r2 + h1 * r1 + h2 * r0 + h3 * s4 + h4 * s3
		var d3 := h0 * r3 + h1 * r2 + h2 * r1 + h3 * r0 + h4 * s4
		var d4 := h0 * r4 + h1 * r3 + h2 * r2 + h3 * r1 + h4 * r0
		var c := d0 >> 26
		h0 = d0 & M26
		d1 += c
		c = d1 >> 26
		h1 = d1 & M26
		d2 += c
		c = d2 >> 26
		h2 = d2 & M26
		d3 += c
		c = d3 >> 26
		h3 = d3 & M26
		d4 += c
		c = d4 >> 26
		h4 = d4 & M26
		h0 += c * 5
		c = h0 >> 26
		h0 &= M26
		h1 += c
		off += 16
	# full carry
	var c := h1 >> 26
	h1 &= M26
	h2 += c
	c = h2 >> 26
	h2 &= M26
	h3 += c
	c = h3 >> 26
	h3 &= M26
	h4 += c
	c = h4 >> 26
	h4 &= M26
	h0 += c * 5
	c = h0 >> 26
	h0 &= M26
	h1 += c
	# h - p, kept when it does not borrow
	var g0 := h0 + 5
	c = g0 >> 26
	g0 &= M26
	var g1 := h1 + c
	c = g1 >> 26
	g1 &= M26
	var g2 := h2 + c
	c = g2 >> 26
	g2 &= M26
	var g3 := h3 + c
	c = g3 >> 26
	g3 &= M26
	var g4 := h4 + c - (1 << 26)
	if g4 >= 0:
		h0 = g0
		h1 = g1
		h2 = g2
		h3 = g3
		h4 = g4
	var w0 := (h0 | (h1 << 26)) & M32
	var w1 := ((h1 >> 6) | (h2 << 20)) & M32
	var w2 := ((h2 >> 12) | (h3 << 14)) & M32
	var w3 := ((h3 >> 18) | (h4 << 8)) & M32
	var f := w0 + _le32(key, 16)
	w0 = f & M32
	f = w1 + _le32(key, 20) + (f >> 32)
	w1 = f & M32
	f = w2 + _le32(key, 24) + (f >> 32)
	w2 = f & M32
	f = w3 + _le32(key, 28) + (f >> 32)
	w3 = f & M32
	var out := PackedByteArray()
	for w in [w0, w1, w2, w3]:
		for k in 4:
			out.append((w >> (8 * k)) & 0xff)
	return out


static func _mac_data(aad: PackedByteArray, ct: PackedByteArray) -> PackedByteArray:
	var m := aad.duplicate()
	while m.size() % 16 != 0:
		m.append(0)
	m.append_array(ct)
	while m.size() % 16 != 0:
		m.append(0)
	for len_ in [aad.size(), ct.size()]:
		for k in 8:
			m.append((len_ >> (8 * k)) & 0xff)
	return m


## ciphertext || 16-byte tag
static func seal(key: PackedByteArray, nonce: PackedByteArray, aad: PackedByteArray, plaintext: PackedByteArray) -> PackedByteArray:
	var otk := _block(key, 0, nonce).slice(0, 32)
	var ct := chacha20(key, 1, nonce, plaintext)
	var out := ct.duplicate()
	out.append_array(poly1305(otk, _mac_data(aad, ct)))
	return out


## the plaintext, or null when the tag does not verify
static func open(key: PackedByteArray, nonce: PackedByteArray, aad: PackedByteArray, sealed: PackedByteArray) -> Variant:
	if sealed.size() < 16:
		return null
	var ct := sealed.slice(0, sealed.size() - 16)
	var tag := sealed.slice(sealed.size() - 16)
	var otk := _block(key, 0, nonce).slice(0, 32)
	var want := poly1305(otk, _mac_data(aad, ct))
	var d := 0
	for i in 16:
		d |= want[i] ^ tag[i]
	if d != 0:
		return null
	return chacha20(key, 1, nonce, ct)
