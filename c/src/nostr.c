/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The Nostr transport (spec section 8): one room's topic on several public
   relays at once, through any atyha_ws_backend. Publishes the messages as
   ephemeral kind-21490 events (NIP-01) signed with BIP-340 by a key drawn
   for this bus, and hands every new message of the topic over. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <secp256k1.h>
#include <secp256k1_extrakeys.h>
#include <secp256k1_schnorrsig.h>
#include <sodium.h>

#include "internal.h"
#include "atyha_crypto.h"

#define SKEW_S 60
#define SEEN_MAX 1024
#define CONNECT_TIMEOUT_MS 15000
#define RATE_LIMIT_WAIT_MS 60000
#define BACKOFF_MAX_MS 30000
#define BACKOFF_BASE_MS 2000

const char* const atyha_default_relays[] = {
    "wss://nos.lol",
    "wss://relay.primal.net",
    "wss://relay.nostr.net",
    "wss://relay.snort.social",
    "wss://nostr.mom",
    "wss://nostr.overmind.lol",
    "wss://bucket.coracle.social",
    NULL,
};

/* ------------------------------------------------------------ events */

int nj_nostr_key_new(nj_nostr_key* key)
{
    secp256k1_context* ctx;
    secp256k1_keypair kp;
    secp256k1_xonly_pubkey xpk;
    uint8_t seed[32], pk[32];
    memset(key, 0, sizeof *key);
    if (atyha_crypto_init()) return -1;
    ctx = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
    if (!ctx) return -1;
    randombytes_buf(seed, sizeof seed);
    if (!secp256k1_context_randomize(ctx, seed)) {
        secp256k1_context_destroy(ctx);
        return -1;
    }
    do randombytes_buf(key->seckey, 32);
    while (!secp256k1_keypair_create(ctx, &kp, key->seckey));
    secp256k1_keypair_xonly_pub(ctx, &xpk, NULL, &kp);
    secp256k1_xonly_pubkey_serialize(ctx, pk, &xpk);
    nj_hex(pk, 32, key->pubkey_hex);
    sodium_memzero(&kp, sizeof kp);
    key->ctx = ctx;
    return 0;
}

void nj_nostr_key_free(nj_nostr_key* key)
{
    if (key->ctx) secp256k1_context_destroy((secp256k1_context*)key->ctx);
    sodium_memzero(key->seckey, sizeof key->seckey);
    key->ctx = NULL;
}

static char* x_tags(const char* topic)
{
    nj_buf b = {0};
    nj_buf_puts(&b, "[[\"x\",");
    nj_buf_json_str(&b, topic, strlen(topic));
    nj_buf_puts(&b, "]]");
    return nj_buf_take(&b);
}

char* nj_nostr_serialize_tags(const char* pubkey_hex, int64_t created_at, int kind, const char* tags_json,
                              const char* content)
{
    nj_buf b = {0};
    nj_buf_puts(&b, "[0,\"");
    nj_buf_puts(&b, pubkey_hex);
    nj_buf_printf(&b, "\",%lld,%d,", (long long)created_at, kind);
    nj_buf_puts(&b, tags_json);
    nj_buf_putc(&b, ',');
    nj_buf_json_str(&b, content, strlen(content));
    nj_buf_putc(&b, ']');
    return nj_buf_take(&b);
}

char* nj_nostr_serialize(const char* pubkey_hex, int64_t created_at, int kind, const char* topic, const char* content)
{
    char* tags = x_tags(topic);
    char* ser;
    if (!tags) return NULL;
    ser = nj_nostr_serialize_tags(pubkey_hex, created_at, kind, tags, content);
    free(tags);
    return ser;
}

