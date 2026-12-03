# godot --headless --path gdscript -s tests/test_cpace.gd
extends SceneTree

const Bytes := preload("res://addons/atyha/crypto/bytes.gd")
const R255 := preload("res://addons/atyha/crypto/ristretto255.gd")
const P := preload("res://addons/atyha/protocol.gd")

var fails := 0


func check(name: String, got, want) -> void:
	if str(got) == str(want):
		print("ok   ", name)
	else:
		fails += 1
		print("FAIL ", name, "\n  got  ", got, "\n  want ", want)


func _init() -> void:
	var v: Dictionary = JSON.parse_string(FileAccess.get_file_as_string("res://../vectors/atyha-v1.json"))
	for c in v["parse"]:
		check("parse '%s'" % c["text"], P.parse_code(c["text"]), c["canonical"] if c["canonical"] != null else "")
	for c in v["cases"]:
		var tag := "case %s " % c["password"]
		var sid := Bytes.unhex(c["sid"])
		var prs := P.prs(c["code"], c["password"])
		var ci := P.ci(c["app"])
		check(tag + "prs", Bytes.hex(prs), c["prs"])
		check(tag + "ci", Bytes.hex(ci), c["ci"])
		check(tag + "generator_string", Bytes.hex(P.generator_string(prs, ci, sid)), c["generator_string"])
		var t0 := Time.get_ticks_msec()
		check(tag + "g", Bytes.hex(R255.encode(P.generator(prs, ci, sid))), c["g"])
		var A := P.share(prs, ci, sid, Bytes.unhex(c["ya"]))
		check(tag + "Ya", Bytes.hex(A[1]), c["Ya"])
		var B := P.share(prs, ci, sid, Bytes.unhex(c["yb"]))
		check(tag + "Yb", Bytes.hex(B[1]), c["Yb"])
		var K = P.scalar_mult_vfy(B[0], A[1])
		check(tag + "K (host)", Bytes.hex(K), c["K"])
		var K2 = P.scalar_mult_vfy(A[0], B[1])
		check(tag + "K (joiner)", Bytes.hex(K2), c["K"])
		check(tag + "ISK", Bytes.hex(P.isk(sid, K, A[1], B[1])), c["ISK"])
		print("  (case took %d ms)" % (Time.get_ticks_msec() - t0))
	# decode refuses: a non-canonical encoding, a negative one, the RFC 9496 bad encodings
	var bad := Bytes.unhex("00ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f")
	check("decode non-canonical", R255.decode(bad), null)
	check("decode negative", R255.decode(Bytes.unhex("0100000000000000000000000000000000000000000000000000000000000000")), null)
	check("vfy identity", P.scalar_mult_vfy(Bytes.unhex(v["cases"][0]["ya"]), R255.gf_zero_bytes()), null)
	# RFC 9496 A.1: multiples of the generator (B = the standard base point's encoding)
	var Bp = R255.decode(Bytes.unhex("e2f2ae0a6abc4e71a884a961c500515f58e30b6aa582dd8db6a65945e08d2d76"))
	var two := PackedByteArray(); two.resize(32); two[0] = 2
	check("rfc9496 2B", Bytes.hex(R255.encode(R255.scalar_mult(Bp, two))), "6a493210f7499cd17fecb510ae0cea23a110e8d5b901f8acadd3095c73a3b919")
	print("FAILURES: %d" % fails)
	quit(1 if fails else 0)
