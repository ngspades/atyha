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

#endif