char* nj_nostr_event_tags(const nj_nostr_key* key, const char* tags_json, const char* content, int64_t created_at,
                          char id_hex[65])
{
    secp256k1_keypair kp;
    uint8_t id[32], sig[64], aux[32];
    char sig_hex[129];
    nj_buf b = {0};
    char* ser = nj_nostr_serialize_tags(key->pubkey_hex, created_at, ATYHA_KIND, tags_json, content);
    if (!ser) return NULL;
    crypto_hash_sha256(id, (const uint8_t*)ser, strlen(ser));
    free(ser);
    randombytes_buf(aux, sizeof aux);
    if (!secp256k1_keypair_create((const secp256k1_context*)key->ctx, &kp, key->seckey) ||
        !secp256k1_schnorrsig_sign32((const secp256k1_context*)key->ctx, sig, id, &kp, aux)) {
        sodium_memzero(&kp, sizeof kp);
        return NULL;
    }
    sodium_memzero(&kp, sizeof kp);
    nj_hex(id, 32, id_hex);
    nj_hex(sig, 64, sig_hex);
    nj_buf_puts(&b, "[\"EVENT\",{\"id\":\"");
    nj_buf_puts(&b, id_hex);
    nj_buf_puts(&b, "\",\"pubkey\":\"");
    nj_buf_puts(&b, key->pubkey_hex);
    nj_buf_printf(&b, "\",\"created_at\":%lld,\"kind\":%d,\"tags\":", (long long)created_at, ATYHA_KIND);
    nj_buf_puts(&b, tags_json);
    nj_buf_puts(&b, ",\"content\":");
    nj_buf_json_str(&b, content, strlen(content));
    nj_buf_puts(&b, ",\"sig\":\"");
    nj_buf_puts(&b, sig_hex);
    nj_buf_puts(&b, "\"}]");
    return nj_buf_take(&b);
}

char* nj_nostr_event(const nj_nostr_key* key, const char* topic, const char* content, int64_t created_at,
                     char id_hex[65])
{
    char* tags = x_tags(topic);
    char* text;
    if (!tags) return NULL;
    text = nj_nostr_event_tags(key, tags, content, created_at, id_hex);
    free(tags);
    return text;
}

/* -------------------------------------------------------------- pool */

enum { R_IDLE, R_CONNECTING, R_OPEN, R_RETIRED };

typedef struct relay {
    char* url;
    atyha_ws* ws;
    int state;
    int attempt;
    int64_t t_retry;
    int64_t t_connect;
    int retire;       /* blocked: restricted: auth-required: pow: */
    int rate_limited; /* the next wait is 60 s */
} relay;

typedef struct bus_ev {
    atyha_bus_event_type type;
    char* text;
    int has_id;
    char id[65];
    char pubkey[65];
    int64_t created;
    struct bus_ev* next;
} bus_ev;

/* a publish_pow waiting for its proof of work, then for the relays */
typedef struct pow_job {
    nj_miner* miner;
    struct pow_job* next;
} pow_job;

#define POW_SLICE 4096 /* hashes per poll */

typedef struct nostr_bus {
    atyha_bus base;
    atyha_ws_backend* be;
    relay* relays;
    int n;
    char topic[65];
    char sub[17];
    nj_nostr_key key;
    uint8_t seen[SEEN_MAX][32];
    int seen_n, seen_at;
    int ready;
    bus_ev *head, *tail;
    bus_ev* current;
    pow_job *jobs, *jobs_tail;
} nostr_bus;

static bus_ev* push(nostr_bus* b, atyha_bus_event_type type, char* text /* owned */)
{
    bus_ev* e = (bus_ev*)calloc(1, sizeof *e);
    if (!e) {
        free(text);
        return NULL;
    }
    e->type = type;
    e->text = text;
    if (b->tail) b->tail->next = e;
    else b->head = e;
    b->tail = e;
    return e;
}

static void logf_(nostr_bus* b, const char* url, const char* what, const char* detail)
{
    nj_buf t = {0};
    nj_buf_puts(&t, url);
    nj_buf_puts(&t, ": ");
    nj_buf_puts(&t, what);
    if (detail) nj_buf_puts(&t, detail);
    push(b, ATYHA_BUS_LOG, nj_buf_take(&t));
}

static int starts(const char* s, const char* prefix) { return !strncmp(s, prefix, strlen(prefix)); }

static void refusal(relay* r, const char* why)
{
    if (starts(why, "blocked:") || starts(why, "restricted:") || starts(why, "auth-required:") || starts(why, "pow:"))
        r->retire = 1;
    if (starts(why, "rate-limited:")) r->rate_limited = 1;
}

