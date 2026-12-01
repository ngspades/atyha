// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ngspades contributors
#include "atyha_godot.h"

#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <string>
#include <vector>

extern "C" {
#include "atyha_curl.h"
}

using namespace godot;

// ---------------------------------------------------------------- shared bits

// One libcurl WebSocket backend for every live session (it must outlive their
// buses); created by the first, destroyed with the last.
static atyha_ws_backend *g_ws = nullptr;
static int g_ws_users = 0;

static atyha_ws_backend *ws_acquire() {
	if (!g_ws) {
		g_ws = atyha_curl_backend_create(nullptr);
		if (!g_ws) {
			return nullptr;
		}
	}
	g_ws_users++;
	return g_ws;
}

static void ws_release(atyha_ws_backend *p_ws) {
	if (!p_ws) {
		return;
	}
	if (--g_ws_users == 0) {
		atyha_curl_backend_destroy(g_ws);
		g_ws = nullptr;
	}
}

static String from_utf8(const char *p_s) {
	return p_s ? String::utf8(p_s) : String();
}

// a JSON object text (NULL / not an object: empty Dictionary)
static Dictionary meta_from_json(const char *p_json) {
	if (!p_json || !*p_json) {
		return Dictionary();
	}
	Variant v = JSON::parse_string(String::utf8(p_json));
	if (v.get_type() == Variant::DICTIONARY) {
		return v;
	}
	return Dictionary();
}

// empty Dictionary: no meta
static std::string meta_to_json(const Dictionary &p_meta) {
	if (p_meta.is_empty()) {
		return std::string();
	}
	return std::string(JSON::stringify(p_meta).utf8().get_data());
}

// Godot's / WebRTC's RTCIceServer form: {"urls": String or Array, "username", "credential"}
struct IceList {
	std::vector<std::vector<std::string>> urls;
	std::vector<std::vector<const char *>> url_ptrs;
	std::vector<std::string> users, creds;
	std::vector<bool> has_user, has_cred;
	std::vector<atyha_ice_server> servers;

	bool parse(const Array &p_servers) {
		const int n = p_servers.size();
		urls.resize(n);
		url_ptrs.resize(n);
		users.resize(n);
		creds.resize(n);
		has_user.assign(n, false);
		has_cred.assign(n, false);
		for (int i = 0; i < n; i++) {
			if (p_servers[i].get_type() != Variant::DICTIONARY) {
				return false;
			}
			Dictionary d = p_servers[i];
			Variant u = d.get("urls", Variant());
			if (u.get_type() == Variant::STRING) {
				urls[i].push_back(String(u).utf8().get_data());
			} else if (u.get_type() == Variant::ARRAY || u.get_type() == Variant::PACKED_STRING_ARRAY) {
				Array a = u;
				for (int k = 0; k < a.size(); k++) {
					urls[i].push_back(String(a[k]).utf8().get_data());
				}
			} else {
				return false;
			}
			if (d.has("username")) {
				users[i] = String(d["username"]).utf8().get_data();
				has_user[i] = true;
			}
			if (d.has("credential")) {
				creds[i] = String(d["credential"]).utf8().get_data();
				has_cred[i] = true;
			}
		}
		servers.resize(n);
		for (int i = 0; i < n; i++) {
			for (const std::string &s : urls[i]) {
				url_ptrs[i].push_back(s.c_str());
			}
			servers[i].urls = url_ptrs[i].data();
			servers[i].url_count = (int)url_ptrs[i].size();
			servers[i].username = has_user[i] ? users[i].c_str() : nullptr;
			servers[i].credential = has_cred[i] ? creds[i].c_str() : nullptr;
		}
		return true;
	}
};

static Array ice_to_array(const atyha_ice_server *p_ice, int p_count) {
	Array out;
	for (int i = 0; i < p_count; i++) {
		Dictionary d;
		Array urls;
		for (int k = 0; k < p_ice[i].url_count; k++) {
			urls.push_back(from_utf8(p_ice[i].urls[k]));
		}
		d["urls"] = urls;
		if (p_ice[i].username) {
			d["username"] = from_utf8(p_ice[i].username);
		}
		if (p_ice[i].credential) {
			d["credential"] = from_utf8(p_ice[i].credential);
		}
		out.push_back(d);
	}
	return out;
}

