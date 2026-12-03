# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ngspades contributors
#
# The lister's list of rooms (spec 11.5), on a clock that comes in (ms), so the
# rules can be checked against the scenarios of vectors/atyha-v1.json.
extends RefCounted

const Directory := preload("res://addons/atyha/directory.gd")

var min_pow := Directory.LISTER_MIN_POW
var entries := {}  # code -> {code, name, players, max, password, pow, seen, pubkey}
var _last := 0

func _clock(now: int) -> int:
	_last = max(_last, now)
	return _last

## drops the entries 75 s old or more; true when any went
func expire(now: int) -> bool:
	var t := _clock(now)
	var any := false
	for code in entries.keys():
		if t - int(entries[code]["seen"]) >= Directory.LIFETIME_MS:
			entries.erase(code)
			any = true
	return any

## one directory event (its text and {pubkey, pow, created_at}); true when the list changed
func receive(content: String, info: Dictionary, now: int) -> bool:
	var m = Directory.parse(content)
	if m == null or m["t"] == "ls" or int(info["pow"]) < min_pow:
		return false
	var t := _clock(now)
	if absf(float(info["created_at"]) - t / 1000.0) > Directory.SKEW_S:
		return false
	var changed := expire(t)
	var pubkey: String = info["pubkey"]
	var code: String = m["code"]
	if m["t"] == "gone":
		if entries.has(code) and entries[code]["pubkey"] == pubkey:
			entries.erase(code)
			return true
		return changed
	if entries.has(code):
		var cur: Dictionary = entries[code]
		if cur["pubkey"] != pubkey:
			return changed  # first seen wins
		cur["name"] = m["name"]
		cur["players"] = m["n"]
		cur["max"] = m["max"]
		cur["password"] = m["pw"]
		cur["pow"] = int(info["pow"])
		cur["seen"] = t
		return true
	var mine := 0
	for e in entries.values():
		if e["pubkey"] == pubkey:
			mine += 1
	if mine >= Directory.MAX_PER_PUBKEY:
		return changed
	if entries.size() >= Directory.MAX_ENTRIES:
		var low = null
		for e in entries.values():
			if low == null or e["pow"] < low["pow"] or (e["pow"] == low["pow"] and (e["seen"] < low["seen"] or (e["seen"] == low["seen"] and e["code"] < low["code"]))):
				low = e
		if int(info["pow"]) <= int(low["pow"]):
			return changed
		entries.erase(low["code"])
	entries[code] = {"code": code, "name": m["name"], "players": m["n"], "max": m["max"], "password": m["pw"],
		"pow": int(info["pow"]), "seen": t, "pubkey": pubkey}
	return true

## the open rooms, sorted by code: {code, name, players, max, password, pow, seen_ms}
func rooms(now: int) -> Array:
	expire(now)
	var codes := entries.keys()
	codes.sort()
	var out := []
	for code in codes:
		var e: Dictionary = entries[code]
		out.append({"code": e["code"], "name": e["name"], "players": e["players"], "max": e["max"],
			"password": e["password"], "pow": e["pow"], "seen_ms": e["seen"]})
	return out
