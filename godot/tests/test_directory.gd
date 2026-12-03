# godot --headless --path godot -s tests/test_directory.gd
extends SceneTree

const Directory := preload("res://addons/atyha/directory.gd")
const Book := preload("res://addons/atyha/dir_book.gd")
const Nostr := preload("res://addons/atyha/nostr.gd")

var fails := 0


func check(name: String, got, want) -> void:
	if str(got) == str(want):
		print("ok   ", name)
	else:
		fails += 1
		print("FAIL ", name, "\n  got  ", got, "\n  want ", want)


func _init() -> void:
	var d: Dictionary = JSON.parse_string(FileAccess.get_file_as_string("res://../vectors/atyha-v1.json"))["directory"]
	check("dirtopic", Directory.dir_topic(d["app"]), d["dirtopic"])
	check("room text", Directory.room_text("HK4M7TRW", "Sala do Gustavo", 1, 2, false), d["messages"][0])
	check("gone text", Directory.gone_text("HK4M7TRW"), d["messages"][1])
	check("ls text", Directory.ls_text(), d["messages"][2])
	for c in d["parse"]:
		check("parse: " + str(c["note"]), Directory.parse(c["text"]) != null, c["valid"])
	for c in d["listing_valid"]:
		check("listing valid %s" % str(c).left(40), Directory.check_listing(c["name"], int(c["players"]), int(c["max"]), int(c["pow"])), OK)
	for c in d["listing_invalid"]:
		check("listing invalid: " + str(c["note"]), Directory.check_listing(c["name"], int(c["players"]), int(c["max"]), int(c["pow"])), ERR_INVALID_PARAMETER)
	# NIP-01 id and NIP-13 mining
	var pw: Dictionary = d["pow"]
	check("event id", Nostr.event_id_tags(pw["pubkey"], int(pw["created_at"]), pw["tags"], pw["content"]), pw["id"])
	check("leading zero bits", Nostr.leading_zero_bits(pw["id"]), int(pw["bits"]))
	var t0 := Time.get_ticks_msec()
	var mined = Nostr.mine_range(pw["pubkey"], int(pw["created_at"]), d["dirtopic"], pw["content"], int(pw["target"]), 0, 100000)
	check("mined nonce", mined[0] if mined else null, int(pw["nonce"]))
	check("mined id", mined[1] if mined else null, pw["id"])
	print("  (mining %d hashes took %d ms)" % [int(pw["nonce"]) + 1, Time.get_ticks_msec() - t0])
	check("pow_below bits", Nostr.leading_zero_bits(d["pow_below"]["id"]), int(d["pow_below"]["bits"]))
	# the lister's scenarios
	var t_base := 1764547200000
	for sc in d["scenarios"]:
		var book := Book.new()
		book.min_pow = int(sc["min_pow"])
		var events: Array = sc["events"]
		var i := 0
		for chk in sc["checks"]:
			while i < events.size() and int(events[i]["at"]) <= int(chk["at"]):
				var e: Dictionary = events[i]
				var now := t_base + int(e["at"])
				book.receive(e["text"], {"pubkey": e["pubkey"], "pow": int(e["pow"]), "created_at": now / 1000 + int(e["offset"])}, now)
				i += 1
			var rooms := book.rooms(t_base + int(chk["at"]))
			var tag := "%s @%d" % [String(sc["name"]).left(50), int(chk["at"])]
			var codes := rooms.map(func(r): return r["code"])
			if chk.has("count"):
				check(tag + " count", rooms.size(), int(chk["count"]))
			for c in chk.get("has", []):
				check(tag + " has " + c, c in codes, true)
			for c in chk.get("missing", []):
				check(tag + " missing " + c, c in codes, false)
			if chk.has("rooms"):
				var with_name: bool = chk["rooms"].size() > 0 and chk["rooms"][0].has("name")
				var got := []
				for r in rooms:
					var x := {"code": r["code"], "players": r["players"], "max": r["max"], "password": r["password"], "pow": r["pow"]}
					if with_name:
						x["name"] = r["name"]
					got.append(x)
				var want := []
				for r in chk["rooms"]:
					var x := {"code": r["code"], "players": int(r["players"]), "max": int(r["max"]), "password": r["password"], "pow": int(r["pow"])}
					if with_name:
						x["name"] = r["name"]
					want.append(x)
				check(tag, JSON.stringify(got, "", true), JSON.stringify(want, "", true))
	print("FAILURES: %d" % fails)
	quit(1 if fails else 0)
