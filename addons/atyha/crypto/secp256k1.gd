# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# secp256k1 and BIP-340 Schnorr signatures, for signing Nostr events (NIP-01).
# Field elements are 16 limbs of 16 bits (PackedInt64Array) reduced with
# 2^256 = 2^32 + 977 (mod p); points are Jacobian [X, Y, Z], null at infinity;
# scalars mod n use a small bignum of 16-bit limbs. Not constant time: the keys
# are drawn per room or per attempt and thrown away.
extends RefCounted

const Bytes := preload("res://addons/atyha/crypto/bytes.gd")

static var P := PackedInt64Array([0xfc2f, 0xffff, 0xfffe, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff])
static var GX := PackedInt64Array([0x1798, 0x16f8, 0x815b, 0x59f2, 0x28d9, 0x2dce, 0xfcdb, 0x29b, 0xb07, 0xce87, 0x6295, 0x55a0, 0xbbac, 0xf9dc, 0x667e, 0x79be])
static var GY := PackedInt64Array([0xd4b8, 0xfb10, 0xd08f, 0x9c47, 0x5419, 0xa685, 0xb448, 0xfd17, 0x8a8, 0xe11, 0xfbfc, 0x5da4, 0xc465, 0x26a3, 0xda77, 0x483a])
static var N := PackedInt64Array([0x4141, 0xd036, 0x5e8c, 0xbfd2, 0xa03b, 0xaf48, 0xdce6, 0xbaae, 0xfffe, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff])
static var NC := PackedInt64Array([0xbebf, 0x2fc9, 0xa173, 0x402d, 0x5fc4, 0x50b7, 0x2319, 0x4551, 0x1])  # 2^256 mod n
const P_PLUS_1_DIV_4 := "3fffffffffffffffffffffffffffffffffffffffffffffffffffffffbfffff0c"
const P_MINUS_2 := "fffffffffffffffffffffffffffffffffffffffffffffffffffffffefffffc2d"


static func fe(v: int = 0) -> PackedInt64Array:
	var o := PackedInt64Array()
	o.resize(16)
	o[0] = v
	return o


# limbs to [0, 2^16), the value below 2^256 (not always below p)
static func _norm(o: PackedInt64Array) -> void:
	while true:
		var c := 0
		for i in 16:
			o[i] += c
			c = o[i] >> 16
			o[i] &= 0xffff
		if c == 0:
			return
		o[0] += 977 * c
		o[2] += c


static func fe_add(a: PackedInt64Array, b: PackedInt64Array) -> PackedInt64Array:
	var o := fe()
	for i in 16:
		o[i] = a[i] + b[i]
	_norm(o)
	return o


static func fe_sub(a: PackedInt64Array, b: PackedInt64Array) -> PackedInt64Array:
	var o := fe()
	for i in 16:
		o[i] = a[i] - b[i]
	_norm(o)
	return o


static func fe_mul(a: PackedInt64Array, b: PackedInt64Array) -> PackedInt64Array:
	var t := PackedInt64Array()
	t.resize(32)
	for i in 16:
		var ai := a[i]
		for j in 16:
			t[i + j] += ai * b[j]
	for k in range(30, 15, -1):
		var v := t[k]
		t[k] = 0
		t[k - 16] += 977 * v
		t[k - 14] += v
	var o := t.slice(0, 16)
	_norm(o)
	return o


static func fe_sq(a: PackedInt64Array) -> PackedInt64Array:
	return fe_mul(a, a)


static func fe_small(a: PackedInt64Array, k: int) -> PackedInt64Array:
	var o := fe()
	for i in 16:
		o[i] = a[i] * k
	_norm(o)
	return o


# the canonical value (below p)
static func _canon(a: PackedInt64Array) -> PackedInt64Array:
	var o := a.duplicate()
	_norm(o)
	var ge := true
	for i in range(15, -1, -1):
		if o[i] != P[i]:
			ge = o[i] > P[i]
			break
	if ge:
		var borrow := 0
		for i in 16:
			var v := o[i] - P[i] - borrow
			borrow = 1 if v < 0 else 0
			o[i] = v & 0xffff
	return o


static func fe_bytes(a: PackedInt64Array) -> PackedByteArray:
	var c := _canon(a)
	var out := PackedByteArray()
	out.resize(32)
	for i in 16:
		out[31 - 2 * i] = c[i] & 0xff
		out[30 - 2 * i] = (c[i] >> 8) & 0xff
	return out


static func fe_from_bytes(b: PackedByteArray) -> PackedInt64Array:
	var o := fe()
	for i in 16:
		o[i] = b[31 - 2 * i] | (b[30 - 2 * i] << 8)
	return o


static func fe_is_zero(a: PackedInt64Array) -> bool:
	var c := _canon(a)
	for i in 16:
		if c[i] != 0:
			return false
	return true


static func fe_is_odd(a: PackedInt64Array) -> bool:
	return (_canon(a)[0] & 1) == 1


static var _p_minus_2_bytes := Bytes.unhex(P_MINUS_2)


