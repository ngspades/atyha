# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# A small Atyha demo: Host shows a room code, Join takes one, and every player
# is a circle the others see move (Godot's @rpc over atyha_multiplayer.gd).
# Arrow keys or WASD move. Runs on desktop (with the WebRTC plugin) and on the
# web. In a web build, ?host=1 hosts and ?join=CODE joins at once; &auto=1
# moves the circle by itself (for screenshots).
extends Control

const AtyhaMultiplayer := preload("res://addons/atyha/atyha_multiplayer.gd")
const APP_ID := "atyha-demo-5c1f8e2a9b7d4361"  # your game: generate your own once
const SPEED := 260.0
const RADIUS := 26.0

var net := AtyhaMultiplayer.new()
var players := {}  # peer id -> {pos: Vector2, target: Vector2, color: Color}
var auto := false
var t := 0.0
var send_acc := 0.0

var ui_code: LineEdit
var ui_status: Label
var ui_big: Label
var arena: Control


func _ready() -> void:
	add_child(net)
	_build_ui()
	net.room_opened.connect(func(code):
		ui_big.text = code
		ui_status.text = "Hosting. Share the code above."
		if OS.has_feature("web"):
			JavaScriptBridge.eval("window.atyhaCode = %s" % JSON.stringify(code)))
	net.joined.connect(func(): ui_status.text = "Connected as player %d" % multiplayer.get_unique_id())
	net.join_failed.connect(func(error, reason): ui_status.text = "Could not join: %s %s" % [error, reason])
	multiplayer.peer_connected.connect(func(id): _ensure(id))
	multiplayer.peer_disconnected.connect(func(id): players.erase(id))
	multiplayer.server_disconnected.connect(func():
		ui_status.text = "The host left."
		players.clear())
	_ensure(multiplayer.get_unique_id())
	if OS.has_feature("web"):
		var q := str(JavaScriptBridge.eval("location.search")).trim_prefix("?")
		var params := {}
		for kv in q.split("&"):
			var p := kv.split("=")
			if p.size() == 2:
				params[p[0]] = p[1].uri_decode()
		auto = params.get("auto", "") == "1"
		if params.has("host"):
			_host()
		elif params.has("join"):
			ui_code.text = params["join"]
			_join()


func _build_ui() -> void:
	set_anchors_preset(Control.PRESET_FULL_RECT)
	var bg := ColorRect.new()
	bg.color = Color("#16260a")
	bg.set_anchors_preset(Control.PRESET_FULL_RECT)
	add_child(bg)
	arena = Control.new()
	arena.set_anchors_preset(Control.PRESET_FULL_RECT)
	arena.draw.connect(_draw_arena)
	add_child(arena)
	var bar := HBoxContainer.new()
	bar.position = Vector2(16, 16)
	bar.add_theme_constant_override("separation", 10)
	add_child(bar)
	var host_btn := Button.new()
	host_btn.text = "Host"
	host_btn.pressed.connect(_host)
	bar.add_child(host_btn)
	ui_code = LineEdit.new()
	ui_code.placeholder_text = "ROOM-CODE"
	ui_code.custom_minimum_size = Vector2(150, 0)
	bar.add_child(ui_code)
	var join_btn := Button.new()
	join_btn.text = "Join"
	join_btn.pressed.connect(_join)
	bar.add_child(join_btn)
	ui_status = Label.new()
	ui_status.text = "Host a room, or type a code and join."
	bar.add_child(ui_status)
	ui_big = Label.new()
	ui_big.position = Vector2(16, 56)
	ui_big.add_theme_font_size_override("font_size", 40)
	ui_big.add_theme_color_override("font_color", Color("#c8ec7a"))
	add_child(ui_big)


func _host() -> void:
	ui_status.text = "Opening a room..."
	net.host_game(APP_ID, {"max_players": 8, "protocol": "1"})


func _join() -> void:
	ui_status.text = "Joining..."
	net.join_game(APP_ID, ui_code.text, {"protocol": "1"})


func _ensure(id: int) -> Dictionary:
	if not players.has(id):
		var h := float(hash(id) % 360) / 360.0
		var c := size / 2.0 if size != Vector2.ZERO else Vector2(320, 240)
		players[id] = {"pos": c, "target": c, "color": Color.from_hsv(h, 0.65, 1.0)}
	return players[id]


func _process(delta: float) -> void:
	t += delta
	var me := _ensure(multiplayer.get_unique_id())
	var dir := Input.get_vector("ui_left", "ui_right", "ui_up", "ui_down")
	if auto:
		var center := size / 2.0
		var r: float = minf(size.x, size.y) * 0.25
		var phase := 0.0 if multiplayer.is_server() else PI
		me["pos"] = center + Vector2(cos(t * 1.3 + phase), sin(t * 1.3 + phase)) * r
	else:
		me["pos"] = (me["pos"] + dir * SPEED * delta).clamp(Vector2(RADIUS, 110), size - Vector2(RADIUS, RADIUS))
	me["target"] = me["pos"]
	for id in players:
		if id != multiplayer.get_unique_id():
			var p: Dictionary = players[id]
			p["pos"] = p["pos"].lerp(p["target"], 0.3)
	send_acc += delta
	if send_acc >= 0.05 and multiplayer.multiplayer_peer and multiplayer.multiplayer_peer.get_connection_status() == MultiplayerPeer.CONNECTION_CONNECTED:
		send_acc = 0.0
		moved.rpc(me["pos"])
	arena.queue_redraw()


# every peer's position, 20 times a second; the host relays between joiners
@rpc("any_peer", "call_remote", "unreliable")
func moved(at: Vector2) -> void:
	_ensure(multiplayer.get_remote_sender_id())["target"] = at


func _draw_arena() -> void:
	var font := get_theme_default_font()
	for id in players:
		var p: Dictionary = players[id]
		arena.draw_circle(p["pos"], RADIUS, p["color"])
		var label := "you" if id == multiplayer.get_unique_id() else ("host" if id == 1 else "player")
		arena.draw_string(font, p["pos"] + Vector2(-RADIUS, RADIUS + 18), label, HORIZONTAL_ALIGNMENT_CENTER, RADIUS * 2, 16)
