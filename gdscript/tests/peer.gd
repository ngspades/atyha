# The echo contract's signalling half, for interop with ts/tools/peer.ts:
#   godot --headless --path gdscript -s tests/peer.gd -- host [--app A] [--password P]
#   godot --headless --path gdscript -s tests/peer.gd -- join <code> [--app A] [--password P]
# Without WebRTC: the host answers every offer with the SDP "answer-from-gdscript",
# the joiner sends the offer "offer-from-gdscript" and prints the answer it got.
extends SceneTree

const Host := preload("res://addons/atyha/host.gd")
const Joiner := preload("res://addons/atyha/joiner.gd")

var host
var joiner
var t0 := Time.get_ticks_msec()


func _init() -> void:
	var args := OS.get_cmdline_user_args()
	var opt := func(flag: String, def: String) -> String:
		var i := args.find(flag)
		return args[i + 1] if i >= 0 and i + 1 < args.size() else def
	var app: String = opt.call("--app", "atyha-example")
	var pw: String = opt.call("--password", "")
	if args.size() > 0 and args[0] == "host":
		host = Host.new()
		if OS.get_environment("ATYHA_LOG") != "":
			host.log_line.connect(func(t): printerr("atyha: ", t))
		host.opened.connect(func(): print("CODE ", host.get_display_code()))
		host.offer_received.connect(func(attempt, sdp, meta):
			print("OFFER ", JSON.stringify(meta), " ", sdp.substr(0, 40).replace("\r\n", "|"))
			host.answer(attempt, "answer-from-gdscript"))
		host.open(app, "", pw, [], {"name": "gdscript host"})
	elif args.size() > 1 and args[0] == "join":
		joiner = Joiner.new()
		if OS.get_environment("ATYHA_LOG") != "":
			joiner.log_line.connect(func(t): printerr("atyha: ", t))
		joiner.need_offer.connect(func(ice, meta):
			print("PAKE ok, host meta ", JSON.stringify(meta), " after %d ms" % (Time.get_ticks_msec() - t0))
			joiner.set_offer("offer-from-gdscript"))
		joiner.answered.connect(func(sdp):
			print("ANSWER ", sdp.substr(0, 60).replace("\r\n", "|"), " after %d ms" % (Time.get_ticks_msec() - t0))
			quit(0))
		joiner.failed.connect(func(e, r):
			print("FAILED ", e, " ", r)
			quit(2))
		joiner.join(app, args[1], pw, {"player": "gdscript joiner"})


func _process(_delta: float) -> bool:
	if host:
		host.poll()
	if joiner:
		joiner.poll()
	return Time.get_ticks_msec() - t0 > 90000