// relay list storage for a transport (the Nostr bus copies it at create)
struct RelayList {
	std::vector<std::string> s;
	std::vector<const char *> p;
	void fill(const PackedStringArray &p_relays, atyha_transport &r_tr) {
		for (int i = 0; i < p_relays.size(); i++) {
			s.push_back(p_relays[i].utf8().get_data());
		}
		for (const std::string &x : s) {
			p.push_back(x.c_str());
		}
		if (!p.empty()) {
			r_tr.relays = p.data();
			r_tr.relay_count = (int)p.size();
		}
	}
};

// ---------------------------------------------------------------- Atyha

void Atyha::_bind_methods() {
	ClassDB::bind_static_method("Atyha", D_METHOD("generate_code"), &Atyha::generate_code);
	ClassDB::bind_static_method("Atyha", D_METHOD("parse_code", "text"), &Atyha::parse_code);
	ClassDB::bind_static_method("Atyha", D_METHOD("display_code", "code"), &Atyha::display_code);
	ClassDB::bind_static_method("Atyha", D_METHOD("default_relays"), &Atyha::default_relays);
	ClassDB::bind_static_method("Atyha", D_METHOD("version"), &Atyha::version);
}

String Atyha::generate_code() {
	char out[ATYHA_CODE_LEN + 1];
	atyha_code_generate(out);
	return String(out);
}

String Atyha::parse_code(const String &p_text) {
	char out[ATYHA_CODE_LEN + 1];
	CharString t = p_text.utf8();
	return atyha_code_parse(t.get_data(), out) ? String(out) : String();
}

String Atyha::display_code(const String &p_code) {
	char out[ATYHA_CODE_LEN + 2];
	CharString t = p_code.utf8();
	atyha_code_display(t.get_data(), out);
	return String::utf8(out);
}

PackedStringArray Atyha::default_relays() {
	PackedStringArray out;
	for (int i = 0; atyha_default_relays[i]; i++) {
		out.push_back(String(atyha_default_relays[i]));
	}
	return out;
}

String Atyha::version() {
	return String(ATYHA_VERSION);
}

// ---------------------------------------------------------------- AtyhaHost

void AtyhaHost::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_relays", "relays"), &AtyhaHost::set_relays);
	ClassDB::bind_method(D_METHOD("get_relays"), &AtyhaHost::get_relays);
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_STRING_ARRAY, "relays"), "set_relays", "get_relays");
	ClassDB::bind_method(D_METHOD("open", "app", "code", "password", "ice_servers", "meta"), &AtyhaHost::open,
			DEFVAL(String()), DEFVAL(String()), DEFVAL(Array()), DEFVAL(Dictionary()));
	ClassDB::bind_method(D_METHOD("poll"), &AtyhaHost::poll);
	ClassDB::bind_method(D_METHOD("answer", "attempt", "sdp"), &AtyhaHost::answer);
	ClassDB::bind_method(D_METHOD("reject", "attempt", "reason"), &AtyhaHost::reject);
	ClassDB::bind_method(D_METHOD("set_listing", "name", "players", "max", "password", "pow"), &AtyhaHost::set_listing,
			DEFVAL(18));
	ClassDB::bind_method(D_METHOD("close"), &AtyhaHost::close);
	ClassDB::bind_method(D_METHOD("is_open"), &AtyhaHost::is_open);
	ClassDB::bind_method(D_METHOD("get_code"), &AtyhaHost::get_code);
	ClassDB::bind_method(D_METHOD("get_display_code"), &AtyhaHost::get_display_code);
	ADD_SIGNAL(MethodInfo("opened"));
	ADD_SIGNAL(MethodInfo("offer_received", PropertyInfo(Variant::STRING, "attempt"), PropertyInfo(Variant::STRING, "sdp"),
			PropertyInfo(Variant::DICTIONARY, "meta")));
	ADD_SIGNAL(MethodInfo("log_line", PropertyInfo(Variant::STRING, "text")));
}

AtyhaHost::~AtyhaHost() {
	close();
}

void AtyhaHost::set_relays(const PackedStringArray &p_relays) {
	relays = p_relays;
}

PackedStringArray AtyhaHost::get_relays() const {
	return relays;
}

