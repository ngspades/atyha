# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# Headless check of atyha_multiplayer.gd: Godot's RPCs between a host and
# joiners that met by room code.
#
#   godot --headless --audio-driver Dummy --path godot res://tests/mp_test.tscn -- host [--app A] [--seconds N]
#       prints CODE XXXX-XXXX, PEER <id> per joiner and every RPC it gets;
#       closes the room after N seconds (default 40)
#   godot --headless --audio-driver Dummy --path godot res://tests/mp_test.tscn -- join <code> [--app A] [--name N] [--protocol P] [--seconds N]
#       prints CONNECTED <id>, the RPCs it gets, HOSTLEFT when the host goes,
#       or FAILED <error> <reason>
extends Node

const AtyhaMultiplayer := preload("res://addons/atyha/atyha_multiplayer.gd")

var net: AtyhaMultiplayer
var my_name := "?"


func _ready() -> void:
	var args := OS.get_cmdline_user_args()
	var opt := func(flag: String, def: String) -> String:
		var i := args.find(flag)
		return args[i + 1] if i >= 0 and i + 1 < args.size() else def
	var app: String = opt.call("--app", "atyha-mp-test")
	var seconds := float(opt.call("--seconds", "40"))
	net = AtyhaMultiplayer.new()
	add_child(net)
	if OS.get_environment("ATYHA_LOG") != "":
		net.log_line.connect(func(t): printerr("atyha: ", t))
	multiplayer.peer_connected.connect(func(id): say("PEER %d" % id); _greet(id))
	multiplayer.peer_disconnected.connect(func(id): say("GONE %d" % id))
	multiplayer.server_disconnected.connect(func(): say("HOSTLEFT"); get_tree().quit(0))
	if args.size() > 0 and args[0] == "host":
		my_name = "host"
		net.room_opened.connect(func(code): say("CODE " + code))
		var err := net.host_game(app, {"max_players": 3, "protocol": "t1", "meta": {"name": "test room"}, "listed": {"name": "mp test"}})
		if err != OK:
			say("FAILED host %d" % err)
			get_tree().quit(2)
		get_tree().create_timer(seconds).timeout.connect(func(): say("CLOSING"); net.close(); get_tree().create_timer(1.0).timeout.connect(get_tree().quit))
	elif args.size() > 1 and args[0] == "join":
		my_name = opt.call("--name", "joiner")
		net.joined.connect(func(): say("CONNECTED %d" % multiplayer.get_unique_id()))
		net.join_failed.connect(func(e, r): say("FAILED %s %s" % [e, r]); get_tree().quit(2))
		net.join_game(app, args[1], {"protocol": opt.call("--protocol", "t1"), "meta": {"name": my_name}})
		get_tree().create_timer(seconds).timeout.connect(func(): say("TIMEOUT"); get_tree().quit(3))
	else:
		say("usage: host | join <code>")
		get_tree().quit(1)


func say(line: String) -> void:
	print("[%s] %s" % [my_name, line])


func _greet(id: int) -> void:
	if multiplayer.is_server():
		hello.rpc_id(id, "welcome %d" % id)


@rpc("authority", "call_remote", "reliable")
func hello(text: String) -> void:
	say("RPC hello from %d: %s" % [multiplayer.get_remote_sender_id(), text])
	reply.rpc_id(1, "thanks from " + my_name)
	shout.rpc(my_name)              # every other peer; the host relays to joiners
	for i in 3:
		pos.rpc(i, Vector2(i, i * 2))


@rpc("any_peer", "call_remote", "reliable")
func reply(text: String) -> void:
	say("RPC reply from %d: %s" % [multiplayer.get_remote_sender_id(), text])


@rpc("any_peer", "call_remote", "reliable")
func shout(who: String) -> void:
	say("RPC shout from %d: %s" % [multiplayer.get_remote_sender_id(), who])


@rpc("any_peer", "call_remote", "unreliable")
func pos(seq: int, at: Vector2) -> void:
	if seq == 2:
		say("RPC pos from %d: %s" % [multiplayer.get_remote_sender_id(), at])
