/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   atyha: join a host by a short room code over WebRTC, signalled through
   public Nostr relays, with an optional password (CPace). Protocol:
   spec/atyha-v1.md.

   This library is signalling only: it carries one SDP offer and one SDP
   answer, both complete (no trickle ICE). The program makes the peer
   connection with its own WebRTC stack.

   Everything is poll driven and single threaded: no thread is started, no
   callback runs behind the program's back (the optional log callback runs
   inside the poll that logs). Call atyha_host_poll() / atyha_joiner_poll()
   every frame or tick until they return 0. An object is used by one thread
   at a time; different objects are independent (no global state, apart
   from libsodium's one-time initialisation, which atyha does itself).

   Strings are UTF-8 and NUL-terminated. Every string an event points to
   stays valid until the next poll of the same object (or its destruction). */
#ifndef ATYHA_H
#define ATYHA_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ATYHA_VERSION "1.0.0"
#define ATYHA_PROTOCOL "atyha/1"
#define ATYHA_KIND 21490
#define ATYHA_ALPHABET "ABCDEFHJKMNPRTUVWXYZ34579"
#define ATYHA_CODE_LEN 8

/* ------------------------------------------------------------------ codes */

/* a fresh code in canonical form ("HK4M7TRW"), NUL-terminated */
void atyha_code_generate(char out[ATYHA_CODE_LEN + 1]);
/* what a person typed or pasted ("hk4m 7trw", "myapp://HK4M-7TRW") to its
   canonical form; 1 when it is a code, 0 (out = "") when it is not */
int atyha_code_parse(const char* text, char out[ATYHA_CODE_LEN + 1]);
/* "HK4M7TRW" -> "HK4M-7TRW" (anything else is copied, truncated to 9) */
void atyha_code_display(const char* code, char out[ATYHA_CODE_LEN + 2]);
/* the room's Nostr topic, 64 lowercase hex characters */
void atyha_topic(const char* app, const char* code, char out[65]);

/* a monotonic clock in milliseconds, for programs without one at hand; any
   monotonic millisecond clock may be passed to the polls instead */
int64_t atyha_now_ms(void);

/* -------------------------------------------------------------- ICE list */

/* an RTCIceServer: urls ("stun:host:port", "turn:host:port?transport=udp"),
   and the TURN user and credential, or NULL */
typedef struct atyha_ice_server {
    const char* const* urls;
    int url_count;
    const char* username;
    const char* credential;
} atyha_ice_server;

/* one URL of an ICE server in libdatachannel's form, with the user and the
   credential inside ("turn:user:pass@host:port?transport=udp", both
   percent-encoded); returns the length it needs (snprintf-like), writes at
   most cap bytes including the NUL */
size_t atyha_ice_url_libdatachannel(const atyha_ice_server* server, int url_index, char* out, size_t cap);

/* ------------------------------------------------------ the bus (section 8) */

/* What a session needs of a transport: publish a message (the JSON text of
   spec section 6) to every other member of the topic, and hand over what
   they publish. The Nostr relay pool is one (atyha_nostr_bus_open), the
   in-memory hub another (tests); a program may write its own. */
typedef enum atyha_bus_event_type {
    ATYHA_BUS_NONE = 0,
    ATYHA_BUS_READY,   /* subscribed somewhere: what is published now is heard (once) */
    ATYHA_BUS_MESSAGE, /* text: a message another member published */
    ATYHA_BUS_LOG      /* text: something for the log */
} atyha_bus_event_type;

typedef struct atyha_bus_event {
    atyha_bus_event_type type;
    const char* text; /* valid until the next poll of the bus */
    /* for a MESSAGE, when the bus knows them (section 11 needs them):
       the event's id (64 hex characters), its author's pubkey (64 hex) and
       its created_at (seconds). NULL and 0 otherwise. Valid until the next
       poll of the bus. */
    const char* id;
    const char* pubkey;
    int64_t created_at;
} atyha_bus_event;

typedef struct atyha_bus atyha_bus;
struct atyha_bus {
    void (*publish)(atyha_bus* bus, const char* message, int64_t now_ms);
    /* 1 and *ev filled when something happened, 0 otherwise. Also drives the
       work of publish_pow (mining) a bounded amount per call. */
    int (*poll)(atyha_bus* bus, int64_t now_ms, atyha_bus_event* ev);
    /* unsubscribes and frees (pending publish_pow work is dropped) */
    void (*destroy)(atyha_bus* bus);
    /* optional (NULL when the bus cannot): publishes message with a proof of
       work of pow_bits leading zero bits (NIP-13, section 11.3). The work is
       done in the bus's polls, a bounded amount at a time, then the event is
       sent. 0 queued, -1 refused. */
    int (*publish_pow)(atyha_bus* bus, const char* message, int pow_bits, int64_t now_ms);
    /* optional (NULL when the bus cannot): 1 while publish_pow work is not
       yet sent */
    int (*pow_pending)(const atyha_bus* bus);
};

/* opens a bus for one topic; the sessions call it once */
typedef atyha_bus* (*atyha_bus_open_fn)(void* user, const char* topic);

/* the in-memory hub: every bus opened on one hub hears the others of its
   topic (delivered at their next poll). For tests. */
typedef struct atyha_memory_hub atyha_memory_hub;
atyha_memory_hub* atyha_memory_hub_create(void);
/* only once every bus of the hub is destroyed */
void atyha_memory_hub_destroy(atyha_memory_hub* hub);
/* an atyha_bus_open_fn; user is the hub */
atyha_bus* atyha_memory_bus_open(void* hub, const char* topic);

/* ------------------------------------------------ WebSocket backends (8) */

/* One WebSocket connection of a backend. The Nostr pool asks a backend for
   connections, sends text frames on them and polls each for what happened.
   Backends: atyha_curl.h (libcurl, native), atyha_emscripten.h (the
   browser's WebSocket), or the program's own. */
typedef struct atyha_ws atyha_ws;

typedef enum atyha_ws_event_type {
    ATYHA_WS_NONE = 0,
    ATYHA_WS_OPEN,  /* the connection is up: text can be sent */
    ATYHA_WS_TEXT,  /* a whole text message: data, len (binary ones are dropped) */
    ATYHA_WS_CLOSED /* closed or failed (data: a reason, or NULL); no event after it */
} atyha_ws_event_type;

typedef struct atyha_ws_event {
    atyha_ws_event_type type;
    const char* data; /* valid until the next poll of this connection */
    size_t len;
} atyha_ws_event;

typedef struct atyha_ws_backend atyha_ws_backend;
struct atyha_ws_backend {
    /* starts connecting to url (wss://...); NULL when it cannot even start */
    atyha_ws* (*connect)(atyha_ws_backend* backend, const char* url);
    /* queues one text message; 0 queued, -1 the connection is not usable */
    int (*send)(atyha_ws* ws, const char* text, size_t len);
    /* 1 and *ev filled when something happened, 0 otherwise */
    int (*poll)(atyha_ws* ws, atyha_ws_event* ev);
    /* closes (politely when it can) and frees the connection */
    void (*close)(atyha_ws* ws);
    /* optional: drives the backend once per pool poll, before the polls */
    void (*update)(atyha_ws_backend* backend);
};

/* ------------------------------------------------- the Nostr bus (section 8) */

/* the relays of spec section 8, NULL-terminated */
extern const char* const atyha_default_relays[];

typedef struct atyha_nostr_config {
    atyha_ws_backend* ws;      /* required; the program keeps it alive longer than the bus */
    const char* const* relays;  /* NULL: atyha_default_relays */
    int relay_count;            /* when relays is set */
} atyha_nostr_config;

/* a bus over Nostr relays (spec 8) with a fresh secp256k1 key; copies what
   it needs of the config. NULL on a bad config or out of memory. */
atyha_bus* atyha_nostr_bus_open(const atyha_nostr_config* config, const char* topic);

/* ------------------------------------------------------------- sessions */

typedef enum atyha_error {
    ATYHA_OK = 0,
    ATYHA_ERR_BAD_CODE,       /* not a room code */
    ATYHA_ERR_NO_RELAY,       /* no relay could be reached in 10 s */
    ATYHA_ERR_NO_ROOM,        /* nobody hosts that code (no pake by the deadline) */
    ATYHA_ERR_WRONG_PASSWORD, /* a host answered, but the password differs */
    ATYHA_ERR_REJECTED,       /* the host's application refused: reason */
    ATYHA_ERR_NO_ANSWER,      /* the host did not answer the offer by the deadline */
    ATYHA_ERR_CANCELLED       /* atyha_joiner_cancel */
} atyha_error;

/* "bad_code", "no_relay", ... (the TS JoinError codes); "ok" for ATYHA_OK */
const char* atyha_error_name(atyha_error error);

typedef enum atyha_event_type {
    ATYHA_EV_NONE = 0,
    /* host: the room is reachable (a relay confirmed the subscription) */
    ATYHA_EV_OPEN,
    /* host: a joiner with the right code and password sent its offer: sdp,
       meta (its JSON object, or NULL), attempt (pass it to
       atyha_host_answer / atyha_host_reject), joiner (its peer id) */
    ATYHA_EV_OFFER,
    /* joiner: the host answered and the password is right: make the peer
       connection (with ice when ice_count > 0, else your own servers), wait
       for ICE gathering to complete, then atyha_joiner_set_offer. meta is
       the host's JSON object or NULL. */
    ATYHA_EV_NEED_OFFER,
    /* joiner: the host's answer sdp; the joiner is done */
    ATYHA_EV_ANSWER,
    /* joiner: the join failed: error, reason (the host's text for
       ATYHA_ERR_REJECTED, a sentence otherwise); the joiner is done */
    ATYHA_EV_ERROR,
    /* either: a line for the log (text) */
    ATYHA_EV_LOG
} atyha_event_type;

typedef struct atyha_event {
    atyha_event_type type;
    const char* sdp;
    const char* meta;
    const char* attempt;
    const char* joiner;
    const atyha_ice_server* ice;
    int ice_count;
    const char* ice_json; /* the host's "ice" array as JSON, or NULL */
    atyha_error error;
    const char* reason;
    const char* text;
} atyha_event;

/* Where the session's messages travel. Exactly one of: bus_open (a custom
   bus, such as atyha_memory_bus_open), or ws (the Nostr relays, through
   that WebSocket backend). */
typedef struct atyha_transport {
    atyha_bus_open_fn bus_open;
    void* bus_user;
    atyha_ws_backend* ws;
    const char* const* relays; /* for ws; NULL: atyha_default_relays */
    int relay_count;
} atyha_transport;

/* ---- host (spec 7.2) ---- */

typedef struct atyha_host_config {
    const char* app;      /* required: 1..64 bytes */
    const char* code;     /* NULL: a fresh one; else typed or canonical */
    const char* password; /* NULL or "": the code alone opens the room */
    const char* meta;     /* NULL, or a JSON object (at most 2048 bytes) sent to every joiner */
    const atyha_ice_server* ice; /* sent to joiners so they use the same STUN/TURN */
    int ice_count;
    int hello_budget;     /* hellos answered per 60 s; 0: 20 */
    atyha_transport transport;
} atyha_host_config;

typedef struct atyha_host atyha_host;

/* NULL when the config is wrong (no app, bad code, meta not an object...)
   or out of memory; the config is copied */
atyha_host* atyha_host_create(const atyha_host_config* config);
/* the canonical code ("HK4M7TRW"); atyha_code_display for people */
const char* atyha_host_code(const atyha_host* host);
int atyha_host_is_open(const atyha_host* host);
int atyha_host_poll(atyha_host* host, int64_t now_ms, atyha_event* ev);
/* the reply to an ATYHA_EV_OFFER, whenever the program has it (an answer
   SDP with every candidate, or a refusal the joiner is shown). 0 sent; -1
   unknown or expired attempt, or already replied. The reply is sent at once
   and again to every repeat of the same offer. */
int atyha_host_answer(atyha_host* host, const char* attempt, const char* sdp);
int atyha_host_reject(atyha_host* host, const char* attempt, const char* reason);
/* closes the room (unsubscribes) and frees */
void atyha_host_destroy(atyha_host* host);

/* ---- joiner (spec 7.1) ---- */

typedef struct atyha_join_config {
    const char* app;      /* required */
    const char* code;     /* as typed */
    const char* password; /* NULL or "" */
    const char* meta;     /* NULL, or a JSON object sent with the offer */
    int timeout_ms;       /* 0: 25000, the deadline for the pake and for the answer */
    atyha_transport transport;
} atyha_join_config;

typedef struct atyha_joiner atyha_joiner;

/* NULL only on a missing app or transport, or out of memory: a bad code is
   reported by the first poll (ATYHA_ERR_BAD_CODE) */
atyha_joiner* atyha_joiner_create(const atyha_join_config* config);
int atyha_joiner_poll(atyha_joiner* joiner, int64_t now_ms, atyha_event* ev);
/* the complete offer SDP, after ATYHA_EV_NEED_OFFER; 0 ok, -1 not now */
int atyha_joiner_set_offer(atyha_joiner* joiner, const char* sdp);
/* the next poll reports ATYHA_ERR_CANCELLED (unless it already finished) */
void atyha_joiner_cancel(atyha_joiner* joiner);
/* 1 once ANSWER or ERROR was reported */
int atyha_joiner_done(const atyha_joiner* joiner);
void atyha_joiner_destroy(atyha_joiner* joiner);

/* ------------------------------------------------- directory (spec 11) */

/* a listed room, as the lister shows it. name is UTF-8, NUL-terminated. */
typedef struct atyha_room_entry {
    char code[ATYHA_CODE_LEN + 1]; /* canonical */
    char name[129];
    int n;
    int max;
    int pw;          /* 1 when the room has a password */
    int pow;         /* the leading zero bits of the room's event id */
    int64_t seen_ms; /* the lister's clock (as passed to the poll) of its last room */
} atyha_room_entry;

typedef struct atyha_lister atyha_lister;

/* A lister of the directory of app: subscribes through open (the same
   kind of function as the sessions' bus_open) on the directory topic and
   keeps the rooms it hears. NULL on a bad app, or when open fails.
   min_pow <= 0: 16 bits; min_pow > 40: NULL (spec 11.3). Destroy with
   atyha_lister_close. */
atyha_lister* atyha_lister_open(const char* app, atyha_bus_open_fn open, void* user, int min_pow);
/* hears what came, expires the entries (75 s after their last room), sends
   ls when subscribed and every 20 s. now_ms: the lister's clock, in ms since
   the Unix epoch (the wall clock): created_at of a directory event must be
   within 60 s of it (11.5). Not atyha_now_ms(), which is monotonic. */
void atyha_lister_poll(atyha_lister* l, int64_t now_ms);
/* the list as it is at now_ms (expired entries are dropped first; the clock
   never goes back): the number of entries, and the entry at index (sorted
   by code, 0 up to count); get returns 1 ok, 0 out of range */
size_t atyha_lister_count(atyha_lister* l, int64_t now_ms);
int atyha_lister_get(atyha_lister* l, int64_t now_ms, size_t index, atyha_room_entry* out);
void atyha_lister_close(atyha_lister* l);

/* Lists the host's room in the directory of its app (until atyha_host_destroy,
   which publishes its gone). Works before or after the room opens; announced
   on the next poll once the directory is subscribed (every 30 s, and when name,
   n or max change). name: NULL or "" for none, else UTF-8 of at most 32 code
   points with no control character. max: 1..255 (required). n: 0..max.
   pw: nonzero when the room has a password, and pow: the proof of work in
   bits, 1..40 (18 is the usual), are those of the first call; later calls
   ignore them (they are still range checked). After atyha_host_unlist the
   change is kept for atyha_host_relist and nothing is published. Returns 0
   when set, and -1 when a value is out of range or invalid: nothing changes
   then. */
int atyha_host_set_listing(atyha_host* h, const char* name, int n, int max, int pw, int pow);
/* Stops listing the room and keeps it open: joining by code still works.
   Never blocks: its gone (best effort) is mined and sent by the next polls of
   the host, then the directory subscription closes. Nothing happens when the
   room is not listed. */
void atyha_host_unlist(atyha_host* h);
/* Lists a room that is not listed, whether it was before or never was, with
   the values of atyha_host_set_listing (pw and pow are set again). Each
   listing is a new directory subscription with a new key. Returns 0 when
   listed, and -1 when a value is out of range or invalid, or when the room is
   listed already (use atyha_host_set_listing, or unlist first): nothing
   changes then. */
int atyha_host_list(atyha_host* h, const char* name, int n, int max, int pw, int pow);
/* atyha_host_list with the values of the last listing, changes made since by
   atyha_host_set_listing included. 0 when listed (or listed already, where
   nothing happens); -1 when the host never had a listing. */
int atyha_host_relist(atyha_host* h);
/* 1 when the room is listed now, or will be once it opens */
int atyha_host_is_listed(const atyha_host* h);

/* the leading zero bits of a directory event id (64 hex characters); -1
   when id_hex is not 64 hex characters */
int atyha_pow_bits(const char* id_hex);
/* the directory topic of app, 64 lowercase hex characters (spec 11.1) */
void atyha_dir_topic(const char* app, char out[65]);

#ifdef __cplusplus
}
#endif

#endif