static int seen(nostr_bus* b, const uint8_t id[32])
{
    int i;
    for (i = 0; i < b->seen_n; i++)
        if (!memcmp(b->seen[i], id, 32)) return 1;
    return 0;
}

static void remember(nostr_bus* b, const uint8_t id[32])
{
    memcpy(b->seen[b->seen_at], id, 32);
    b->seen_at = (b->seen_at + 1) % SEEN_MAX;
    if (b->seen_n < SEEN_MAX) b->seen_n++;
}

/* the tags of an event as NIP-01 serializes them (compact, strings escaped
   as in nj_buf_json_str); NULL when a tag is not an array of strings */
static char* tags_text(const nj_value* tags)
{
    nj_buf b = {0};
    const nj_value *t, *e;
    int first_tag = 1;
    nj_buf_putc(&b, '[');
    for (t = tags->child; t; t = t->next) {
        int first = 1;
        if (t->type != NJ_ARRAY) goto fail;
        if (!first_tag) nj_buf_putc(&b, ',');
        first_tag = 0;
        nj_buf_putc(&b, '[');
        for (e = t->child; e; e = e->next) {
            if (e->type != NJ_STRING) goto fail;
            if (!first) nj_buf_putc(&b, ',');
            first = 0;
            nj_buf_json_str(&b, e->str, e->len);
        }
        nj_buf_putc(&b, ']');
    }
    nj_buf_putc(&b, ']');
    return nj_buf_take(&b);
fail:
    nj_buf_free(&b);
    return NULL;
}

/* spec 11.3 on a relay: the id is the NIP-01 hash of the event and the sig
   is BIP-340 over that id, by the pubkey. 1 when both hold. */
static int event_verified(const nostr_bus* b, const nj_value* ev, const uint8_t idb[32])
{
    const nj_value *pubkey_v = nj_get(ev, "pubkey"), *sig_v = nj_get(ev, "sig"), *created = nj_get(ev, "created_at");
    const nj_value *content = nj_get(ev, "content"), *tags = nj_get(ev, "tags");
    const secp256k1_context* ctx = (const secp256k1_context*)b->key.ctx;
    secp256k1_xonly_pubkey xpk;
    uint8_t pk[32], sig[64], h[32];
    char* tags_json;
    char* ser;
    int ok = 0;
    if (!pubkey_v || pubkey_v->type != NJ_STRING || pubkey_v->len != 64) return 0;
    if (!sig_v || sig_v->type != NJ_STRING || sig_v->len != 128) return 0;
    if (!created || created->type != NJ_NUMBER || !(created->num <= 4e9 && created->num >= -4e9)) return 0;
    if (created->num != (double)(int64_t)created->num) return 0;
    if (!content || content->type != NJ_STRING || !tags || tags->type != NJ_ARRAY) return 0;
    if (nj_unhex(pubkey_v->str, 64, pk) || nj_unhex(sig_v->str, 128, sig)) return 0;
    tags_json = tags_text(tags);
    if (!tags_json) return 0;
    /* the C serialization stops at a NUL byte: a content holding one does not verify (no directory message has one) */
    ser = nj_nostr_serialize_tags(pubkey_v->str, (int64_t)created->num, ATYHA_KIND, tags_json, content->str);
    free(tags_json);
    if (!ser) return 0;
    crypto_hash_sha256(h, (const uint8_t*)ser, strlen(ser));
    free(ser);
    if (memcmp(h, idb, 32) != 0) return 0;
    if (ctx && secp256k1_xonly_pubkey_parse(ctx, &xpk, pk) && secp256k1_schnorrsig_verify(ctx, sig, idb, 32, &xpk))
        ok = 1;
    return ok;
}

