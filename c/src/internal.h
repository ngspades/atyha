/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   Internal helpers shared by the sources: a growable buffer, a strict JSON
   parser and writer, hex. Not installed. */
#ifndef ATYHA_INTERNAL_H
#define ATYHA_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "atyha.h"

/* ---- growable byte buffer (always NUL-terminated when p != NULL) ---- */
typedef struct nj_buf {
    char* p;
    size_t n, cap;
    int oom;
} nj_buf;

void nj_buf_reserve(nj_buf* b, size_t more);
void nj_buf_put(nj_buf* b, const void* data, size_t len);
void nj_buf_puts(nj_buf* b, const char* s);
void nj_buf_putc(nj_buf* b, char c);
void nj_buf_printf(nj_buf* b, const char* fmt, ...);
/* a JSON string literal of s (NIP-01 escaping: \" \\ \b \f \n \r \t, other
   bytes below 0x20 as \u00xx, everything else verbatim) */
void nj_buf_json_str(nj_buf* b, const char* s, size_t len);
/* hands the bytes over (the caller frees); "" when empty or out of memory */
char* nj_buf_take(nj_buf* b);
void nj_buf_free(nj_buf* b);

char* nj_strdup(const char* s);
void nj_hex(const uint8_t* in, size_t len, char* out); /* out: 2*len+1 */
int nj_unhex(const char* in, size_t len, uint8_t* out); /* 0 ok, -1 not hex (len chars -> len/2 bytes) */

/* ---- strict JSON (RFC 8259) ---- */
typedef enum nj_type { NJ_NULL, NJ_FALSE, NJ_TRUE, NJ_NUMBER, NJ_STRING, NJ_ARRAY, NJ_OBJECT } nj_type;

typedef struct nj_value nj_value;
struct nj_value {
    nj_type type;
    const char* raw; /* the value's text in the source */
    size_t raw_len;
    char* str;       /* STRING: decoded, NUL-terminated */
    size_t len;
    double num;      /* NUMBER */
    nj_value* child; /* ARRAY elements, OBJECT members */
    nj_value* next;
    size_t count;
    char* key;       /* when a member of an object */
    size_t key_len;
};

/* NULL when text is not exactly one JSON value (UTF-8 checked, depth <= 64) */
nj_value* nj_parse(const char* text, size_t len);
void nj_free(nj_value* v);
/* the member named key (the last one when repeated), or NULL */
nj_value* nj_get(const nj_value* obj, const char* key);
nj_value* nj_at(const nj_value* arr, size_t index);
/* a STRING member, or NULL */
const char* nj_get_str(const nj_value* obj, const char* key);
/* 1 when text is one JSON object */
int nj_is_object_text(const char* text);

/* ---- nostr events (nostr.c), exposed for the tests ---- */
typedef struct nj_nostr_key {
    uint8_t seckey[32];
    char pubkey_hex[65];
    void* ctx; /* secp256k1_context* */
} nj_nostr_key;

int nj_nostr_key_new(nj_nostr_key* key);
void nj_nostr_key_free(nj_nostr_key* key);
/* the ["EVENT", {...}] text of a kind-21490 event; also its id (hex) */
char* nj_nostr_event(const nj_nostr_key* key, const char* topic, const char* content, int64_t created_at,
                     char id_hex[65]);
/* the NIP-01 serialization [0,pubkey,created_at,kind,tags,content] */
char* nj_nostr_serialize(const char* pubkey_hex, int64_t created_at, int kind, const char* topic, const char* content);
/* the same with the tags given as their JSON text (e.g. the x and nonce tags) */
char* nj_nostr_serialize_tags(const char* pubkey_hex, int64_t created_at, int kind, const char* tags_json,
                              const char* content);
/* nj_nostr_event with the tags given as their JSON text */
char* nj_nostr_event_tags(const nj_nostr_key* key, const char* tags_json, const char* content, int64_t created_at,
                          char id_hex[65]);

