# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# ristretto255 (RFC 9496) over edwards25519. Field elements mod 2^255 - 19 are
# 16 limbs of 16 bits in a PackedInt64Array, as in TweetNaCl (its car25519,
# M, S, pack25519, inv25519 and pow2523); points are extended coordinates
# [X, Y, Z, T]. Not constant time: GDScript gives no such guarantee.
extends RefCounted

static var D := PackedInt64Array([0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0xa4d, 0x70, 0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203])
static var D2 := PackedInt64Array([0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0xe0, 0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406])
static var SQRT_M1 := PackedInt64Array([0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43, 0xd7a7, 0x3dfb, 0x99, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83])
static var SQRT_AD_MINUS_ONE := PackedInt64Array([0x2e1b, 0x497b, 0xf6a0, 0x7e97, 0x54bd, 0x1b78, 0x8e0c, 0xaf9d, 0xd1fd, 0x31f5, 0xfcc9, 0xf3c, 0x48ac, 0x2b83, 0x31bf, 0x3769])
static var INVSQRT_A_MINUS_D := PackedInt64Array([0x40ea, 0x805d, 0xfdaa, 0x99c8, 0x72be, 0x5a41, 0x1617, 0x9d2f, 0xd840, 0xfe01, 0x7b91, 0x16c2, 0xfca2, 0xcfaf, 0x8905, 0x786c])
static var ONE_MINUS_D_SQ := PackedInt64Array([0xc176, 0x945f, 0x9c1, 0xe27c, 0x350f, 0xcd5e, 0xa138, 0x2c81, 0xdfe4, 0xbe70, 0xabdd, 0x9994, 0xe0d7, 0xb2b3, 0x72a8, 0x290])
static var D_MINUS_ONE_SQ := PackedInt64Array([0x4d20, 0x44ed, 0x5aaa, 0x31ad, 0x1999, 0xb01e, 0x4a2c, 0xd29e, 0x4eeb, 0x529b, 0xd32f, 0x4cdc, 0x2241, 0xf66c, 0xb37a, 0x5968])

## the group order L, little-endian bytes
const L_BYTES := [0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10]


static func gf(v: int = 0) -> PackedInt64Array:
	var o := PackedInt64Array()
	o.resize(16)
	o[0] = v
	return o


static func _car(o: PackedInt64Array) -> void:
	for i in 16:
		o[i] += 1 << 16
		var c := o[i] >> 16
		if i < 15:
			o[i + 1] += c - 1
		else:
			o[0] += 38 * (c - 1)
		o[i] -= c << 16


static func add(a: PackedInt64Array, b: PackedInt64Array) -> PackedInt64Array:
	var o := gf()
	for i in 16:
		o[i] = a[i] + b[i]
	return o


static func sub(a: PackedInt64Array, b: PackedInt64Array) -> PackedInt64Array:
	var o := gf()
	for i in 16:
		o[i] = a[i] - b[i]
	return o


static func mul(a: PackedInt64Array, b: PackedInt64Array) -> PackedInt64Array:
	var t := PackedInt64Array()
	t.resize(31)
	for i in 16:
		var ai := a[i]
		for j in 16:
			t[i + j] += ai * b[j]
	for i in 15:
		t[i] += 38 * t[i + 16]
	var o := t.slice(0, 16)
	_car(o)
	_car(o)
	return o


static func sq(a: PackedInt64Array) -> PackedInt64Array:
	return mul(a, a)


static func neg(a: PackedInt64Array) -> PackedInt64Array:
	return sub(gf(), a)


static func pack(n: PackedInt64Array) -> PackedByteArray:
	var t := n.duplicate()
	_car(t)
	_car(t)
	_car(t)
	var m := gf()
	for _j in 2:
		m[0] = t[0] - 0xffed
		for i in range(1, 15):
			m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1)
			m[i - 1] &= 0xffff
		m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1)
		var b := (m[15] >> 16) & 1
		m[14] &= 0xffff
		if b == 0:
			t = m.duplicate()
	var o := PackedByteArray()
	o.resize(32)
	for i in 16:
		o[2 * i] = t[i] & 0xff
		o[2 * i + 1] = (t[i] >> 8) & 0xff
	return o


static func unpack(n: PackedByteArray) -> PackedInt64Array:
	var o := gf()
	for i in 16:
		o[i] = n[2 * i] + (n[2 * i + 1] << 8)
	o[15] &= 0x7fff
	return o


static func eq(a: PackedInt64Array, b: PackedInt64Array) -> bool:
	return pack(a) == pack(b)


static func is_negative(a: PackedInt64Array) -> bool:
	return (pack(a)[0] & 1) == 1


static func is_zero(a: PackedInt64Array) -> bool:
	return pack(a) == gf_zero_bytes()


static func gf_zero_bytes() -> PackedByteArray:
	var z := PackedByteArray()
	z.resize(32)
	return z


static func ct_abs(a: PackedInt64Array) -> PackedInt64Array:
	return neg(a) if is_negative(a) else a


static func inv(i: PackedInt64Array) -> PackedInt64Array:
	var c := i.duplicate()
	for a in range(253, -1, -1):
		c = sq(c)
		if a != 2 and a != 4:
			c = mul(c, i)
	return c


# x^((p-5)/8)
static func pow2523(i: PackedInt64Array) -> PackedInt64Array:
	var c := i.duplicate()
	for a in range(250, -1, -1):
		c = sq(c)
		if a != 1:
			c = mul(c, i)
	return c


