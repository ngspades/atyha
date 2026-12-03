# godot --headless --path gdscript -s tests/test_schnorr.gd
extends SceneTree

const Bytes := preload("res://addons/atyha/crypto/bytes.gd")
const Secp := preload("res://addons/atyha/crypto/secp256k1.gd")

var fails := 0


func _init() -> void:
	var lines := FileAccess.get_file_as_string("res://tests/bip340.txt").split("\n")
	for line in lines.slice(1):
		var f := line.split(",")
		if f.size() < 6 or f[1] == "":
			continue
		var t0 := Time.get_ticks_msec()
		var sk := Bytes.unhex(f[1].to_lower())
		var pk := Bytes.hex(Secp.pubkey(sk)).to_upper()
		var sig := Bytes.hex(Secp.sign(sk, Bytes.unhex(f[4].to_lower()), Bytes.unhex(f[3].to_lower()))).to_upper()
		var ok := pk == f[2] and sig == f[5]
		if not ok:
			fails += 1
		print("%s vector %s (%d ms)" % ["ok  " if ok else "FAIL", f[0], Time.get_ticks_msec() - t0])
		if not ok:
			print("  pk  ", pk, "\n  want ", f[2], "\n  sig ", sig, "\n  want ", f[5])
	print("FAILURES: %d" % fails)
	quit(1 if fails else 0)