static void on_event(nostr_bus* b, const nj_value* ev)
{
    const nj_value *id, *content, *kind, *tags, *created, *pubkey, *t;
    uint8_t idb[32];
    int has_topic = 0;
    double now_s;
    if (!ev || ev->type != NJ_OBJECT) return;
    id = nj_get(ev, "id");
    content = nj_get(ev, "content");
    kind = nj_get(ev, "kind");
    if (!id || id->type != NJ_STRING || id->len != 64 || nj_unhex(id->str, 64, idb)) return;
    if (!content || content->type != NJ_STRING) return;
    if (!kind || kind->type != NJ_NUMBER || kind->num != ATYHA_KIND || seen(b, idb)) return;
    tags = nj_get(ev, "tags");
    if (!tags || tags->type != NJ_ARRAY) return;
    for (t = tags->child; t; t = t->next) {
        const nj_value* k = nj_at(t, 0);
        const nj_value* v = nj_at(t, 1);
        if (k && v && k->type == NJ_STRING && v->type == NJ_STRING && !strcmp(k->str, "x") &&
            !strcmp(v->str, b->topic))
            has_topic = 1;
    }
    if (!has_topic) return;
    created = nj_get(ev, "created_at");
    now_s = (double)time(NULL);
    if (!created || created->type != NJ_NUMBER || created->num - now_s > SKEW_S || now_s - created->num > SKEW_S) return;
    /* section 8 lets a receiver skip the signature; 11.3 requires it for the directory: check every event */
    if (!event_verified(b, ev, idb)) return;
    remember(b, idb);
    pubkey = nj_get(ev, "pubkey");
    if (pubkey && pubkey->type == NJ_STRING && !strcmp(pubkey->str, b->key.pubkey_hex)) return; /* our own */
    {
        bus_ev* e = push(b, ATYHA_BUS_MESSAGE, nj_strdup(content->str));
        if (e) {
            e->has_id = 1;
            nj_hex(idb, 32, e->id);
            if (pubkey && pubkey->type == NJ_STRING && pubkey->len == 64) {
                uint8_t pk[32];
                if (!nj_unhex(pubkey->str, 64, pk)) nj_hex(pk, 32, e->pubkey);
            }
            e->created = (int64_t)created->num;
        }
    }
}

static void drop(nostr_bus* b, relay* r, int64_t now)
{
    int64_t wait;
    if (r->ws) b->be->close(r->ws);
    r->ws = NULL;
    if (r->retire) {
        r->state = R_RETIRED;
        logf_(b, r->url, "dropped for this session", NULL);
        return;
    }
    if (r->rate_limited) {
        wait = RATE_LIMIT_WAIT_MS;
    } else {
        wait = (int64_t)BACKOFF_BASE_MS << (r->attempt < 4 ? r->attempt : 4);
        if (wait > BACKOFF_MAX_MS) wait = BACKOFF_MAX_MS;
    }
    r->rate_limited = 0;
    r->attempt++;
    r->state = R_IDLE;
    r->t_retry = now + wait;
}

static void on_text(nostr_bus* b, relay* r, const char* text, size_t len, int64_t now)
{
    nj_value* m = nj_parse(text, len);
    const char* type;
    if (!m || m->type != NJ_ARRAY || !m->child || m->child->type != NJ_STRING) {
        nj_free(m);
        return;
    }
    type = m->child->str;
    if (!strcmp(type, "EOSE")) {
        const char* sub = nj_at(m, 1) && nj_at(m, 1)->type == NJ_STRING ? nj_at(m, 1)->str : "";
        if (!strcmp(sub, b->sub)) {
            logf_(b, r->url, "subscribed", NULL);
            if (!b->ready) {
                b->ready = 1;
                push(b, ATYHA_BUS_READY, NULL);
            }
        }
    } else if (!strcmp(type, "EVENT")) {
        const nj_value* sub = nj_at(m, 1);
        if (sub && sub->type == NJ_STRING && !strcmp(sub->str, b->sub)) on_event(b, nj_at(m, 2));
    } else if (!strcmp(type, "OK")) {
        const nj_value* ok = nj_at(m, 2);
        const nj_value* why = nj_at(m, 3);
        if (ok && ok->type == NJ_FALSE) {
            const char* w = why && why->type == NJ_STRING ? why->str : "";
            logf_(b, r->url, "refused: ", w);
            refusal(r, w);
            /* rate-limited: away 60 s; blocked and the like: for the session */
            if (r->retire || r->rate_limited) drop(b, r, now);
        }
    } else if (!strcmp(type, "CLOSED")) {
        const nj_value* sub = nj_at(m, 1);
        const nj_value* why = nj_at(m, 2);
        if (sub && sub->type == NJ_STRING && !strcmp(sub->str, b->sub)) {
            const char* w = why && why->type == NJ_STRING ? why->str : "";
            logf_(b, r->url, "subscription closed: ", w);
            refusal(r, w);
            drop(b, r, now);
        }
    }
    nj_free(m);
}