static func fe_inv(a: PackedInt64Array) -> PackedInt64Array:
	var r := fe(1)
	for byte in _p_minus_2_bytes:
		for bit in range(7, -1, -1):
			r = fe_sq(r)
			if (byte >> bit) & 1:
				r = fe_mul(r, a)
	return r


# ---------------------------------------------------------------- points (Jacobian, a = 0)

static func _double(p: Variant) -> Variant:
	if p == null:
		return null
	var X: PackedInt64Array = p[0]
	var Y: PackedInt64Array = p[1]
	var Z: PackedInt64Array = p[2]
	if fe_is_zero(Y):
		return null
	var A := fe_sq(X)
	var B := fe_sq(Y)
	var C := fe_sq(B)
	var D := fe_small(fe_sub(fe_sub(fe_sq(fe_add(X, B)), A), C), 2)
	var E := fe_small(A, 3)
	var F := fe_sq(E)
	var X3 := fe_sub(F, fe_small(D, 2))
	var Y3 := fe_sub(fe_mul(E, fe_sub(D, X3)), fe_small(C, 8))
	var Z3 := fe_small(fe_mul(Y, Z), 2)
	return [X3, Y3, Z3]


static func _add(p: Variant, q: Variant) -> Variant:
	if p == null:
		return q
	if q == null:
		return p
	var Z1Z1 := fe_sq(p[2])
	var Z2Z2 := fe_sq(q[2])
	var U1 := fe_mul(p[0], Z2Z2)
	var U2 := fe_mul(q[0], Z1Z1)
	var S1 := fe_mul(fe_mul(p[1], q[2]), Z2Z2)
	var S2 := fe_mul(fe_mul(q[1], p[2]), Z1Z1)
	var H := fe_sub(U2, U1)
	var r := fe_sub(S2, S1)
	if fe_is_zero(H):
		return _double(p) if fe_is_zero(r) else null
	var HH := fe_sq(H)
	var HHH := fe_mul(H, HH)
	var V := fe_mul(U1, HH)
	var X3 := fe_sub(fe_sub(fe_sq(r), HHH), fe_small(V, 2))
	var Y3 := fe_sub(fe_mul(r, fe_sub(V, X3)), fe_mul(S1, HHH))
	var Z3 := fe_mul(fe_mul(p[2], q[2]), H)
	return [X3, Y3, Z3]


# k * P (Jacobian, null at infinity), k as 32 big-endian bytes
static func _mul(p: Array, k: PackedByteArray) -> Variant:
	var r = null
	for byte in k:
		for bit in range(7, -1, -1):
			r = _double(r)
			if (byte >> bit) & 1:
				r = _add(r, p)
	return r


static func _affine(r: Variant) -> Variant:
	if r == null:
		return null
	var zi := fe_inv(r[2])
	var zi2 := fe_sq(zi)
	return [fe_mul(r[0], zi2), fe_mul(r[1], fe_mul(zi2, zi))]


## k * G as affine [x, y] (field elements), k as 32 big-endian bytes
static func mul_g(k: PackedByteArray) -> Variant:
	return _affine(_mul([GX, GY, fe(1)], k))


static var _sqrt_exp_bytes := Bytes.unhex(P_PLUS_1_DIV_4)


static func _fe_pow(a: PackedInt64Array, e: PackedByteArray) -> PackedInt64Array:
	var r := fe(1)
	for byte in e:
		for bit in range(7, -1, -1):
			r = fe_sq(r)
			if (byte >> bit) & 1:
				r = fe_mul(r, a)
	return r


# the point with x and an even y (BIP-340 lift_x), or null
static func _lift_x(xb: PackedByteArray) -> Variant:
	var x := fe_from_bytes(xb)
	if fe_bytes(x) != xb:
		return null  # x >= p
	var c := fe_add(fe_mul(fe_sq(x), x), fe(7))
	var y := _fe_pow(c, _sqrt_exp_bytes)
	if fe_bytes(fe_sq(y)) != fe_bytes(c):
		return null
	if fe_is_odd(y):
		y = fe_sub(fe(0), y)
	return [x, y, fe(1)]


# ---------------------------------------------------------------- scalars mod n (16-bit limb bignums)

static func _bn(b: PackedByteArray) -> PackedInt64Array:
	var o := PackedInt64Array()
	o.resize(b.size() / 2)
	for i in o.size():
		o[i] = b[b.size() - 1 - 2 * i] | (b[b.size() - 2 - 2 * i] << 8)
	return o


static func _bn_bytes(a: PackedInt64Array) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(32)
	for i in 16:
		var v := a[i] if i < a.size() else 0
		out[31 - 2 * i] = v & 0xff
		out[30 - 2 * i] = (v >> 8) & 0xff
	return out


static func _bn_norm(o: PackedInt64Array) -> PackedInt64Array:
	var c := 0
	for i in o.size():
		o[i] += c
		c = o[i] >> 16
		o[i] &= 0xffff
	while c > 0:
		o.append(c & 0xffff)
		c >>= 16
	while o.size() > 1 and o[o.size() - 1] == 0:
		o.resize(o.size() - 1)
	return o