Error AtyhaHost::open(const String &p_app, const String &p_code, const String &p_password, const Array &p_ice_servers, const Dictionary &p_meta) {
	close();
	IceList ice;
	ERR_FAIL_COND_V_MSG(!ice.parse(p_ice_servers), ERR_INVALID_PARAMETER, "atyha: ice_servers must be dictionaries with \"urls\"");
	ws = ws_acquire();
	ERR_FAIL_NULL_V_MSG(ws, ERR_CANT_CREATE, "atyha: the libcurl WebSocket backend could not start (libcurl without wss?)");

	CharString app = p_app.utf8(), code = p_code.utf8(), password = p_password.utf8();
	std::string meta = meta_to_json(p_meta);
	atyha_host_config hc = {};
	hc.app = app.get_data();
	hc.code = p_code.is_empty() ? nullptr : code.get_data();
	hc.password = password.get_data();
	hc.meta = meta.empty() ? nullptr : meta.c_str();
	hc.ice = ice.servers.empty() ? nullptr : ice.servers.data();
	hc.ice_count = (int)ice.servers.size();
	hc.transport.ws = ws;
	RelayList rl;
	rl.fill(relays, hc.transport);
	host = atyha_host_create(&hc);
	if (!host) {
		ws_release(ws);
		ws = nullptr;
		ERR_FAIL_V_MSG(ERR_INVALID_PARAMETER, "atyha: bad host config (app 1..64 bytes, a valid code or empty, meta <= 2048 bytes)");
	}
	opened = false;
	return OK;
}

void AtyhaHost::poll() {
	if (!host) {
		return;
	}
	Ref<AtyhaHost> keep(this); // a handler may drop the last reference
	atyha_event ev;
	while (host && atyha_host_poll(host, atyha_now_ms(), &ev)) {
		switch (ev.type) {
			case ATYHA_EV_OPEN:
				opened = true;
				emit_signal("opened");
				break;
			case ATYHA_EV_OFFER:
				emit_signal("offer_received", from_utf8(ev.attempt), from_utf8(ev.sdp), meta_from_json(ev.meta));
				break;
			case ATYHA_EV_LOG:
				emit_signal("log_line", from_utf8(ev.text));
				break;
			default:
				break;
		}
	}
}

bool AtyhaHost::answer(const String &p_attempt, const String &p_sdp) {
	ERR_FAIL_NULL_V(host, false);
	CharString a = p_attempt.utf8(), s = p_sdp.utf8();
	return atyha_host_answer(host, a.get_data(), s.get_data()) == 0;
}

bool AtyhaHost::reject(const String &p_attempt, const String &p_reason) {
	ERR_FAIL_NULL_V(host, false);
	CharString a = p_attempt.utf8(), r = p_reason.utf8();
	return atyha_host_reject(host, a.get_data(), r.get_data()) == 0;
}

Error AtyhaHost::set_listing(const String &p_name, int p_players, int p_max, bool p_password, int p_pow) {
	ERR_FAIL_NULL_V_MSG(host, ERR_UNCONFIGURED, "atyha: set_listing needs an open host (call open() first)");
	CharString name = p_name.utf8();
	int rc = atyha_host_set_listing(host, name.get_data(), p_players, p_max, p_password ? 1 : 0, p_pow);
	ERR_FAIL_COND_V_MSG(rc != 0, ERR_INVALID_PARAMETER,
			"atyha: bad listing (name at most 32 code points without control characters, max 1..255, players 0..max, pow 1..40)");
	return OK;
}

void AtyhaHost::close() {
	if (host) {
		atyha_host_destroy(host);
		host = nullptr;
	}
	if (ws) {
		ws_release(ws);
		ws = nullptr;
	}
	opened = false;
}

bool AtyhaHost::is_open() const {
	return host && opened;
}

String AtyhaHost::get_code() const {
	return host ? String(atyha_host_code(host)) : String();
}

String AtyhaHost::get_display_code() const {
	return host ? Atyha::display_code(String(atyha_host_code(host))) : String();
}

// ---------------------------------------------------------------- AtyhaJoiner

