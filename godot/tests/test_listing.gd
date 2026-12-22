# godot --headless --path godot -s tests/test_listing.gd
# Listing, unlisting and listing again an open room (spec 11.4): the real host, lister and Nostr transport over a
# small relay in this process (127.0.0.1), so nothing leaves the machine.
extends SceneTree

const Host := preload("res://addons/atyha/host.gd")
const Joiner := preload("res://addons/atyha/joiner.gd")
const Lister := preload("res://addons/atyha/lister.gd")
const Book := preload("res://addons/atyha/dir_book.gd")
const Directory := preload("res://addons/atyha/directory.gd")
const AtyhaMultiplayer := preload("res://addons/atyha/atyha_multiplayer.gd")
const APP := "atyha-test-listing"
const POW := 8


# a relay: keeps the events, replays them on a REQ (by the x tag) and passes new ones on. It reads the WebSocket
# frames itself: a WebSocketPeer on the server's side drops what arrived together with the close, and a gone does.
class MiniRelay extends RefCounted:
	var server := TCPServer.new()
	var clients: Array = []  # {tcp, buf, open, subs: {sub id: topic}}
	var events: Array = []
	var url := ""

	func start() -> void:
		server.listen(0, "127.0.0.1")
		url = "ws://127.0.0.1:%d" % server.get_local_port()

	static func topic_of(ev: Dictionary) -> String:
		for t in ev["tags"]:
			if t[0] == "x":
				return t[1]
		return ""

	func poll() -> void:
		while server.is_connection_available():
			clients.append({"tcp": server.take_connection(), "buf": PackedByteArray(), "open": false, "subs": {}})
		for c in clients.duplicate():
			var tcp: StreamPeerTCP = c["tcp"]
			tcp.poll()
			if tcp.get_status() == StreamPeerTCP.STATUS_CONNECTED and tcp.get_available_bytes() > 0:
				c["buf"] += tcp.get_data(tcp.get_available_bytes())[1]
			if not c["open"]:
				_handshake(c)
			while c["open"] and _frame(c):
				pass
			if tcp.get_status() != StreamPeerTCP.STATUS_CONNECTED:
				clients.erase(c)

	func _handshake(c: Dictionary) -> void:
		var head: String = c["buf"].get_string_from_ascii()
		if not head.ends_with("\r\n\r\n"):
			return
		var key := ""
		for line in head.split("\r\n"):
			if line.to_lower().begins_with("sec-websocket-key:"):
				key = line.substr(18).strip_edges()
		var accept := Marshalls.raw_to_base64((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").sha1_buffer())
		c["tcp"].put_data(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
			+ "Sec-WebSocket-Accept: " + accept + "\r\n\r\n").to_ascii_buffer())
		c["buf"] = PackedByteArray()
		c["open"] = true

	# takes one whole (masked, unfragmented) frame off the buffer; false when there is none yet
	func _frame(c: Dictionary) -> bool:
		var b: PackedByteArray = c["buf"]
		if b.size() < 6:
			return false
		var n := b[1] & 127
		var at := 2
		if n == 126:
			n = (b[2] << 8) | b[3]
			at = 4
		if b.size() < at + 4 + n:
			return false
		var data := b.slice(at + 4, at + 4 + n)
		for i in n:
			data[i] ^= b[at + (i & 3)]
		c["buf"] = b.slice(at + 4 + n)
		if b[0] & 15 == 1:
			_on_text(c, data.get_string_from_utf8())
		elif b[0] & 15 == 8:
			c["open"] = false
			c["subs"].clear()
			c["tcp"].disconnect_from_host()
		return true

	func _send(c: Dictionary, m: Array) -> void:
		var data := JSON.stringify(m, "", false).to_utf8_buffer()
		var head := PackedByteArray([0x81, data.size()]) if data.size() < 126 else PackedByteArray([0x81, 126, data.size() >> 8, data.size() & 255])
		c["tcp"].put_data(head + data)

	func _on_text(c: Dictionary, text: String) -> void:
		var m: Array = JSON.parse_string(text)
		match m[0]:
			"REQ":
				c["subs"][m[1]] = m[2]["#x"][0]
				for ev in events:
					if topic_of(ev) == m[2]["#x"][0]:
						_send(c, ["EVENT", m[1], ev])
				_send(c, ["EOSE", m[1]])
			"CLOSE":
				c["subs"].erase(m[1])
			"EVENT":
				events.append(m[1])
				for other in clients:
					for sub in other["subs"]:
						if other["subs"][sub] == topic_of(m[1]):
							_send(other, ["EVENT", sub, m[1]])

	# subscriptions open on a topic
	func subs(topic: String) -> int:
		var n := 0
		for c in clients:
			n += c["subs"].values().count(topic)
		return n

	# the directory messages of a room, in the order they came: [{t, n, pubkey, created_at}]
	func sent(app: String, code: String) -> Array:
		var out := []
		for ev in events:
			if topic_of(ev) == Directory.dir_topic(app):
				var d = Directory.parse(ev["content"])
				if d != null and d.get("code") == code:
					out.append({"t": d["t"], "n": d.get("n"), "pubkey": ev["pubkey"], "created_at": int(ev["created_at"])})
		return out


var fails := 0
var relay := MiniRelay.new()
var polled: Array = []


func check(name: String, got, want) -> void:
	if str(got) == str(want):
		print("ok   ", name)
	else:
		fails += 1
		print("FAIL ", name, "\n  got  ", got, "\n  want ", want)


func _initialize() -> void:
	relay.start()
	create_timer(240.0).timeout.connect(func():
		print("FAIL  timed out (a script error stops the test: see the log)")
		quit(1))
	run()


func _process(_delta: float) -> bool:
	relay.poll()
	for p in polled.duplicate():
		p.poll()
	return false


func wait_for(name: String, cond: Callable, ms: int = 40000) -> void:
	var until := Time.get_ticks_msec() + ms
	while not cond.call() and Time.get_ticks_msec() < until:
		await process_frame
	check(name, cond.call(), true)


func pause(ms: int) -> void:
	await create_timer(ms / 1000.0).timeout


# drops the lambdas that hold the object they are connected to
func unhook(sig: Signal) -> void:
	for c in sig.get_connections():
		sig.disconnect(c["callable"])


func use(x):
	x.relays = PackedStringArray([relay.url])
	polled.append(x)
	return x


func new_lister(app: String):
	var l = use(Lister.new())
	l.open(app, POW)
	return l


func entry(lister, code: String) -> Variant:
	for r in lister.rooms():
		if r["code"] == code:
			return r
	return null


func run() -> void:
	await relist()
	await relist_at_once()
	await listed_later()
	await before_open()
	await multiplayer_node()
	print("FAILURES: %d" % fails)
	quit(1 if fails else 0)


func relist() -> void:
	var app := APP + "-1"
	var host = use(Host.new())
	host.offer_received.connect(func(attempt, sdp, _meta): host.answer(attempt, sdp))
	host.open(app)
	var code: String = host.get_code()
	var lister = new_lister(app)
	var mine := func(): return entry(lister, code)
	check("list before the room opened", host.list({"name": "Sala", "max": 2, "pow": POW}), OK)
	await wait_for("the lister sees the room", func(): return mine.call() != null)
	check("listed", host.is_listed(), true)

	host.unlist()
	check("not listed after unlist", host.is_listed(), false)
	await wait_for("the lister drops it", func(): return mine.call() == null)
	check("the room itself stays open", host.is_open(), true)
	await wait_for("the host's directory subscription is closed", func(): return relay.subs(Directory.dir_topic(app)) == 1)
	host.unlist()
	var before: int = relay.sent(app, code).size()
	check("the last message is a gone", relay.sent(app, code)[-1]["t"], "gone")
	check("set_listing while unlisted", host.set_listing("Sala", 2, 2, false), OK)
	check("set_listing while unlisted, out of range", host.set_listing("Sala", 3, 2, false), ERR_INVALID_PARAMETER)
	await pause(2500)  # an ls would be answered within 2 s
	check("nothing sent while unlisted", relay.sent(app, code).size(), before)
	check("still off the list", mine.call(), null)

	var joiner = use(Joiner.new())
	var got := [""]
	joiner.need_offer.connect(func(_ice, _meta): joiner.set_offer("sdp-1"))
	joiner.answered.connect(func(sdp): got[0] = sdp)
	joiner.join(app, code, "", {}, 40000)
	await wait_for("joining an unlisted room by code", func(): return got[0] == "sdp-1")
	polled.erase(joiner)
	unhook(joiner.need_offer)

	check("list again", host.list(), OK)
	check("listed again", host.is_listed(), true)
	await wait_for("the lister sees it again", func(): return mine.call() != null)
	check("the change made while unlisted is listed", mine.call()["players"], 2)
	check("the name was kept", mine.call()["name"], "Sala")
	check("list with no values when listed", host.list(), OK)
	check("list with values when listed", host.list({"max": 4}), ERR_ALREADY_EXISTS)

	host.close()
	check("not listed after close", host.is_listed(), false)
	unhook(host.offer_received)
	await wait_for("close still unlists", func(): return mine.call() == null)
	check("list after close", host.list(), ERR_UNCONFIGURED)
	check("list with values after close", host.list({"max": 4}), ERR_UNCONFIGURED)
	lister.close()
	polled.clear()


# unlist and list in the same frame: the gone goes out before the new room, even when it takes longer
func relist_at_once() -> void:
	var app := APP + "-2"
	var host = use(Host.new())
	host.open(app)
	var code: String = host.get_code()
	var lister = new_lister(app)
	host.list({"name": "Sala", "max": 3, "pow": POW})
	await wait_for("at once: listed", func(): return entry(lister, code) != null)
	host._dir._jobs.add(func(): OS.delay_msec(3000), func(_r): pass)  # a slow device: the gone waits behind this
	host.unlist()
	check("at once: list", host.list({"name": "Sala", "max": 3, "players": 2, "pow": POW}), OK)
	await wait_for("at once: the lister sees the new listing", func():
		var e = entry(lister, code)
		return e != null and e["players"] == 2)
	var sent: Array = relay.sent(app, code)
	# around the gone: a replayed ls may be answered with one more room before or after it
	var gone_at := sent.map(func(m): return m["t"]).find("gone")
	check("at once: the gone comes before the new room", gone_at > 0 and gone_at + 1 < sent.size() and sent.all(func(m):
		return m["n"] != 2 or sent.find(m) > gone_at), true)
	if gone_at > 0 and gone_at + 1 < sent.size():
		check("at once: the gone has the first key", sent[gone_at]["pubkey"], sent[0]["pubkey"])
		check("at once: the new listing has a new key", sent[-1]["pubkey"] != sent[0]["pubkey"], true)

	# unlisted again while the new listing waits for the gone: it never starts
	host.unlist()
	host.list()
	host.unlist()
	check("at once: cancelled", host.is_listed(), false)
	await wait_for("at once: off the list", func(): return entry(lister, code) == null)
	await wait_for("at once: no subscription left", func(): return relay.subs(Directory.dir_topic(app)) == 1)
	await pause(1000)
	sent = relay.sent(app, code)
	check("at once: one gone per announced listing", sent.filter(func(m): return m["t"] == "gone").size(), 2)
	check("at once: nothing after it", sent[-1]["t"], "gone")
	host.close()
	lister.close()
	polled.clear()

	# in the same second: only the key tells the new room from the one that is gone
	var book := Book.new()
	var room := Directory.room_text("HK4M7TRW", "a", 1, 2, false)
	var a := {"pubkey": "a", "pow": 20, "created_at": 1000}
	var b := {"pubkey": "b", "pow": 20, "created_at": 1000}
	book.receive(room, a, 1000000)
	book.receive(Directory.gone_text("HK4M7TRW"), a, 1000000)
	book.receive(room, a, 1000000)
	check("same second: the old key stays hidden", book.rooms(1000000).size(), 0)
	book.receive(room, b, 1000000)
	check("same second: a new key is listed", book.rooms(1000000).size(), 1)


func listed_later() -> void:
	var app := APP + "-3"
	var host = use(Host.new())
	host.open(app, "", "pw")
	var code: String = host.get_code()
	var lister = new_lister(app)
	await wait_for("later: open", func(): return host.is_open())
	check("later: not listed", host.is_listed(), false)
	host.unlist()
	check("later: nothing to list", host.list(), ERR_DOES_NOT_EXIST)
	for bad in [{"name": "a"}, {"max": 0}, {"max": 256}, {"max": 2.5}, {"max": "4"}, {"max": 2, "players": 3}, {"max": 2, "players": -1},
			{"max": 2, "pow": 0}, {"max": 2, "pow": 41}, {"max": 2, "name": "a\tb"}, {"max": 2, "name": 5}, {"max": 2, "password": 1}]:
		check("later: refused %s" % str(bad).c_escape(), host.list(bad), ERR_INVALID_PARAMETER)
	check("later: a refused listing lists nothing", host.is_listed(), false)
	check("later: nor is it kept", host.list(), ERR_DOES_NOT_EXIST)

	check("later: list", host.list({"name": "Depois", "max": 4, "pow": POW}), OK)
	await wait_for("later: the lister sees it", func(): return entry(lister, code) != null)
	check("later: name", entry(lister, code)["name"], "Depois")
	check("later: the password flag follows the room", entry(lister, code)["password"], true)

	host.unlist()
	await wait_for("later: unlisted", func(): return entry(lister, code) == null)
	check("later: bad values", host.list({"max": 0}), ERR_INVALID_PARAMETER)
	check("later: new values", host.list({"name": "Outra", "max": 2, "password": false, "pow": POW}), OK)
	await wait_for("later: the new listing", func(): return entry(lister, code) != null)
	check("later: new name", entry(lister, code)["name"], "Outra")
	check("later: new password flag", entry(lister, code)["password"], false)
	host.close()
	await wait_for("later: gone after close", func(): return entry(lister, code) == null)
	lister.close()
	polled.clear()


func before_open() -> void:
	var app := APP + "-4"
	var host = use(Host.new())
	check("list before open()", host.list({"max": 2}), ERR_UNCONFIGURED)
	host.open(app)
	check("set_listing with no listing and no room yet", host.set_listing("a", 1, 2, false, POW), ERR_UNCONFIGURED)
	host.list({"max": 2, "pow": POW})
	host.unlist()
	await wait_for("unlisted before it opened: open", func(): return host.is_open())
	await pause(500)
	check("unlisted before it opened: nothing sent", relay.sent(app, host.get_code()), [])
	host.close()
	# set_listing alone still makes the first listing
	host = use(Host.new())
	host.open(app)
	await wait_for("set_listing: open", func(): return host.is_open())
	check("set_listing makes the first listing", host.set_listing("a", 1, 2, false, POW), OK)
	check("set_listing: listed", host.is_listed(), true)
	await wait_for("set_listing: sent", func(): return relay.sent(app, host.get_code()).size() == 1)
	host.close()
	polled.clear()


# atyha_multiplayer.gd: list and unlist of the hosted room (its host is not opened on the relays here)
func multiplayer_node() -> void:
	var net = AtyhaMultiplayer.new()
	check("node: list without a room", net.list({"max": 2}), ERR_UNCONFIGURED)
	net.unlist()
	net.peer = WebRTCMultiplayerPeer.new()
	check("node: server", net.peer.create_server(), OK)
	net.room = use(Host.new())
	net.room.open(APP + "-5")
	check("node: nothing to list", net.list(), ERR_DOES_NOT_EXIST)
	check("node: refused", net.list({"name": "x", "max": 0}), ERR_INVALID_PARAMETER)
	check("node: list", net.list({"name": "Sala", "max": 4}), OK)
	check("node: listed", net.is_listed(), true)
	await wait_for("node: open", func(): return net.room.is_open())
	net.unlist()
	net._update_listing()  # as when a player comes or goes
	check("node: a player change does not list it again", net.is_listed(), false)
	check("node: list again", net.list(), OK)
	check("node: listed again", net.is_listed(), true)
	net.close()
	check("node: closed", net.is_listed(), false)
	net.free()
	polled.clear()
	await process_frame