## RFC 9496 SQRT_RATIO_M1: [was_square, r]
static func sqrt_ratio_m1(u: PackedInt64Array, v: PackedInt64Array) -> Array:
	var v3 := mul(sq(v), v)
	var v7 := mul(sq(v3), v)
	var r := mul(mul(u, v3), pow2523(mul(u, v7)))
	var check := mul(v, sq(r))
	var correct := eq(check, u)
	var flipped := eq(check, neg(u))
	var flipped_i := eq(check, mul(neg(u), SQRT_M1))
	if flipped or flipped_i:
		r = mul(SQRT_M1, r)
	return [correct or flipped, ct_abs(r)]


# ---------------------------------------------------------------- points

static func identity() -> Array:
	return [gf(0), gf(1), gf(1), gf(0)]


static func point_add(p: Array, q: Array) -> Array:
	var a := mul(sub(p[1], p[0]), sub(q[1], q[0]))
	var b := mul(add(p[0], p[1]), add(q[0], q[1]))
	var c := mul(mul(p[3], q[3]), D2)
	var d := mul(p[2], q[2])
	d = add(d, d)
	var e := sub(b, a)
	var f := sub(d, c)
	var g := add(d, c)
	var h := add(b, a)
	return [mul(e, f), mul(h, g), mul(g, f), mul(e, h)]


## s * P, s as 32 little-endian bytes
static func scalar_mult(p: Array, s: PackedByteArray) -> Array:
	var r := identity()
	for i in range(255, -1, -1):
		r = point_add(r, r)
		if (s[i >> 3] >> (i & 7)) & 1:
			r = point_add(r, p)
	return r


# ---------------------------------------------------------------- ristretto255

## the canonical 32-byte encoding of a point
static func encode(p: Array) -> PackedByteArray:
	var X: PackedInt64Array = p[0]
	var Y: PackedInt64Array = p[1]
	var Z: PackedInt64Array = p[2]
	var T: PackedInt64Array = p[3]
	var u1 := mul(add(Z, Y), sub(Z, Y))
	var u2 := mul(X, Y)
	var invsqrt: PackedInt64Array = sqrt_ratio_m1(gf(1), mul(u1, sq(u2)))[1]
	var den1 := mul(invsqrt, u1)
	var den2 := mul(invsqrt, u2)
	var z_inv := mul(mul(den1, den2), T)
	var ix0 := mul(X, SQRT_M1)
	var iy0 := mul(Y, SQRT_M1)
	var enchanted := mul(den1, INVSQRT_A_MINUS_D)
	var rotate := is_negative(mul(T, z_inv))
	var x := iy0 if rotate else X
	var y := ix0 if rotate else Y
	var den_inv := enchanted if rotate else den2
	if is_negative(mul(x, z_inv)):
		y = neg(y)
	return pack(ct_abs(mul(den_inv, sub(Z, y))))


## the point of a 32-byte encoding, or null when it is not a valid one
static func decode(b: PackedByteArray) -> Variant:
	if b.size() != 32 or (b[31] & 0x80) != 0:
		return null
	var s := unpack(b)
	if pack(s) != b or is_negative(s):
		return null
	var ss := sq(s)
	var u1 := sub(gf(1), ss)
	var u2 := add(gf(1), ss)
	var u2_sqr := sq(u2)
	var v := sub(neg(mul(D, sq(u1))), u2_sqr)
	var res := sqrt_ratio_m1(gf(1), mul(v, u2_sqr))
	var invsqrt: PackedInt64Array = res[1]
	var den_x := mul(invsqrt, u2)
	var den_y := mul(mul(invsqrt, den_x), v)
	var x := ct_abs(mul(add(s, s), den_x))
	var y := mul(u1, den_y)
	var t := mul(x, y)
	if not res[0] or is_negative(t) or is_zero(y):
		return null
	return [x, y, gf(1), t]


static func _map(b: PackedByteArray) -> Array:
	var bb := b.duplicate()
	bb[31] &= 0x7f
	var t := unpack(bb)
	var one := gf(1)
	var r := mul(SQRT_M1, sq(t))
	var u := mul(add(r, one), ONE_MINUS_D_SQ)
	var v := mul(sub(neg(one), mul(r, D)), add(r, D))
	var res := sqrt_ratio_m1(u, v)
	var was_square: bool = res[0]
	var s: PackedInt64Array = res[1]
	var s_prime := neg(ct_abs(mul(s, t)))
	if not was_square:
		s = s_prime
	var c := neg(one) if was_square else r
	var N := sub(mul(mul(c, sub(r, one)), D_MINUS_ONE_SQ), v)
	var w0 := mul(add(s, s), v)
	var w1 := mul(N, SQRT_AD_MINUS_ONE)
	var w2 := sub(one, sq(s))
	var w3 := add(one, sq(s))
	return [mul(w0, w3), mul(w2, w1), mul(w1, w3), mul(w0, w2)]


## element derivation from 64 uniform bytes (RFC 9496 4.3.4)
static func from_uniform_bytes(b: PackedByteArray) -> Array:
	return point_add(_map(b.slice(0, 32)), _map(b.slice(32, 64)))


## whether s (32 little-endian bytes) is in [1, L)
static func scalar_ok(s: PackedByteArray) -> bool:
	if s.size() != 32:
		return false
	var nonzero := false
	for i in 32:
		if s[i] != 0:
			nonzero = true
	if not nonzero:
		return false
	for i in range(31, -1, -1):
		if s[i] < L_BYTES[i]:
			return true
		if s[i] > L_BYTES[i]:
			return false
	return false