void AtyhaJoiner::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_relays", "relays"), &AtyhaJoiner::set_relays);
	ClassDB::bind_method(D_METHOD("get_relays"), &AtyhaJoiner::get_relays);
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_STRING_ARRAY, "relays"), "set_relays", "get_relays");
	ClassDB::bind_method(D_METHOD("join", "app", "code", "password", "meta", "timeout_ms"), &AtyhaJoiner::join,
			DEFVAL(String()), DEFVAL(Dictionary()), DEFVAL(0));
	ClassDB::bind_method(D_METHOD("poll"), &AtyhaJoiner::poll);
	ClassDB::bind_method(D_METHOD("set_offer", "sdp"), &AtyhaJoiner::set_offer);
	ClassDB::bind_method(D_METHOD("cancel"), &AtyhaJoiner::cancel);
	ClassDB::bind_method(D_METHOD("is_done"), &AtyhaJoiner::is_done);
	ClassDB::bind_method(D_METHOD("close"), &AtyhaJoiner::close);
	ADD_SIGNAL(MethodInfo("need_offer", PropertyInfo(Variant::ARRAY, "ice_servers"), PropertyInfo(Variant::DICTIONARY, "host_meta")));
	ADD_SIGNAL(MethodInfo("answered", PropertyInfo(Variant::STRING, "sdp")));
	ADD_SIGNAL(MethodInfo("failed", PropertyInfo(Variant::STRING, "error_name"), PropertyInfo(Variant::STRING, "reason")));
	ADD_SIGNAL(MethodInfo("log_line", PropertyInfo(Variant::STRING, "text")));
}

AtyhaJoiner::~AtyhaJoiner() {
	close();
}

void AtyhaJoiner::set_relays(const PackedStringArray &p_relays) {
	relays = p_relays;
}

PackedStringArray AtyhaJoiner::get_relays() const {
	return relays;
}

Error AtyhaJoiner::join(const String &p_app, const String &p_code, const String &p_password, const Dictionary &p_meta, int p_timeout_ms) {
	close();
	ws = ws_acquire();
	ERR_FAIL_NULL_V_MSG(ws, ERR_CANT_CREATE, "atyha: the libcurl WebSocket backend could not start (libcurl without wss?)");
	CharString app = p_app.utf8(), code = p_code.utf8(), password = p_password.utf8();
	std::string meta = meta_to_json(p_meta);
	atyha_join_config jc = {};
	jc.app = app.get_data();
	jc.code = code.get_data();
	jc.password = password.get_data();
	jc.meta = meta.empty() ? nullptr : meta.c_str();
	jc.timeout_ms = p_timeout_ms;
	jc.transport.ws = ws;
	RelayList rl;
	rl.fill(relays, jc.transport);
	joiner = atyha_joiner_create(&jc);
	if (!joiner) {
		ws_release(ws);
		ws = nullptr;
		ERR_FAIL_V_MSG(ERR_INVALID_PARAMETER, "atyha: bad join config (app 1..64 bytes, meta <= 2048 bytes)");
	}
	return OK;
}

void AtyhaJoiner::poll() {
	if (!joiner) {
		return;
	}
	Ref<AtyhaJoiner> keep(this);
	atyha_event ev;
	while (joiner && atyha_joiner_poll(joiner, atyha_now_ms(), &ev)) {
		switch (ev.type) {
			case ATYHA_EV_NEED_OFFER:
				emit_signal("need_offer", ice_to_array(ev.ice, ev.ice_count), meta_from_json(ev.meta));
				break;
			case ATYHA_EV_ANSWER:
				emit_signal("answered", from_utf8(ev.sdp));
				break;
			case ATYHA_EV_ERROR:
				emit_signal("failed", String(atyha_error_name(ev.error)), from_utf8(ev.reason));
				break;
			case ATYHA_EV_LOG:
				emit_signal("log_line", from_utf8(ev.text));
				break;
			default:
				break;
		}
	}
}

bool AtyhaJoiner::set_offer(const String &p_sdp) {
	ERR_FAIL_NULL_V(joiner, false);
	CharString s = p_sdp.utf8();
	return atyha_joiner_set_offer(joiner, s.get_data()) == 0;
}

void AtyhaJoiner::cancel() {
	if (joiner) {
		atyha_joiner_cancel(joiner);
	}
}

bool AtyhaJoiner::is_done() const {
	return !joiner || atyha_joiner_done(joiner);
}

void AtyhaJoiner::close() {
	if (joiner) {
		atyha_joiner_destroy(joiner);
		joiner = nullptr;
	}
	if (ws) {
		ws_release(ws);
		ws = nullptr;
	}
}

// ---------------------------------------------------------------- AtyhaLister

// a NUL-terminated field of at most p_cap bytes (the C entry's name and code)
static String from_fixed(const char *p_s, size_t p_cap) {
	size_t n = 0;
	while (n < p_cap && p_s[n]) {
		n++;
	}
	return String::utf8(p_s, (int)n);
}