/* ---- proof of work (NIP-13, spec 11.3), pow.c ---- */
/* the leading zero bits of a 32-byte event id */
int nj_pow_bits(const uint8_t id[32]);
/* A search for the smallest counter from `nonce` whose id (of the event
   [0,pubkey,created_at,kind,[["x",topic],["nonce","<counter>","<target>"]],content])
   has at least target leading zero bits. Budgeted: nj_miner_run does at most
   `budget` hashes per call. */
typedef struct nj_miner nj_miner;
nj_miner* nj_miner_new(const char* pubkey_hex, int64_t created_at, const char* topic, const char* content, int target);
void nj_miner_free(nj_miner* m);
/* 1 found (nonce, id, tags valid), 0 not yet */
int nj_miner_run(nj_miner* m, int budget);
/* searches on from the next counter (after a found one, for another id) */
void nj_miner_skip(nj_miner* m);
uint64_t nj_miner_nonce(const nj_miner* m);
const uint8_t* nj_miner_id(const nj_miner* m);
int64_t nj_miner_created(const nj_miner* m);
const char* nj_miner_content(const nj_miner* m);
const char* nj_miner_pubkey(const nj_miner* m);
/* the tags JSON of the current counter: [["x",topic],["nonce","<counter>","<target>"]] (malloc'd) */
char* nj_miner_tags(const nj_miner* m);

/* ---- the directory's messages (spec 11.2), directory.c ---- */
enum { NJ_DM_NONE, NJ_DM_ROOM, NJ_DM_GONE, NJ_DM_LS };
typedef struct nj_dmsg {
    int type;
    char code[ATYHA_CODE_LEN + 1];
    char name[129];
    size_t name_len;
    int n, max, pw;
} nj_dmsg;
/* 0 when text is a valid directory message (fields checked as spec 11.2
   says), -1 otherwise */
int nj_dir_parse(const char* text, nj_dmsg* m);

/* ---- sessions and the directory share these (session.c, directory.c) ---- */
/* opens a bus of the transport on topic (NULL: none is configured) */
atyha_bus* nj_open_transport(const atyha_transport* tr, const char* topic);

/* the subscription of a listing that ended, open until its gone is sent */
typedef struct nj_leaving {
    atyha_bus* bus;
    int64_t since;
    struct nj_leaving* next;
} nj_leaving;

/* a host's listing in the directory (spec 11.4); all zero is "never listed" */
typedef struct nj_listing {
    int on;         /* listed (once the room is open) */
    int known;      /* the values below were set: kept while the room is not listed */
    char* name;
    int n, max, pw, pow;
    atyha_bus* bus; /* the directory subscription, open while the room is */
    int ready;      /* the subscription is up */
    int room_sent;  /* a room (announce or answer) was published */
    int64_t last_room;
    int ann_valid;  /* the announced values, to see a change */
    char* ann_name;
    int ann_n, ann_max, ann_pw;
    int ls_pending;
    int64_t ls_at;
    nj_leaving* leaving;
} nj_listing;

/* 0 ok; -1 when a value is out of range (nothing changes), spec 11.4.
   fresh: a new listing, which also takes pw and pow and is listed */
int nj_listing_configure(nj_listing* L, const char* name, int n, int max, int pw, int pow, int fresh);
/* once per poll of the host: opens the subscription when the room is open,
   reads it (ls), announces */
void nj_listing_tick(nj_listing* L, const atyha_transport* tr, const char* app, const char* code, int room_open,
                     int64_t now);
/* ends the listing and keeps its values: the gone is sent and the subscription
   closed by the next ticks */
void nj_listing_unlist(nj_listing* L, const char* code, int64_t now);
/* the room closes: publishes gone (best effort, waits a short while for the
   proof of work) and closes the subscriptions */
void nj_listing_close(nj_listing* L, const char* code);
void nj_listing_free(nj_listing* L);

#endif
