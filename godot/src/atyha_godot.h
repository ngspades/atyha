// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ngspades contributors
//
// The Godot classes of atyha (signalling only): AtyhaHost, AtyhaJoiner and
// the static helpers of Atyha. They wrap the poll-driven C library
// (../c/include/atyha.h); call poll() every frame and the signals fire from
// inside it, on the calling thread.
#pragma once

#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>
#include <godot_cpp/variant/string.hpp>

extern "C" {
#include "atyha.h"
}

namespace godot {

class Atyha : public Object {
	GDCLASS(Atyha, Object)

protected:
	static void _bind_methods();

public:
	static String generate_code();
	static String parse_code(const String &p_text);
	static String display_code(const String &p_code);
	static PackedStringArray default_relays();
	static String version();
};

class AtyhaHost : public RefCounted {
	GDCLASS(AtyhaHost, RefCounted)

	atyha_host *host = nullptr;
	atyha_ws_backend *ws = nullptr;
	PackedStringArray relays;
	bool opened = false;

protected:
	static void _bind_methods();

public:
	~AtyhaHost();
	void set_relays(const PackedStringArray &p_relays);
	PackedStringArray get_relays() const;
	Error open(const String &p_app, const String &p_code, const String &p_password, const Array &p_ice_servers, const Dictionary &p_meta);
	void poll();
	bool answer(const String &p_attempt, const String &p_sdp);
	bool reject(const String &p_attempt, const String &p_reason);
	void close();
	bool is_open() const;
	String get_code() const;
	String get_display_code() const;
};

class AtyhaJoiner : public RefCounted {
	GDCLASS(AtyhaJoiner, RefCounted)

	atyha_joiner *joiner = nullptr;
	atyha_ws_backend *ws = nullptr;
	PackedStringArray relays;

protected:
	static void _bind_methods();

public:
	~AtyhaJoiner();
	void set_relays(const PackedStringArray &p_relays);
	PackedStringArray get_relays() const;
	Error join(const String &p_app, const String &p_code, const String &p_password, const Dictionary &p_meta, int p_timeout_ms = 0);
	void poll();
	bool set_offer(const String &p_sdp);
	void cancel();
	bool is_done() const;
	void close();
};

} // namespace godot
