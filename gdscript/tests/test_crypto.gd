# godot --headless --path gdscript -s tests/test_crypto.gd
extends SceneTree

const Bytes := preload("res://addons/atyha/crypto/bytes.gd")
const Sha512 := preload("res://addons/atyha/crypto/sha512.gd")
const Aead := preload("res://addons/atyha/crypto/chacha20poly1305.gd")

var fails := 0


func check(name: String, got, want) -> void:
	if str(got) == str(want):
		print("ok   ", name)
	else:
		fails += 1
		print("FAIL ", name, "\n  got  ", got, "\n  want ", want)


func _init() -> void:
	var v: Dictionary = JSON.parse_string(FileAccess.get_file_as_string("res://../vectors/atyha-v1.json"))
	# SHA-512 against FIPS values ("abc", "", a 200-byte message: checked by python hashlib in the runner)
	check("sha512 abc", Bytes.hex(Sha512.hash("abc".to_utf8_buffer())), "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f")
	check("sha512 empty", Bytes.hex(Sha512.hash(PackedByteArray())), "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e")
	for arg in OS.get_cmdline_user_args():
		if arg.begins_with("sha512:"):
			var parts := arg.split(":")
			check("sha512 len %s" % parts[1], Bytes.hex(Sha512.hash("a".repeat(int(parts[1])).to_utf8_buffer())), parts[2])
	# lv_cat
	check("lv_cat", Bytes.hex(Bytes.lv_cat(v["lv_cat"]["args"])), v["lv_cat"]["hex"])
	# RFC 8439 2.5.2 Poly1305
	var pk := Bytes.unhex("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b")
	check("poly1305 rfc", Bytes.hex(Aead.poly1305(pk, "Cryptographic Forum Research Group".to_utf8_buffer())), "a8061dc1305136c6c22b8baf0c0127a9")
	# RFC 8439 2.8.2 AEAD
	var key := Bytes.unhex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f")
	var nonce := Bytes.unhex("070000004041424344454647")
	var aad := Bytes.unhex("50515253c0c1c2c3c4c5c6c7")
	var pt := "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.".to_utf8_buffer()
	var sealed := Aead.seal(key, nonce, aad, pt)
	check("aead rfc tag", Bytes.hex(sealed.slice(sealed.size() - 16)), "1ae10b594f09e26a7e902ecbd0600691")
	check("aead rfc open", Aead.open(key, nonce, aad, sealed).get_string_from_utf8(), pt.get_string_from_utf8())
	sealed[0] ^= 1
	check("aead tamper", Aead.open(key, nonce, aad, sealed), null)
	# b64u
	check("b64u sid", Bytes.b64u(Bytes.unhex(v["cases"][0]["sid"])), v["cases"][0]["sid_b64u"])
	check("unb64u sid", Bytes.hex(Bytes.unb64u(v["cases"][0]["sid_b64u"])), v["cases"][0]["sid"])
	check("unb64u padding", Bytes.unb64u("AA=="), null)
	# topic, prs, ci, keys, sealing of every case
	for c in v["cases"]:
		var tag := "case %s/%s" % [c["code"], c["password"]]
		check(tag + " topic", Bytes.hex(Bytes.sha256(Bytes.lv_cat(["atyha/1 topic", c["app"], c["code"]]))), c["topic"])
		var isk := Bytes.unhex(c["ISK"])
		var sid := Bytes.unhex(c["sid"])
		check(tag + " k_hj", Bytes.hex(Bytes.hkdf(isk, sid, "atyha/1 host to joiner".to_utf8_buffer(), 32)), c["k_hj"])
		check(tag + " k_jh", Bytes.hex(Bytes.hkdf(isk, sid, "atyha/1 joiner to host".to_utf8_buffer(), 32)), c["k_jh"])
		for s in c["sealed"]:
			var n := PackedByteArray()
			n.resize(12)
			n[11] = int(s["n"])
			var ad := Bytes.lv_cat(["atyha/1", s["t"], sid])
			var out := Aead.seal(Bytes.unhex(c[s["key"]]), n, ad, String(s["plaintext"]).to_utf8_buffer())
			check(tag + " seal " + s["t"], Bytes.b64u(out), s["c_b64u"])
	print("FAILURES: %d" % fails)
	quit(1 if fails else 0)
