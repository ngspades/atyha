# godot --headless --path godot -s tests/test_schnorr.gd
extends SceneTree

const Bytes := preload("res://addons/atyha/crypto/bytes.gd")
const Secp := preload("res://addons/atyha/crypto/secp256k1.gd")

var fails := 0


func _init() -> void:
	var lines := FileAccess.get_file_as_string("res://tests/bip340.txt").split("\n")
	for line in lines.slice(1):
		var f := line.split(",")
		if f.size() < 7:
			continue
		var want_ok := f[6] == "TRUE"
		var tv := Time.get_ticks_msec()
		var got_ok := Secp.verify(Bytes.unhex(f[2].to_lower()), Bytes.unhex(f[4].to_lower()), Bytes.unhex(f[5].to_lower()))
		if got_ok != want_ok:
			fails += 1
		print("%s verify %s -> %s (%d ms) %s" % ["ok  " if got_ok == want_ok else "FAIL", f[0], got_ok, Time.get_ticks_msec() - tv, f[7] if f.size() > 7 else ""])
		if f[1] == "":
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
