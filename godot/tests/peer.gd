# The echo contract's signalling half, for interop with ts/tools/peer.ts:
#   godot --headless --path godot -s tests/peer.gd -- host [--app A] [--password P]
#   godot --headless --path godot -s tests/peer.gd -- join <code> [--app A] [--password P]
#   host --list <name> [--max N] [--seconds N]: lists the room (players 1 -> 2 after 20 s), closes after N s
#   list [--seconds N]: prints ROOMS <json> whenever the directory changes
# Without WebRTC: the host answers every offer with the SDP "answer-from-godot",
# the joiner sends the offer "offer-from-godot" and prints the answer it got.
extends SceneTree

const Host := preload("res://addons/atyha/host.gd")
const Joiner := preload("res://addons/atyha/joiner.gd")
const Lister := preload("res://addons/atyha/lister.gd")

var host
var joiner
var lister
var stop_ms := 90000
var t0 := Time.get_ticks_msec()


func _init() -> void:
	var args := OS.get_cmdline_user_args()
	var opt := func(flag: String, def: String) -> String:
		var i := args.find(flag)
		return args[i + 1] if i >= 0 and i + 1 < args.size() else def
	var app: String = opt.call("--app", "atyha-example")
	var pw: String = opt.call("--password", "")
	stop_ms = int(float(opt.call("--seconds", "90")) * 1000)
	if args.size() > 0 and args[0] == "list":
		lister = Lister.new()
		if OS.get_environment("ATYHA_LOG") != "":
			lister.log_line.connect(func(t): printerr("atyha: ", t))
		lister.changed.connect(func():
			var rs: Array = lister.rooms().map(func(r): return {"code": r["code"], "name": r["name"], "players": r["players"], "max": r["max"], "password": r["password"], "pow": r["pow"]})
			print("ROOMS ", JSON.stringify(rs, "", false)))
		lister.open(app)
	elif args.size() > 0 and args[0] == "host":
		host = Host.new()
		if OS.get_environment("ATYHA_LOG") != "":
			host.log_line.connect(func(t): printerr("atyha: ", t))
		var list_name: String = opt.call("--list", "")
		var list_max := int(opt.call("--max", "4"))
		host.opened.connect(func():
			print("CODE ", host.get_display_code())
			if list_name != "":
				print("LISTING ", error_string(host.set_listing(list_name, 1, list_max, pw != "")))
				create_timer(20.0).timeout.connect(func(): host.set_listing(list_name, 2, list_max, pw != "")))
		host.offer_received.connect(func(attempt, sdp, meta):
			print("OFFER ", JSON.stringify(meta), " ", sdp.substr(0, 40).replace("\r\n", "|"))
			host.answer(attempt, "answer-from-godot"))
		host.open(app, "", pw, [], {"name": "godot host"})
	elif args.size() > 1 and args[0] == "join":
		joiner = Joiner.new()
		if OS.get_environment("ATYHA_LOG") != "":
			joiner.log_line.connect(func(t): printerr("atyha: ", t))
		joiner.need_offer.connect(func(ice, meta):
			print("PAKE ok, host meta ", JSON.stringify(meta), " after %d ms" % (Time.get_ticks_msec() - t0))
			joiner.set_offer("offer-from-godot"))
		joiner.answered.connect(func(sdp):
			print("ANSWER ", sdp.substr(0, 60).replace("\r\n", "|"), " after %d ms" % (Time.get_ticks_msec() - t0))
			quit(0))
		joiner.failed.connect(func(e, r):
			print("FAILED ", e, " ", r)
			quit(2))
		joiner.join(app, args[1], pw, {"player": "godot joiner"})


var closing := false


func _process(_delta: float) -> bool:
	if host:
		host.poll()
	if joiner:
		joiner.poll()
	if lister:
		lister.poll()
	if Time.get_ticks_msec() - t0 > stop_ms and not closing:
		closing = true
		if host:
			host.close()  # a listed host sends gone after this
		if lister:
			lister.close()
		create_timer(4.0).timeout.connect(func(): quit(0))
	return false