static func _bn_mul(a: PackedInt64Array, b: PackedInt64Array) -> PackedInt64Array:
	var t := PackedInt64Array()
	t.resize(a.size() + b.size())
	for i in a.size():
		for j in b.size():
			t[i + j] += a[i] * b[j]
	return _bn_norm(t)


static func _bn_add(a: PackedInt64Array, b: PackedInt64Array) -> PackedInt64Array:
	var o := PackedInt64Array()
	o.resize(max(a.size(), b.size()) + 1)
	for i in o.size():
		o[i] = (a[i] if i < a.size() else 0) + (b[i] if i < b.size() else 0)
	return _bn_norm(o)


static func _bn_cmp(a: PackedInt64Array, b: PackedInt64Array) -> int:
	var n := max(a.size(), b.size())
	for i in range(n - 1, -1, -1):
		var x := a[i] if i < a.size() else 0
		var y := b[i] if i < b.size() else 0
		if x != y:
			return 1 if x > y else -1
	return 0


## a - b for a >= b
static func _bn_sub(a: PackedInt64Array, b: PackedInt64Array) -> PackedInt64Array:
	var o := a.duplicate()
	var borrow := 0
	for i in o.size():
		var v := o[i] - (b[i] if i < b.size() else 0) - borrow
		borrow = 1 if v < 0 else 0
		o[i] = v & 0xffff
	return _bn_norm(o)


static func _mod_n(x: PackedInt64Array) -> PackedInt64Array:
	x = _bn_norm(x.duplicate())
	while x.size() > 16:
		var lo := x.slice(0, 16)
		var hi := x.slice(16)
		x = _bn_add(lo, _bn_mul(hi, NC))
	while _bn_cmp(x, N) >= 0:
		x = _bn_sub(x, N)
	return x


static func _is_zero_bn(a: PackedInt64Array) -> bool:
	for v in a:
		if v != 0:
			return false
	return true


# ---------------------------------------------------------------- BIP-340

static func tagged_hash(tag: String, msg: PackedByteArray) -> PackedByteArray:
	var th := Bytes.sha256(tag.to_utf8_buffer())
	var m := th.duplicate()
	m.append_array(th)
	m.append_array(msg)
	return Bytes.sha256(m)


## a fresh secret key (32 bytes, in [1, n))
static func new_secret() -> PackedByteArray:
	while true:
		var b := Bytes.random(32)
		var x := _bn(b)
		if not _is_zero_bn(x) and _bn_cmp(x, N) < 0:
			return b
	return PackedByteArray()


## the x-only public key of a secret key
static func pubkey(sk: PackedByteArray) -> PackedByteArray:
	return fe_bytes(mul_g(sk)[0])


## a 64-byte BIP-340 signature of a 32-byte message
static func sign(sk: PackedByteArray, msg: PackedByteArray, aux: PackedByteArray = PackedByteArray()) -> PackedByteArray:
	if aux.is_empty():
		aux = Bytes.random(32)
	var d0 := _bn(sk)
	var P = mul_g(sk)
	var px := fe_bytes(P[0])
	var d := d0 if not fe_is_odd(P[1]) else _bn_sub(N, d0)
	var db := _bn_bytes(d)
	var ah := tagged_hash("BIP0340/aux", aux)
	var t := PackedByteArray()
	t.resize(32)
	for i in 32:
		t[i] = db[i] ^ ah[i]
	var nonce_msg := t.duplicate()
	nonce_msg.append_array(px)
	nonce_msg.append_array(msg)
	var k0 := _mod_n(_bn(tagged_hash("BIP0340/nonce", nonce_msg)))
	var R = mul_g(_bn_bytes(k0))
	var rx := fe_bytes(R[0])
	var k := k0 if not fe_is_odd(R[1]) else _bn_sub(N, k0)
	var ch := rx.duplicate()
	ch.append_array(px)
	ch.append_array(msg)
	var e := _mod_n(_bn(tagged_hash("BIP0340/challenge", ch)))
	var s := _mod_n(_bn_add(k, _bn_mul(e, d)))
	var sig := rx.duplicate()
	sig.append_array(_bn_bytes(s))
	return sig


## whether sig is a valid BIP-340 signature of the 32-byte msg by the x-only pubkey pk
static func verify(pk: PackedByteArray, msg: PackedByteArray, sig: PackedByteArray) -> bool:
	if pk.size() != 32 or sig.size() != 64:
		return false
	var P = _lift_x(pk)
	if P == null:
		return false
	var rb := sig.slice(0, 32)
	var sb := sig.slice(32, 64)
	if fe_bytes(fe_from_bytes(rb)) != rb or _bn_cmp(_bn(sb), N) >= 0:
		return false
	var ch := rb.duplicate()
	ch.append_array(pk)
	ch.append_array(msg)
	var e := _mod_n(_bn(tagged_hash("BIP0340/challenge", ch)))
	var minus_e := _bn_sub(N, e) if not _is_zero_bn(e) else e
	var R = _affine(_add(_mul([GX, GY, fe(1)], sb), _mul(P, _bn_bytes(minus_e))))
	if R == null or fe_is_odd(R[1]):
		return false
	return fe_bytes(R[0]) == rb
