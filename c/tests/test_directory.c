/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The directory (spec section 11): the vectors (topic, proof of work), the
   message rules, the lister's entry rules (on a scripted bus, with injected
   clocks), and the host's listing end to end on the in-memory hub. Uses
   8 bits of proof of work so that it runs in a moment. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sodium.h>

#include "internal.h"
#include "atyha.h"
#include "atyha_crypto.h"

static int failures, checks;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(cond)) {                                                                                                 \
            failures++;                                                                                                \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

static char* read_file(const char* path, size_t* len)
{
    FILE* f = fopen(path, "rb");
    char* text;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    text = (char*)malloc((size_t)n + 1);
    if (!text) {
        fclose(f);
        return NULL;
    }
    if (fread(text, 1, (size_t)n, f) != (size_t)n) {
        free(text);
        fclose(f);
        return NULL;
    }
    text[n] = 0;
    fclose(f);
    *len = (size_t)n;
    return text;
}

static const char* sval(const nj_value* o, const char* k)
{
    const nj_value* v = nj_get(o, k);
    return v && v->type == NJ_STRING ? v->str : "";
}

/* ------------------------------------------------------ scripted bus */

typedef struct script_ev {
    char* text;
    int has_id;
    char id[65];
    char pubkey[65];
    int64_t created;
    struct script_ev* next;
} script_ev;

typedef struct script_bus {
    atyha_bus base;
    int ready;
    int destroyed;
    script_ev *head, *tail, *current;
    int ls_count;
    char topic[65];
} script_bus;

static void script_free_ev(script_ev* e)
{
    free(e->text);
    free(e);
}

static int script_poll(atyha_bus* b, int64_t now, atyha_bus_event* ev)
{
    script_bus* s = (script_bus*)b;
    (void)now;
    if (s->current) {
        script_free_ev(s->current);
        s->current = NULL;
    }
    ev->id = NULL;
    ev->pubkey = NULL;
    ev->created_at = 0;
    ev->text = NULL;
    if (!s->ready) {
        s->ready = 1;
        ev->type = ATYHA_BUS_READY;
        return 1;
    }
    if (!s->head) {
        ev->type = ATYHA_BUS_NONE;
        return 0;
    }
    s->current = s->head;
    s->head = s->head->next;
    if (!s->head) s->tail = NULL;
    ev->type = ATYHA_BUS_MESSAGE;
    ev->text = s->current->text;
    if (s->current->has_id) {
        ev->id = s->current->id;
        ev->pubkey = s->current->pubkey;
        ev->created_at = s->current->created;
    }
    return 1;
}

static void script_publish(atyha_bus* b, const char* message, int64_t now)
{
    script_bus* s = (script_bus*)b;
    (void)now;
    if (!strcmp(message, "{\"v\":1,\"t\":\"ls\"}")) s->ls_count++;
}

static void script_destroy(atyha_bus* b) { ((script_bus*)b)->destroyed = 1; }

static void script_init(script_bus* s, const char* app)
{
    memset(s, 0, sizeof *s);
    s->base.poll = script_poll;
    s->base.publish = script_publish;
    s->base.destroy = script_destroy;
    atyha_dir_topic(app, s->topic);
}

static atyha_bus* script_open(void* user, const char* topic)
{
    script_bus* s = (script_bus*)user;
    if (strcmp(topic, s->topic)) return NULL;
    return &s->base;
}

static void make_pubkey(int seed, char out[65])
{
    uint8_t k[32];
    int i;
    for (i = 0; i < 32; i++) k[i] = (uint8_t)(seed * 31 + i * 13 + 1);
    k[0] = (uint8_t)(seed * 31 + 1);
    nj_hex(k, 32, out);
}

/* a directory event as a bus would deliver it: mined to bits (exactly when
   exact), with the author pubkey and created_at */
static void feed_ex(script_bus* s, const char* json, int seed, int bits, int exact, int64_t created)
{
    char pk[65];
    nj_miner* m;
    script_ev* e;
    make_pubkey(seed, pk);
    m = nj_miner_new(pk, created, s->topic, json, bits);
    if (!m) return;
    for (;;) {
        if (!nj_miner_run(m, 1 << 16)) continue;
        if (!exact || nj_pow_bits(nj_miner_id(m)) == bits) break;
        nj_miner_skip(m);
    }
    e = (script_ev*)calloc(1, sizeof *e);
    e->text = nj_strdup(json);
    e->has_id = 1;
    nj_hex(nj_miner_id(m), 32, e->id);
    memcpy(e->pubkey, pk, 65);
    e->created = created;
    if (s->tail) s->tail->next = e;
    else s->head = e;
    s->tail = e;
    nj_miner_free(m);
}

static void feed(script_bus* s, const char* json, int seed) { feed_ex(s, json, seed, 8, 0, (int64_t)time(NULL)); }

static void script_clear(script_bus* s)
{
    while (s->head) {
        script_ev* e = s->head;
        s->head = e->next;
        script_free_ev(e);
    }
    s->tail = NULL;
}

/* the entry of the lister with this code, or -1 */
static int find_entry(const atyha_lister* l, const char* code)
{
    size_t i;
    atyha_room_entry e;
    for (i = 0; i < atyha_lister_count(l); i++) {
        if (atyha_lister_get(l, i, &e) && !strcmp(e.code, code)) return (int)i;
    }
    return -1;
}

static void room_json(char* out, size_t cap, const char* code, const char* name, int n, int max, int pw)
{
    snprintf(out, cap, "{\"v\":1,\"t\":\"room\",\"code\":\"%s\",\"name\":\"%s\",\"n\":%d,\"max\":%d,\"pw\":%s}", code,
             name, n, max, pw ? "true" : "false");
}

static void gone_json(char* out, size_t cap, const char* code)
{
    snprintf(out, cap, "{\"v\":1,\"t\":\"gone\",\"code\":\"%s\"}", code);
}

/* the i-th canonical code (8 symbols of the alphabet, distinct per i < 25^8) */
static void code_of(int i, char out[9])
{
    static const char* alpha = ATYHA_ALPHABET;
    int k;
    for (k = 7; k >= 0; k--) {
        out[k] = alpha[i % 25];
        i /= 25;
    }
    out[8] = 0;
}

/* ------------------------------------------------------------ vectors */

static void test_vectors(const char* path)
{
    size_t len;
    char* text = read_file(path, &len);
    nj_value *root, *d, *pow, *below, *msgs;
    char topic[65], ser_tags[256], pk[65], id_hex[65];
    const char* app;
    int64_t created;
    uint8_t id[32];
    nj_miner* m;
    uint64_t want_nonce;

    if (!text) {
        printf("cannot read %s\n", path);
        failures++;
        return;
    }
    root = nj_parse(text, len);
    d = root ? nj_get(root, "directory") : NULL;
    CHECK(d != NULL, "directory section");
    if (!d) {
        free(text);
        nj_free(root);
        return;
    }
    app = sval(d, "app");
    atyha_dir_topic(app, topic);
    CHECK(!strcmp(topic, sval(d, "dirtopic")), "dir topic %s, want %s", topic, sval(d, "dirtopic"));
    msgs = nj_get(d, "messages");
    CHECK(msgs && msgs->type == NJ_ARRAY, "messages");

    pow = nj_get(d, "pow");
    strcpy(pk, sval(pow, "pubkey"));
    created = (int64_t)nj_get(pow, "created_at")->num;
    want_nonce = (uint64_t)nj_get(pow, "nonce")->num;
    CHECK(strcmp(sval(pow, "pubkey"), "") != 0, "pow pubkey");
    {
        /* the room of the vector: its content, and the event id from its tags */
        const char* content;
        CHECK(nj_at(msgs, 0) && nj_at(msgs, 0)->type == NJ_STRING, "messages[0] is a string");
        content = nj_at(msgs, 0)->str;
        CHECK(!strcmp(content, sval(pow, "content")), "pow content is messages[0]");
        CHECK(!nj_unhex(sval(pow, "id"), 64, id) && nj_pow_bits(id) == 16, "vector pow id has 16 bits");
        snprintf(ser_tags, sizeof ser_tags, "[[\"x\",\"%s\"],[\"nonce\",\"%llu\",\"16\"]]", topic,
                 (unsigned long long)want_nonce);
        {
            char* ser = nj_nostr_serialize_tags(pk, created, ATYHA_KIND, ser_tags, content);
            uint8_t h[32];
            char hex[65];
            crypto_hash_sha256(h, (const uint8_t*)ser, strlen(ser));
            nj_hex(h, 32, hex);
            CHECK(!strcmp(hex, sval(pow, "id")), "pow id from the serialization: %s, want %s", hex, sval(pow, "id"));
            free(ser);
        }
        /* mining: the smallest counter from 0 with 16 bits */
        m = nj_miner_new(pk, created, topic, content, 16);
        CHECK(m != NULL, "miner");
        if (m) {
            int guard = 0;
            while (!nj_miner_run(m, 4096) && guard++ < 100000) {}
            CHECK(nj_miner_nonce(m) == want_nonce, "mined nonce %llu, want %llu",
                  (unsigned long long)nj_miner_nonce(m), (unsigned long long)want_nonce);
            nj_hex(nj_miner_id(m), 32, id_hex);
            CHECK(!strcmp(id_hex, sval(pow, "id")), "mined id %s, want %s", id_hex, sval(pow, "id"));
            CHECK(atyha_pow_bits(id_hex) == 16, "mined id has 16 bits");
            nj_miner_free(m);
        }
    }

    below = nj_get(d, "pow_below");
    CHECK(below != NULL, "pow_below");
    if (below) {
        int bits;
        /* the same event with nonce 0 (the vector gives its tags and id) */
        char* ser;
        uint8_t h[32];
        char hex[65];
        const char* content = nj_at(msgs, 0)->str;
        snprintf(ser_tags, sizeof ser_tags, "[[\"x\",\"%s\"],[\"nonce\",\"0\",\"16\"]]", topic);
        ser = nj_nostr_serialize_tags(pk, created, ATYHA_KIND, ser_tags, content);
        crypto_hash_sha256(h, (const uint8_t*)ser, strlen(ser));
        free(ser);
        nj_hex(h, 32, hex);
        CHECK(!strcmp(hex, sval(below, "id")), "pow_below id %s, want %s", hex, sval(below, "id"));
        bits = atyha_pow_bits(sval(below, "id"));
        CHECK(bits == (int)nj_get(below, "bits")->num && bits == 1, "pow_below bits %d", bits);
        CHECK(bits < 16, "pow_below is below the lister minimum");
    }
    CHECK(atyha_pow_bits("zz") == -1, "pow_bits of a bad id");
    CHECK(atyha_pow_bits("0000000000000000000000000000000000000000000000000000000000000000") == 256,
          "pow_bits of zeros");
    CHECK(atyha_pow_bits("0000000000000000000000000000000000000000000000000000000000000001") == 255,
          "pow_bits of a one");
    nj_free(root);
    free(text);
}

/* ---------------------------------------------------------- messages */

static void test_messages(void)
{
    static const char* ok[] = {
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"Sala do Gustavo\",\"n\":1,\"max\":2,\"pw\":false}",
        "{\"pw\":true,\"max\":255,\"n\":0,\"name\":\"\",\"code\":\"HK4M7TRW\",\"t\":\"room\",\"v\":1,\"x\":{}}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"n\":2,\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"a\\u00e7\\u00e3o\",\"n\":2,\"max\":4,\"pw\":false}",
        "{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M7TRW\"}",
        "{\"v\":1,\"t\":\"ls\"}",
        "{\"v\":1,\"t\":\"ls\",\"extra\":[1,2]}",
    };
    static const char* bad[] = {
        "{\"v\":2,\"t\":\"ls\"}",
        "{\"v\":\"1\",\"t\":\"ls\"}",
        "{\"t\":\"ls\"}",
        "{\"v\":1,\"t\":\"hello\"}",
        "{\"v\":1}",
        "{\"v\":1,\"t\":\"gone\",\"code\":\"hk4m7trw\"}",
        "{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M-7TRW\"}",
        "{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M7TRI\"}",
        "{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M7TR\"}",
        "{\"v\":1,\"t\":\"gone\"}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"a\\u0001b\",\"n\":1,\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"a\\nb\",\"n\":1,\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"n\":1,\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"n\":1,\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":5,\"n\":1,\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":3,\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":-1,\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":1.5,\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":\"1\",\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":0,\"max\":0,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":0,\"max\":256,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":0,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":1,\"max\":2}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\",\"name\":\"x\",\"n\":1,\"max\":2,\"pw\":\"false\"}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"hk4m7trw\",\"name\":\"x\",\"n\":1,\"max\":2,\"pw\":false}",
        "{\"v\":1,\"t\":\"room\",\"code\":\"HK4M7TRW\"",
        "[1,2]",
        "\"room\"",
    };
    size_t i;
    nj_dmsg m;
    for (i = 0; i < sizeof ok / sizeof ok[0]; i++) {
        int r = nj_dir_parse(ok[i], &m);
        CHECK(r == 0, "valid message rejected: %s", ok[i]);
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int r = nj_dir_parse(bad[i], &m);
        CHECK(r != 0, "invalid message accepted: %s", bad[i]);
    }
    CHECK(nj_dir_parse(ok[0], &m) == 0 && m.type == NJ_DM_ROOM && m.n == 1 && m.max == 2 && m.pw == 0 &&
              !strcmp(m.code, "HK4M7TRW") && !strcmp(m.name, "Sala do Gustavo"),
          "room fields");
    CHECK(nj_dir_parse(ok[1], &m) == 0 && m.pw == 1 && m.max == 255 && m.name_len == 0, "room fields (order, pw)");
    CHECK(nj_dir_parse(ok[4], &m) == 0 && m.type == NJ_DM_GONE, "gone");
    CHECK(nj_dir_parse(ok[5], &m) == 0 && m.type == NJ_DM_LS, "ls");
}

/* ------------------------------------------------------ lister rules */

#define T0 1000000 /* the lister's clock, ms */

static void test_lister(void)
{
    script_bus s;
    atyha_lister* l;
    char code[9], json[512], code2[9];
    int i, k;
    atyha_room_entry e;
    script_init(&s, "ngspades");
    l = atyha_lister_open("ngspades", script_open, &s, 8);
    CHECK(l != NULL, "lister open");
    if (!l) return;

    /* ls once subscribed, then every 20 s */
    atyha_lister_poll(l, T0);
    CHECK(s.ready && s.ls_count == 1, "ls sent on ready (%d)", s.ls_count);
    atyha_lister_poll(l, T0 + 19999);
    CHECK(s.ls_count == 1, "no second ls before 20 s");
    atyha_lister_poll(l, T0 + 20000);
    CHECK(s.ls_count == 2, "ls again at 20 s (%d)", s.ls_count);

    /* first seen wins; gone only from the same pubkey */
    room_json(json, sizeof json, "HK4M7TRW", "a", 1, 2, 0);
    feed(&s, json, 1);
    room_json(json, sizeof json, "HK4M7TRW", "b", 2, 2, 1);
    feed(&s, json, 2);
    gone_json(json, sizeof json, "HK4M7TRW");
    feed(&s, json, 2);
    atyha_lister_poll(l, T0 + 20100);
    CHECK(atyha_lister_count(l) == 1, "one entry for the code (%zu)", atyha_lister_count(l));
    CHECK(atyha_lister_get(l, 0, &e) && !strcmp(e.name, "a") && e.n == 1 && e.pw == 0,
          "first seen wins (name %s)", e.name);
    CHECK(e.pow >= 8 && e.seen_ms == T0 + 20100, "pow %d, seen %lld", e.pow, (long long)e.seen_ms);
    gone_json(json, sizeof json, "HK4M7TRW");
    feed(&s, json, 1);
    atyha_lister_poll(l, T0 + 20200);
    CHECK(atyha_lister_count(l) == 0, "gone from the same pubkey removes it");

    /* the same pubkey replaces its entry */
    room_json(json, sizeof json, "HK4M7TRW", "a", 1, 2, 0);
    feed(&s, json, 1);
    atyha_lister_poll(l, T0 + 21000);
    room_json(json, sizeof json, "HK4M7TRW", "a2", 2, 2, 1);
    feed(&s, json, 1);
    atyha_lister_poll(l, T0 + 21100);
    CHECK(atyha_lister_count(l) == 1 && atyha_lister_get(l, 0, &e) && !strcmp(e.name, "a2") && e.n == 2 && e.pw == 1,
          "same pubkey replaces its entry");

    /* expiry: 75 s after its last room */
    atyha_lister_poll(l, T0 + 21100 + 74999);
    CHECK(atyha_lister_count(l) == 1, "still listed at 74.9 s");
    atyha_lister_poll(l, T0 + 21100 + 75000);
    CHECK(atyha_lister_count(l) == 0, "expired at 75 s");

    /* a room refreshed keeps its entry */
    room_json(json, sizeof json, "HK4M7TRW", "a", 1, 2, 0);
    feed(&s, json, 1);
    atyha_lister_poll(l, T0 + 30000);
    atyha_lister_poll(l, T0 + 60000);
    room_json(json, sizeof json, "HK4M7TRW", "a", 1, 2, 0);
    feed(&s, json, 1);
    atyha_lister_poll(l, T0 + 60100);
    atyha_lister_poll(l, T0 + 60100 + 74999);
    CHECK(atyha_lister_count(l) == 1, "refreshed entry lives 75 s from the refresh");
    atyha_lister_poll(l, T0 + 60100 + 75000);
    CHECK(atyha_lister_count(l) == 0, "and then expires");

    /* minimum pow: 7 bits is below 8 */
    script_clear(&s);
    room_json(json, sizeof json, "HK4M7TRW", "low", 1, 2, 0);
    feed_ex(&s, json, 3, 7, 1, (int64_t)time(NULL));
    atyha_lister_poll(l, T0 + 90000);
    CHECK(atyha_lister_count(l) == 0, "below the minimum pow is ignored");

    /* clock skew: 60 s is the limit */
    room_json(json, sizeof json, "HK4M7TRW", "old", 1, 2, 0);
    feed_ex(&s, json, 3, 8, 0, (int64_t)time(NULL) - 61);
    atyha_lister_poll(l, T0 + 90100);
    CHECK(atyha_lister_count(l) == 0, "created 61 s ago is ignored");
    feed_ex(&s, json, 3, 8, 0, (int64_t)time(NULL) + 61);
    atyha_lister_poll(l, T0 + 90150);
    CHECK(atyha_lister_count(l) == 0, "created 61 s ahead is ignored");

    /* 4 entries per pubkey */
    for (i = 0; i < 5; i++) {
        code_of(100 + i, code);
        room_json(json, sizeof json, code, "many", 1, 2, 0);
        feed(&s, json, 4);
    }
    atyha_lister_poll(l, T0 + 91000);
    CHECK(atyha_lister_count(l) == 4, "at most 4 per pubkey (%zu)", atyha_lister_count(l));
    atyha_lister_poll(l, T0 + 200000); /* let them all expire */
    CHECK(atyha_lister_count(l) == 0, "all expired");

    /* 256 entries, then eviction by pow */
    script_clear(&s);
    for (k = 0; k < 64; k++) {
        for (i = 0; i < 4; i++) {
            code_of(1000 + k * 4 + i, code);
            room_json(json, sizeof json, code, "full", 1, 2, 0);
            feed(&s, json, 10 + k);
        }
    }
    atyha_lister_poll(l, T0 + 300000);
    CHECK(atyha_lister_count(l) == 256, "256 entries (%zu)", atyha_lister_count(l));
    {
        int min = 256;
        size_t j;
        int at_min = 0;
        for (j = 0; j < atyha_lister_count(l); j++) {
            atyha_lister_get(l, j, &e);
            if (e.pow < min) min = e.pow;
        }
        for (j = 0; j < atyha_lister_count(l); j++) {
            atyha_lister_get(l, j, &e);
            if (e.pow == min) at_min++;
        }
        CHECK(min >= 8 && min <= 11, "the minimum pow of the full list (%d) is low enough for the test", min);
        /* a newcomer with more bits than the minimum evicts one of the minimum */
        code_of(5000, code);
        room_json(json, sizeof json, code, "strong", 1, 2, 0);
        feed_ex(&s, json, 200, 12, 0, (int64_t)time(NULL));
        atyha_lister_poll(l, T0 + 300100);
        CHECK(atyha_lister_count(l) == 256, "still 256 after the eviction");
        CHECK(find_entry(l, code) >= 0, "the newcomer with 12 bits is listed");
        {
            int n_min = 0;
            for (j = 0; j < atyha_lister_count(l); j++) {
                atyha_lister_get(l, j, &e);
                if (e.pow == min) n_min++;
            }
            CHECK(n_min == at_min - 1, "one entry of the minimum was evicted (%d -> %d)", at_min, n_min);
        }
        /* a newcomer with exactly the minimum (after the eviction) is ignored */
        {
            int new_min = 256;
            code_of(5001, code2);
            for (j = 0; j < atyha_lister_count(l); j++) {
                atyha_lister_get(l, j, &e);
                if (e.pow < new_min) new_min = e.pow;
            }
            room_json(json, sizeof json, code2, "equal", 1, 2, 0);
            feed_ex(&s, json, 201, new_min, 1, (int64_t)time(NULL));
            atyha_lister_poll(l, T0 + 300200);
            CHECK(find_entry(l, code2) < 0, "a newcomer with no more bits than the minimum is ignored");
            CHECK(atyha_lister_count(l) == 256, "still 256 (%zu)", atyha_lister_count(l));
        }
    }
    atyha_lister_close(l);
    CHECK(s.destroyed, "the lister closes its bus");
    script_clear(&s);
    if (s.current) script_free_ev(s.current);
    s.current = NULL;
}

/* ---------------------------------------------- the host, end to end */

typedef struct observer {
    int rooms, gones, ls_seen, bad_pow;
    char last_code[9];
    int64_t last_room_at;
    int64_t room_at[32];
    int room_n;
} observer;

static void observe(atyha_bus* b, observer* o, int64_t now)
{
    atyha_bus_event ev;
    int i;
    for (i = 0; i < 64 && b->poll(b, now, &ev); i++) {
        nj_dmsg m;
        if (ev.type != ATYHA_BUS_MESSAGE || !ev.text) continue;
        if (nj_dir_parse(ev.text, &m)) continue;
        if (m.type == NJ_DM_ROOM || m.type == NJ_DM_GONE) {
            if (!ev.id || atyha_pow_bits(ev.id) < 8) o->bad_pow++;
        }
        if (m.type == NJ_DM_ROOM) {
            o->rooms++;
            strcpy(o->last_code, m.code);
            o->last_room_at = now;
            if (o->room_n < 32) o->room_at[o->room_n++] = now;
        } else if (m.type == NJ_DM_GONE) {
            o->gones++;
        } else if (m.type == NJ_DM_LS) {
            o->ls_seen++;
        }
    }
}

static atyha_host* make_listed_host(atyha_memory_hub* hub, int listed)
{
    atyha_host_config hc;
    atyha_host* h;
    memset(&hc, 0, sizeof hc);
    hc.app = "ngspades";
    hc.password = "";
    hc.transport.bus_open = atyha_memory_bus_open;
    hc.transport.bus_user = hub;
    h = atyha_host_create(&hc);
    if (h && listed) atyha_host_set_listing(h, "Sala do Gustavo", 1, 2, 0, 8);
    return h;
}

static void test_end_to_end(void)
{
    atyha_memory_hub* hub = atyha_memory_hub_create();
    atyha_lister* l;
    atyha_host* h;
    observer o;
    atyha_bus* obs;
    atyha_room_entry e;
    char dt[65], code[ATYHA_CODE_LEN + 1];
    int64_t now;
    int i;

    CHECK(hub != NULL, "hub");
    if (!hub) return;
    atyha_dir_topic("ngspades", dt);
    memset(&o, 0, sizeof o);
    obs = atyha_memory_bus_open(hub, dt);
    l = atyha_lister_open("ngspades", atyha_memory_bus_open, hub, 8);
    CHECK(l != NULL, "lister open on the hub");
    h = make_listed_host(hub, 1);
    CHECK(h != NULL, "listed host");
    if (!h) return;
    strcpy(code, atyha_host_code(h));

    /* the host opens, announces; the lister sees it */
    now = 5000;
    for (i = 0; i < 100; i++, now += 20) {
        atyha_event ev;
        while (atyha_host_poll(h, now, &ev)) {}
        atyha_lister_poll(l, now);
        observe(obs, &o, now);
    }
    CHECK(atyha_lister_count(l) == 1, "the listed room is in the lister (%zu)", atyha_lister_count(l));
    CHECK(atyha_lister_get(l, 0, &e) && !strcmp(e.code, code) && !strcmp(e.name, "Sala do Gustavo") && e.n == 1 &&
              e.max == 2 && e.pw == 0 && e.pow >= 8,
          "the entry has the host's values");
    CHECK(o.bad_pow == 0 && o.rooms >= 1, "rooms seen on the wire with pow (%d)", o.rooms);
    CHECK(o.gones == 0, "no gone while the room is open");

    /* a change is announced on the next poll */
    atyha_host_set_listing(h, "Sala do Gustavo", 2, 2, 1, 8);
    for (i = 0; i < 50; i++, now += 20) {
        atyha_event ev;
        while (atyha_host_poll(h, now, &ev)) {}
        atyha_lister_poll(l, now);
        observe(obs, &o, now);
    }
    CHECK(atyha_lister_count(l) == 1 && atyha_lister_get(l, 0, &e) && e.n == 2 && e.pw == 1,
          "the change reaches the lister (n %d pw %d)", atyha_lister_count(l) ? e.n : -1,
          atyha_lister_count(l) ? e.pw : -1);

    /* the room closes: gone reaches the lister and the observer */
    atyha_host_destroy(h);
    atyha_lister_poll(l, now);
    observe(obs, &o, now);
    CHECK(o.gones >= 1, "gone is published on destroy (%d)", o.gones);
    CHECK(atyha_lister_count(l) == 0, "the room disappears after close (%zu)", atyha_lister_count(l));

    /* an unlisted host is not in the directory */
    h = make_listed_host(hub, 0);
    if (h) {
        int rooms_before = o.rooms;
        for (i = 0; i < 100; i++, now += 20) {
            atyha_event ev;
            while (atyha_host_poll(h, now, &ev)) {}
            atyha_lister_poll(l, now);
            observe(obs, &o, now);
        }
        CHECK(o.rooms == rooms_before && atyha_lister_count(l) == 0, "an unlisted room is not announced");
        atyha_host_destroy(h);
    }

    atyha_lister_close(l);
    obs->destroy(obs);
    atyha_memory_hub_destroy(hub);
}

/* ------------------------------------------- ls answer and the 10 s rule */

static void test_ls_rule(void)
{
    atyha_memory_hub* hub = atyha_memory_hub_create();
    atyha_host* h;
    observer o;
    atyha_bus* obs;
    char dt[65];
    int64_t now = 0;
    int i;
    int rooms_at_11 = 0, rooms_at_16 = 0, rooms_at_24 = 0;

    if (!hub) return;
    atyha_dir_topic("ngspades", dt);
    memset(&o, 0, sizeof o);
    obs = atyha_memory_bus_open(hub, dt);
    h = make_listed_host(hub, 1);
    if (!h) {
        obs->destroy(obs);
        atyha_memory_hub_destroy(hub);
        return;
    }
    /* the first announce, then the observer asks at 11 s, 16 s and 24 s */
    for (i = 0; i <= 1400; i++, now += 20) {
        atyha_event ev;
        if (now == 11000) {
            obs->publish(obs, "{\"v\":1,\"t\":\"ls\"}", now);
            rooms_at_11 = o.rooms;
        }
        if (now == 16000) {
            rooms_at_16 = o.rooms;
            obs->publish(obs, "{\"v\":1,\"t\":\"ls\"}", now);
        }
        if (now == 24000) {
            rooms_at_24 = o.rooms;
            obs->publish(obs, "{\"v\":1,\"t\":\"ls\"}", now);
        }
        while (atyha_host_poll(h, now, &ev)) {}
        observe(obs, &o, now);
    }
    CHECK(o.rooms > rooms_at_11 && o.room_at[1] > 11000 && o.room_at[1] <= 13000,
          "ls at 11 s answered by 13 s (rooms %d)", o.rooms);
    CHECK(rooms_at_24 - rooms_at_16 == 0, "ls at 16 s is not answered (10 s after the room at ~12 s)");
    CHECK(o.rooms > rooms_at_24 && o.room_at[o.room_n - 1] > 24000 && o.room_at[o.room_n - 1] <= 26000,
          "ls at 24 s answered by 26 s");
    atyha_host_destroy(h);
    obs->destroy(obs);
    atyha_memory_hub_destroy(hub);
}

/* ------------------------------------- the Nostr bus, a fake relay */

/* the connections of a fake relay: a REQ gets its EOSE, an EVENT goes to the
   other connections with a subscription, wrapped for their sub id */
struct atyha_ws {
    int pending_open;
    int has_sub;
    char sub[64];
    char* inbox[32];
    int inbox_n;
    char* current;
    struct atyha_ws* next;
};

static atyha_ws* fake_conns;
static char last_event[4096];

static atyha_ws* fake_connect(atyha_ws_backend* be, const char* url)
{
    atyha_ws* c;
    (void)be;
    (void)url;
    c = (atyha_ws*)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->pending_open = 1;
    c->next = fake_conns;
    fake_conns = c;
    return c;
}

static void inbox_push(atyha_ws* c, const char* text)
{
    if (c->inbox_n < 32) c->inbox[c->inbox_n++] = nj_strdup(text);
}

static int fake_send(atyha_ws* c, const char* text, size_t len)
{
    atyha_ws* o;
    if (!strncmp(text, "[\"REQ\",\"", 8)) {
        const char* q = strchr(text + 8, '"');
        size_t n = q ? (size_t)(q - (text + 8)) : 0;
        char eose[128];
        if (n >= sizeof c->sub) return -1;
        memcpy(c->sub, text + 8, n);
        c->sub[n] = 0;
        c->has_sub = 1;
        snprintf(eose, sizeof eose, "[\"EOSE\",\"%s\"]", c->sub);
        inbox_push(c, eose);
    } else if (!strncmp(text, "[\"EVENT\",", 9)) {
        char wrapped[4200];
        size_t body = len - 10; /* the {...} between ["EVENT", and the closing ] */
        if (len < 11 || len - 10 >= sizeof last_event) return -1;
        memcpy(last_event, text + 9, body);
        last_event[body] = 0;
        for (o = fake_conns; o; o = o->next) {
            if (o == c || !o->has_sub) continue;
            snprintf(wrapped, sizeof wrapped, "[\"EVENT\",\"%s\",%s]", o->sub, last_event);
            inbox_push(o, wrapped);
        }
    }
    return 0;
}

static int fake_poll(atyha_ws* c, atyha_ws_event* ev)
{
    if (c->pending_open) {
        c->pending_open = 0;
        ev->type = ATYHA_WS_OPEN;
        ev->data = NULL;
        ev->len = 0;
        return 1;
    }
    if (c->inbox_n == 0) return 0;
    free(c->current);
    c->current = c->inbox[0];
    memmove(c->inbox, c->inbox + 1, (size_t)(c->inbox_n - 1) * sizeof c->inbox[0]);
    c->inbox_n--;
    ev->type = ATYHA_WS_TEXT;
    ev->data = c->current;
    ev->len = strlen(c->current);
    return 1;
}

static void fake_close(atyha_ws* c)
{
    atyha_ws** pc;
    int i;
    for (pc = &fake_conns; *pc; pc = &(*pc)->next)
        if (*pc == c) {
            *pc = c->next;
            break;
        }
    for (i = 0; i < c->inbox_n; i++) free(c->inbox[i]);
    free(c->current);
    free(c);
}

static void test_nostr_pow(void)
{
    static const char* relays[] = {"wss://one.test", "wss://two.test"};
    atyha_ws_backend be;
    atyha_nostr_config cfg;
    atyha_bus *a, *b;
    char dt[65], content[160], pk[65], id_hex[65], want[65];
    int i, got = 0;
    int64_t now = 1000;
    nj_value* ev;
    uint8_t h[32];
    char* ser;

    memset(&be, 0, sizeof be);
    be.connect = fake_connect;
    be.send = fake_send;
    be.poll = fake_poll;
    be.close = fake_close;
    memset(&cfg, 0, sizeof cfg);
    cfg.ws = &be;
    cfg.relays = relays;
    cfg.relay_count = 2;
    atyha_dir_topic("ngspades", dt);
    a = atyha_nostr_bus_open(&cfg, dt);
    b = atyha_nostr_bus_open(&cfg, dt);
    CHECK(a && b, "nostr buses");
    if (!a || !b) return;
    CHECK(a->publish_pow != NULL && a->pow_pending != NULL, "nostr bus has publish_pow");

    for (i = 0; i < 20; i++, now += 10) {
        atyha_bus_event e;
        a->poll(a, now, &e);
        b->poll(b, now, &e);
    }
    snprintf(content, sizeof content, "{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M7TRW\"}");
    CHECK(a->publish_pow(a, content, 8, now) == 0, "publish_pow queued");
    CHECK(a->pow_pending(a), "pow pending after the queue");
    for (i = 0; i < 2000 && a->pow_pending(a); i++) {
        atyha_bus_event e;
        a->poll(a, now, &e);
    }
    CHECK(!a->pow_pending(a), "pow sent");
    CHECK(last_event[0] != 0, "an event went to the relays");
    ev = nj_parse(last_event, strlen(last_event));
    if (ev && ev->type == NJ_OBJECT) {
        const nj_value* tags = nj_get(ev, "tags");
        const nj_value* nonce = nj_at(tags, 1);
        const nj_value* id = nj_get(ev, "id");
        CHECK(nonce && nonce->type == NJ_ARRAY && !strcmp(nj_at(nonce, 0)->str, "nonce") &&
                  !strcmp(nj_at(nonce, 2)->str, "8"),
              "the event carries a nonce tag with target 8");
        /* the id is the NIP-01 hash of the serialization, with 8 bits */
        {
            char* raw = (char*)malloc(tags->raw_len + 1);
            if (raw) {
                memcpy(raw, tags->raw, tags->raw_len);
                raw[tags->raw_len] = 0;
                ser = nj_nostr_serialize_tags(nj_get_str(ev, "pubkey"), (int64_t)nj_get(ev, "created_at")->num,
                                              ATYHA_KIND, raw, content);
                if (ser) {
                    crypto_hash_sha256(h, (const uint8_t*)ser, strlen(ser));
                    nj_hex(h, 32, want);
                    CHECK(!strcmp(want, id->str), "event id is the hash of its serialization");
                    free(ser);
                }
                free(raw);
            }
        }
        CHECK(atyha_pow_bits(id->str) >= 8, "the event id has 8 bits");
    } else {
        CHECK(0, "the sent event parses");
    }
    nj_free(ev);

    /* the other bus hears it with its id, pubkey and created_at */
    for (i = 0; i < 20 && !got; i++, now += 10) {
        atyha_bus_event e;
        while (b->poll(b, now, &e)) {
            if (e.type == ATYHA_BUS_MESSAGE && e.text && !strcmp(e.text, content)) {
                got = 1;
                CHECK(e.id && atyha_pow_bits(e.id) >= 8, "the message carries its id with pow");
                CHECK(e.pubkey && strlen(e.pubkey) == 64 && e.created_at > 0, "pubkey and created_at");
                strcpy(id_hex, e.id ? e.id : "");
                strcpy(pk, e.pubkey ? e.pubkey : "");
            }
        }
    }
    CHECK(got, "the other bus hears the event");
    CHECK(!got || (strcmp(pk, "") != 0), "pubkey copied");
    a->destroy(a);
    b->destroy(b);
    CHECK(fake_conns == NULL, "the fake relay connections are closed");
}

int main(int argc, char** argv)
{
    if (atyha_crypto_init()) return 2;
    if (argc < 2) {
        printf("usage: test_directory vectors/atyha-v1.json\n");
        return 2;
    }
    test_vectors(argv[1]);
    test_messages();
    test_lister();
    test_end_to_end();
    test_ls_rule();
    test_nostr_pow();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