static void send_req(nostr_bus* b, relay* r)
{
    nj_buf t = {0};
    nj_buf_puts(&t, "[\"REQ\",\"");
    nj_buf_puts(&t, b->sub);
    nj_buf_printf(&t, "\",{\"kinds\":[%d],\"#x\":[\"%s\"],\"since\":%lld}]", ATYHA_KIND, b->topic,
                  (long long)time(NULL) - SKEW_S);
    if (t.p) b->be->send(r->ws, t.p, t.n);
    nj_buf_free(&t);
}

static void pump_relay(nostr_bus* b, relay* r, int64_t now)
{
    atyha_ws_event ev;
    int guard = 0;
    if (r->state == R_IDLE && now >= r->t_retry) {
        r->ws = b->be->connect(b->be, r->url);
        if (!r->ws) {
            logf_(b, r->url, "cannot connect", NULL);
            drop(b, r, now);
            return;
        }
        r->state = R_CONNECTING;
        r->t_connect = now;
    }
    while (r->ws && guard++ < 256 && b->be->poll(r->ws, &ev)) {
        if (ev.type == ATYHA_WS_OPEN) {
            r->state = R_OPEN;
            r->attempt = 0;
            send_req(b, r);
        } else if (ev.type == ATYHA_WS_TEXT) {
            on_text(b, r, ev.data, ev.len, now);
        } else if (ev.type == ATYHA_WS_CLOSED) {
            logf_(b, r->url, "closed", ev.data ? (ev.data[0] ? ev.data : NULL) : NULL);
            drop(b, r, now);
        }
    }
    if (r->state == R_CONNECTING && now - r->t_connect > CONNECT_TIMEOUT_MS) {
        logf_(b, r->url, "connection timed out", NULL);
        drop(b, r, now);
    }
}

static void send_all(nostr_bus* b, const char* text)
{
    int i;
    for (i = 0; i < b->n; i++)
        if (b->relays[i].state == R_OPEN && b->relays[i].ws) b->be->send(b->relays[i].ws, text, strlen(text));
}

/* one slice of the first publish_pow job: mines, then signs and sends it */
static void jobs_step(nostr_bus* b)
{
    pow_job* j = b->jobs;
    if (!j) return;
    if (nj_miner_run(j->miner, POW_SLICE)) {
        char id[65];
        char* tags = nj_miner_tags(j->miner);
        char* text = tags ? nj_nostr_event_tags(&b->key, tags, nj_miner_content(j->miner), nj_miner_created(j->miner), id)
                          : NULL;
        free(tags);
        if (text) send_all(b, text);
        free(text);
        b->jobs = j->next;
        if (!b->jobs) b->jobs_tail = NULL;
        nj_miner_free(j->miner);
        free(j);
    }
}

static int nostr_poll(atyha_bus* base, int64_t now, atyha_bus_event* ev)
{
    nostr_bus* b = (nostr_bus*)base;
    bus_ev* e;
    int i;
    if (b->current) {
        free(b->current->text);
        free(b->current);
        b->current = NULL;
    }
    ev->id = NULL;
    ev->pubkey = NULL;
    ev->created_at = 0;
    ev->text = NULL;
    jobs_step(b);
    if (!b->head) {
        if (b->be->update) b->be->update(b->be);
        for (i = 0; i < b->n; i++)
            if (b->relays[i].state != R_RETIRED) pump_relay(b, &b->relays[i], now);
    }
    e = b->head;
    if (!e) {
        ev->type = ATYHA_BUS_NONE;
        return 0;
    }
    b->head = e->next;
    if (!b->head) b->tail = NULL;
    b->current = e;
    ev->type = e->type;
    ev->text = e->text;
    if (e->has_id) {
        ev->id = e->id;
        ev->pubkey = e->pubkey[0] ? e->pubkey : NULL;
        ev->created_at = e->created;
    }
    return 1;
}

