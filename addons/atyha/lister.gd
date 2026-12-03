# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# Lists the open rooms of an application (spec 11.5):
#
#   var lister := preload("res://addons/atyha/lister.gd").new()
#   lister.changed.connect(func(): show(lister.rooms()))
#   lister.open("my-game-<random>")          # min_pow: 16 bits by default
#   # every frame: lister.poll()
#   # rooms(): [{code, name, players, max, password, pow, seen_ms}], sorted by code;
#   # join one with its code as usual. lister.close() when done.
#
# A listing is a hint: the room may be gone or full, and the join says so.
extends RefCounted

const Directory := preload("res://addons/atyha/directory.gd")
const Book := preload("res://addons/atyha/dir_book.gd")
const Nostr := preload("res://addons/atyha/nostr.gd")
const Protocol := preload("res://addons/atyha/protocol.gd")

## the list changed (a room added, updated, gone or expired)
signal changed
signal log_line(text: String)

var relays: PackedStringArray = PackedStringArray()

var _bus: Nostr
var _book := Book.new()
var _next_ls := 0
var _next_sweep := 0
var _ready := false


static func _now() -> int:
	return int(Time.get_unix_time_from_system() * 1000.0)


## OK, or ERR_INVALID_PARAMETER for a bad app or a min_pow outside 1..40
func open(app: String, min_pow: int = Directory.LISTER_MIN_POW) -> Error:
	if not Protocol.check_app(app) or min_pow < 1 or min_pow > Directory.MAX_POW:
		return ERR_INVALID_PARAMETER
	close()
	_book = Book.new()
	_book.min_pow = min_pow
	_bus = Nostr.new(Directory.dir_topic(app), Array(relays), true)
	_bus.ready.connect(func():
		_ready = true
		_next_ls = 0)
	_bus.raw.connect(func(content: String, info: Dictionary):
		if _book.receive(content, info, _now()):
			changed.emit())
	_bus.log_line.connect(func(t): log_line.emit("directory " + t))
	return OK


func poll() -> void:
	if _bus == null:
		return
	_bus.poll()
	var t := Time.get_ticks_msec()
	if _ready and t >= _next_ls:
		_bus.publish_raw(Directory.ls_text())
		_next_ls = t + Directory.LS_MS
	if t >= _next_sweep:
		_next_sweep = t + 5000
		if _book.expire(_now()):
			changed.emit()


## the open rooms now: [{code, name, players, max, password, pow, seen_ms}], sorted by code
func rooms() -> Array:
	return _book.rooms(_now())


func close() -> void:
	if _bus:
		_bus.close()
		_bus = null
	_ready = false