void AtyhaLister::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_relays", "relays"), &AtyhaLister::set_relays);
	ClassDB::bind_method(D_METHOD("get_relays"), &AtyhaLister::get_relays);
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_STRING_ARRAY, "relays"), "set_relays", "get_relays");
	ClassDB::bind_method(D_METHOD("open", "app", "min_pow"), &AtyhaLister::open, DEFVAL(16));
	ClassDB::bind_method(D_METHOD("poll"), &AtyhaLister::poll);
	ClassDB::bind_method(D_METHOD("rooms"), &AtyhaLister::rooms);
	ClassDB::bind_method(D_METHOD("close"), &AtyhaLister::close);
}

AtyhaLister::~AtyhaLister() {
	close();
}

void AtyhaLister::set_relays(const PackedStringArray &p_relays) {
	relays = p_relays;
}

PackedStringArray AtyhaLister::get_relays() const {
	return relays;
}

// the lister's one bus: the Nostr relays of the lister, through the shared WebSocket backend
atyha_bus *AtyhaLister::bus_open(void *p_user, const char *p_topic) {
	AtyhaLister *self = static_cast<AtyhaLister *>(p_user);
	atyha_nostr_config cfg = {};
	cfg.ws = self->ws;
	if (!self->relay_ptrs.empty()) {
		cfg.relays = self->relay_ptrs.data();
		cfg.relay_count = (int)self->relay_ptrs.size();
	}
	return atyha_nostr_bus_open(&cfg, p_topic);
}

Error AtyhaLister::open(const String &p_app, int p_min_pow) {
	ERR_FAIL_COND_V_MSG(p_min_pow < 1 || p_min_pow > 40, ERR_INVALID_PARAMETER, "atyha: min_pow must be 1..40");
	close();
	ws = ws_acquire();
	ERR_FAIL_NULL_V_MSG(ws, ERR_CANT_CREATE, "atyha: the libcurl WebSocket backend could not start (libcurl without wss?)");
	app = p_app.utf8().get_data();
	relay_strings.clear();
	relay_ptrs.clear();
	for (int i = 0; i < relays.size(); i++) {
		relay_strings.push_back(relays[i].utf8().get_data());
	}
	for (const std::string &r : relay_strings) {
		relay_ptrs.push_back(r.c_str());
	}
	lister = atyha_lister_open(app.c_str(), &AtyhaLister::bus_open, this, p_min_pow);
	if (!lister) {
		ws_release(ws);
		ws = nullptr;
		// the C side returns NULL for a min_pow above 40, and for a bad app or a failed open
		if (p_min_pow > 40) {
			ERR_FAIL_V_MSG(ERR_INVALID_PARAMETER, "atyha: min_pow must be 0 (16 bits) or 1..40");
		}
		ERR_FAIL_V_MSG(ERR_CANT_CREATE, "atyha: the lister could not open (app 1..64 bytes)");
	}
	return OK;
}

// The lister compares created_at with its clock (spec 11.5): Unix time in ms, not the monotonic atyha_now_ms().
static int64_t wall_ms() {
	return (int64_t)(Time::get_singleton()->get_unix_time_from_system() * 1000.0);
}

void AtyhaLister::poll() {
	if (lister) {
		atyha_lister_poll(lister, wall_ms());
	}
}

Array AtyhaLister::rooms() const {
	Array out;
	if (!lister) {
		return out;
	}
	const int64_t now = wall_ms();
	const size_t n = atyha_lister_count(lister, now);
	for (size_t i = 0; i < n; i++) {
		atyha_room_entry e;
		if (!atyha_lister_get(lister, now, i, &e)) {
			continue;
		}
		Dictionary d;
		d["code"] = from_fixed(e.code, sizeof e.code);
		d["name"] = from_fixed(e.name, sizeof e.name);
		d["players"] = e.n;
		d["max"] = e.max;
		d["password"] = e.pw != 0;
		d["pow"] = e.pow;
		d["seen_ms"] = (int64_t)e.seen_ms;
		out.push_back(d);
	}
	return out;
}

void AtyhaLister::close() {
	if (lister) {
		atyha_lister_close(lister);
		lister = nullptr;
	}
	if (ws) {
		ws_release(ws);
		ws = nullptr;
	}
	relay_ptrs.clear();
	relay_strings.clear();
}