static void nostr_publish(atyha_bus* base, const char* message, int64_t now)
{
    nostr_bus* b = (nostr_bus*)base;
    char id[65];
    char* text = nj_nostr_event(&b->key, b->topic, message, (int64_t)time(NULL), id);
    (void)now;
    if (!text) return;
    send_all(b, text);
    free(text);
}

static int nostr_publish_pow(atyha_bus* base, const char* message, int pow_bits, int64_t now)
{
    nostr_bus* b = (nostr_bus*)base;
    pow_job* j;
    (void)now;
    if (!message || pow_bits < 0) return -1;
    j = (pow_job*)calloc(1, sizeof *j);
    if (!j) return -1;
    j->miner = nj_miner_new(b->key.pubkey_hex, (int64_t)time(NULL), b->topic, message, pow_bits);
    if (!j->miner) {
        free(j);
        return -1;
    }
    if (b->jobs_tail) b->jobs_tail->next = j;
    else b->jobs = j;
    b->jobs_tail = j;
    return 0;
}

static int nostr_pow_pending(const atyha_bus* base) { return ((const nostr_bus*)base)->jobs != NULL; }

static void nostr_destroy(atyha_bus* base)
{
    nostr_bus* b = (nostr_bus*)base;
    int i;
    char close_msg[40];
    strcpy(close_msg, "[\"CLOSE\",\"");
    strcat(close_msg, b->sub);
    strcat(close_msg, "\"]");
    for (i = 0; i < b->n; i++) {
        relay* r = &b->relays[i];
        if (r->ws) {
            if (r->state == R_OPEN) b->be->send(r->ws, close_msg, strlen(close_msg));
            b->be->close(r->ws);
        }
        free(r->url);
    }
    free(b->relays);
    while (b->head) {
        bus_ev* e = b->head;
        b->head = e->next;
        free(e->text);
        free(e);
    }
    if (b->current) {
        free(b->current->text);
        free(b->current);
    }
    while (b->jobs) {
        pow_job* j = b->jobs;
        b->jobs = j->next;
        nj_miner_free(j->miner);
        free(j);
    }
    nj_nostr_key_free(&b->key);
    free(b);
}

atyha_bus* atyha_nostr_bus_open(const atyha_nostr_config* cfg, const char* topic)
{
    nostr_bus* b;
    const char* const* urls;
    int n, i;
    uint8_t sub[8];
    if (!cfg || !cfg->ws || !cfg->ws->connect || !cfg->ws->send || !cfg->ws->poll || !cfg->ws->close || !topic ||
        strlen(topic) > 64)
        return NULL;
    urls = cfg->relays ? cfg->relays : atyha_default_relays;
    if (cfg->relays) n = cfg->relay_count;
    else
        for (n = 0; urls[n]; n++) {}
    if (n <= 0) return NULL;
    b = (nostr_bus*)calloc(1, sizeof *b);
    if (!b) return NULL;
    if (nj_nostr_key_new(&b->key)) {
        free(b);
        return NULL;
    }
    b->base.publish = nostr_publish;
    b->base.poll = nostr_poll;
    b->base.destroy = nostr_destroy;
    b->base.publish_pow = nostr_publish_pow;
    b->base.pow_pending = nostr_pow_pending;
    b->be = cfg->ws;
    strcpy(b->topic, topic);
    randombytes_buf(sub, sizeof sub);
    nj_hex(sub, sizeof sub, b->sub);
    b->relays = (relay*)calloc((size_t)n, sizeof *b->relays);
    if (!b->relays) {
        nostr_destroy(&b->base);
        return NULL;
    }
    b->n = n;
    for (i = 0; i < n; i++) {
        b->relays[i].url = nj_strdup(urls[i]);
        b->relays[i].state = b->relays[i].url ? R_IDLE : R_RETIRED;
        b->relays[i].t_retry = INT64_MIN;
    }
    return &b->base;
}
