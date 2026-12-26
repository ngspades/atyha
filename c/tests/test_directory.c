/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The directory (spec section 11): the test vectors (directory.parse,
   listing_valid, listing_invalid, scenarios, and the proof of work), the
   message rules, the lister's entry rules (on a scripted bus, with injected
   clocks), the host's listing end to end on the in-memory hub, and the relay
   rules (id and signature) on a fake relay. Uses 8 bits of proof of work
   where mined, so that it runs in a moment. */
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

static int num_of(const nj_value* o, const char* k)
{
    const nj_value* v = nj_get(o, k);
    return v && v->type == NJ_NUMBER ? (int)v->num : -1000000;
}

static size_t arr_len(const nj_value* a)
{
    size_t n = 0;
    const nj_value* c;
    if (!a || a->type != NJ_ARRAY) return 0;
    for (c = a->child; c; c = c->next) n++;
    return n;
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
    int64_t clock; /* the clock of the test, ms: feed() makes created_at from it */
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

static void script_append(script_bus* s, script_ev* e)
{
    if (s->tail) s->tail->next = e;
    else s->head = e;
    s->tail = e;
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
   exact), with the author pubkey and created_at (seconds, from the clock) */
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
    script_append(s, e);
    nj_miner_free(m);
}

/* a mined event now (created_at = the clock of the test) */
static void feed(script_bus* s, const char* json, int seed) { feed_ex(s, json, seed, 8, 0, s->clock / 1000); }

/* an event with the given id (64 hex), pubkey and created_at, as delivered */
static void queue_raw(script_bus* s, const char* text, const char* pubkey, const char id[65], int64_t created)
{
    script_ev* e = (script_ev*)calloc(1, sizeof *e);
    e->text = nj_strdup(text);
    e->has_id = 1;
    memcpy(e->id, id, 65);
    memcpy(e->pubkey, pubkey, 65);
    e->created = created;
    script_append(s, e);
}

/* a 64-hex id with exactly bits leading zero bits (the scripted bus does not
   check ids: the lister counts the bits of the id it is given) */
static void id_with_bits(int bits, char out[65])
{
    uint8_t id[32];
    int i;
    for (i = 0; i < 32; i++) id[i] = 0x5a;
    for (i = 0; i < bits / 8; i++) id[i] = 0;
    id[bits / 8] = (uint8_t)(0x80 >> (bits % 8));
    nj_hex(id, 32, out);
}

static void script_clear(script_bus* s)
{
    while (s->head) {
        script_ev* e = s->head;
        s->head = e->next;
        script_free_ev(e);
    }
    s->tail = NULL;
}

/* the entry of the lister with this code at now, or -1 */
static int find_entry(atyha_lister* l, int64_t now, const char* code)
{
    size_t i, n = atyha_lister_count(l, now);
    atyha_room_entry e;
    for (i = 0; i < n; i++) {
        if (atyha_lister_get(l, now, i, &e) && !strcmp(e.code, code)) return (int)i;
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

static void test_pow_vectors(const nj_value* root)
{
    nj_value *d, *pow, *below, *msgs;
    char topic[65], ser_tags[256], pk[65], id_hex[65];
    const char* app;
    int64_t created;
    uint8_t id[32];
    nj_miner* m;
    uint64_t want_nonce;

    d = root ? nj_get((nj_value*)root, "directory") : NULL;
    CHECK(d != NULL, "directory section");
    if (!d) return;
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
        CHECK(bits == num_of(below, "bits") && bits == 1, "pow_below bits %d", bits);
        CHECK(bits < 16, "pow_below is below the lister minimum");
    }
    CHECK(atyha_pow_bits("zz") == -1, "pow_bits of a bad id");
    CHECK(atyha_pow_bits("0000000000000000000000000000000000000000000000000000000000000000") == 256,
          "pow_bits of zeros");
    CHECK(atyha_pow_bits("0000000000000000000000000000000000000000000000000000000000000001") == 255,
          "pow_bits of a one");
}

/* directory.parse: every message is valid or invalid as the vector says */
static void test_parse_vectors(const nj_value* root)
{
    const nj_value* d = nj_get((nj_value*)root, "directory");
    const nj_value* list = nj_get(d, "parse");
    const nj_value* it;
    size_t i = 0;
    CHECK(list && list->type == NJ_ARRAY, "directory.parse");
    for (it = list ? list->child : NULL; it; it = it->next, i++) {
        nj_dmsg m;
        const char* text = sval(it, "text");
        const nj_value* valid = nj_get(it, "valid");
        int got = nj_dir_parse(text, &m) == 0;
        CHECK(valid && valid->type == (got ? NJ_TRUE : NJ_FALSE), "parse[%zu] (%s): valid is %s", i,
              sval(it, "note"), got ? "accepted" : "rejected");
    }
    CHECK(i == 52, "52 parse cases (%zu)", i);
}

/* directory.listing_valid and listing_invalid through atyha_host_set_listing */
static atyha_host* make_listed_host(atyha_memory_hub* hub, int listed);

static void test_listing_vectors(const nj_value* root, atyha_memory_hub* hub)
{
    const nj_value* d = nj_get((nj_value*)root, "directory");
    static const char* sets[] = {"listing_valid", "listing_invalid"};
    int set;
    for (set = 0; set < 2; set++) {
        const nj_value* list = nj_get(d, sets[set]);
        const nj_value* it;
        size_t i = 0;
        CHECK(list && list->type == NJ_ARRAY, "directory.%s", sets[set]);
        for (it = list ? list->child : NULL; it; it = it->next, i++) {
            atyha_host* h = make_listed_host(hub, 0);
            int want_ok = set == 0;
            int r;
            CHECK(h != NULL, "host for %s[%zu]", sets[set], i);
            if (!h) continue;
            r = atyha_host_set_listing(h, sval(it, "name"), num_of(it, "players"), num_of(it, "max"), 0,
                                       num_of(it, "pow"));
            CHECK((r == 0) == want_ok, "%s[%zu] (%s): returned %d, want %s", sets[set], i, sval(it, "note"), r,
                  want_ok ? "0" : "-1");
            atyha_host_destroy(h);
        }
    }
}

/* directory.scenarios: the lister with a scripted bus and injected clocks */

/* the events of a scenario are delivered at their at, with created_at =
   floor(at / 1000) + offset, and the proof of work they carry */
static void queue_event(script_bus* s, const nj_value* ev, int64_t at)
{
    char id[65];
    id_with_bits(num_of(ev, "pow"), id);
    queue_raw(s, sval(ev, "text"), sval(ev, "pubkey"), id, at / 1000 + num_of(ev, "offset"));
}

static void check_rooms(atyha_lister* l, int64_t at, const nj_value* rooms, const char* sname, size_t ci)
{
    size_t count = atyha_lister_count(l, at), want = arr_len(rooms), i;
    atyha_room_entry e;
    CHECK(count == want, "%s, check %zu at %lld: %zu rooms, want %zu", sname, ci, (long long)at, count, want);
    for (i = 0; i < want && i < count; i++) {
        const nj_value* w = nj_at(rooms, i);
        int ok;
        if (!atyha_lister_get(l, at, i, &e)) {
            CHECK(0, "%s, check %zu: no entry %zu", sname, ci, i);
            break;
        }
        ok = !strcmp(e.code, sval(w, "code")) && (!nj_get(w, "name") || !strcmp(e.name, sval(w, "name"))) &&
             e.n == num_of(w, "players") && e.max == num_of(w, "max") &&
             e.pw == (nj_get(w, "password") && nj_get(w, "password")->type == NJ_TRUE) &&
             e.pow == num_of(w, "pow");
        CHECK(ok, "%s, check %zu at %lld: room %zu is %s n %d max %d pw %d pow %d; want %s players %d max %d "
                  "password %d pow %d",
              sname, ci, (long long)at, i, e.code, e.n, e.max, e.pw, e.pow, sval(w, "code"), num_of(w, "players"),
              num_of(w, "max"), nj_get(w, "password") && nj_get(w, "password")->type == NJ_TRUE, num_of(w, "pow"));
    }
}

static void run_scenario(const nj_value* sc)
{
    const char* sname = sval(sc, "name");
    const nj_value* events = nj_get(sc, "events");
    const nj_value* check_list = nj_get(sc, "checks");
    size_t nev = arr_len(events), ci = 0, ei = 0;
    const nj_value* c;
    script_bus s;
    atyha_lister* l;
    script_init(&s, "ngspades");
    l = atyha_lister_open("ngspades", script_open, &s, num_of(sc, "min_pow"));
    CHECK(l != NULL, "%s: lister open", sname);
    if (!l) return;
    CHECK(arr_len(check_list) > 0, "%s: has checks", sname);
    for (c = check_list ? check_list->child : NULL; c; c = c->next, ci++) {
        int64_t at = num_of(c, "at");
        const nj_value* ev;
        size_t count;
        /* deliver the events up to the check, each batch with its own time */
        while (ei < nev && (ev = nj_at(events, ei)) && num_of(ev, "at") <= at) {
            int64_t t = num_of(ev, "at");
            while (ei < nev && (ev = nj_at(events, ei)) && num_of(ev, "at") == t) {
                queue_event(&s, ev, t);
                ei++;
            }
            s.clock = t;
            atyha_lister_poll(l, t);
        }
        s.clock = at;
        atyha_lister_poll(l, at);
        if (nj_get(c, "count")) {
            count = atyha_lister_count(l, at);
            CHECK(count == (size_t)num_of(c, "count"), "%s, check %zu at %lld: count %zu, want %d", sname, ci,
                  (long long)at, count, num_of(c, "count"));
        }
        if (nj_get(c, "rooms")) check_rooms(l, at, nj_get(c, "rooms"), sname, ci);
        if (nj_get(c, "has") || nj_get(c, "missing")) {
            const nj_value* a;
            for (a = nj_get(c, "has") ? nj_get(c, "has")->child : NULL; a; a = a->next) {
                CHECK(find_entry(l, at, a->str) >= 0, "%s, check %zu: %s should be listed", sname, ci, a->str);
            }
            for (a = nj_get(c, "missing") ? nj_get(c, "missing")->child : NULL; a; a = a->next) {
                CHECK(find_entry(l, at, a->str) < 0, "%s, check %zu: %s should not be listed", sname, ci, a->str);
            }
        }
    }
    atyha_lister_close(l);
    CHECK(s.destroyed, "%s: the lister closes its bus", sname);
    script_clear(&s);
    if (s.current) script_free_ev(s.current);
    s.current = NULL;
}

static void test_scenarios(const nj_value* root)
{
    const nj_value* d = nj_get((nj_value*)root, "directory");
    const nj_value* list = nj_get(d, "scenarios");
    const nj_value* sc;
    int n = 0;
    CHECK(list && list->type == NJ_ARRAY, "directory.scenarios");
    for (sc = list ? list->child : NULL; sc; sc = sc->next) {
        run_scenario(sc);
        n++;
    }
    CHECK(n == 16, "16 scenarios (%d)", n);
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

#define T0 1000000 /* the lister's clock, ms (a whole second) */

/* delivers what is queued at t (the clock of the test is t) */
static void tick(script_bus* s, atyha_lister* l, int64_t t)
{
    s->clock = t;
    atyha_lister_poll(l, t);
}

static void test_lister(void)
{
    script_bus s;
    atyha_lister* l;
    char code[9], json[512], code2[9];
    int i, k;
    atyha_room_entry e;
    int64_t t;
    script_init(&s, "ngspades");
    l = atyha_lister_open("ngspades", script_open, &s, 8);
    CHECK(l != NULL, "lister open");
    if (!l) return;
    CHECK(atyha_lister_open("ngspades", script_open, &s, 41) == NULL, "min_pow 41 is refused");

    /* ls once subscribed, then every 20 s */
    tick(&s, l, T0);
    CHECK(s.ready && s.ls_count == 1, "ls sent on ready (%d)", s.ls_count);
    tick(&s, l, T0 + 19999);
    CHECK(s.ls_count == 1, "no second ls before 20 s");
    tick(&s, l, T0 + 20000);
    CHECK(s.ls_count == 2, "ls again at 20 s (%d)", s.ls_count);

    /* first seen wins; gone only from the same pubkey */
    t = T0 + 20100;
    s.clock = t;
    room_json(json, sizeof json, "HK4M7TRW", "a", 1, 2, 0);
    feed(&s, json, 1);
    room_json(json, sizeof json, "HK4M7TRW", "b", 2, 2, 1);
    feed(&s, json, 2);
    gone_json(json, sizeof json, "HK4M7TRW");
    feed(&s, json, 2);
    tick(&s, l, t);
    CHECK(atyha_lister_count(l, t) == 1, "one entry for the code (%zu)", atyha_lister_count(l, t));
    CHECK(atyha_lister_get(l, t, 0, &e) && !strcmp(e.name, "a") && e.n == 1 && e.pw == 0,
          "first seen wins (name %s)", e.name);
    CHECK(e.pow >= 8 && e.seen_ms == t, "pow %d, seen %lld", e.pow, (long long)e.seen_ms);
    t = T0 + 20200;
    s.clock = t;
    gone_json(json, sizeof json, "HK4M7TRW");
    feed(&s, json, 1);
    tick(&s, l, t);
    CHECK(atyha_lister_count(l, t) == 0, "gone from the same pubkey removes it");

    /* the same pubkey replaces its entry */
    t = T0 + 21000;
    s.clock = t;
    room_json(json, sizeof json, "HK4M7TRW", "a", 1, 2, 0);
    feed(&s, json, 1);
    tick(&s, l, t);
    t = T0 + 21100;
    s.clock = t;
    room_json(json, sizeof json, "HK4M7TRW", "a2", 2, 2, 1);
    feed(&s, json, 1);
    tick(&s, l, t);
    CHECK(atyha_lister_count(l, t) == 1 && atyha_lister_get(l, t, 0, &e) && !strcmp(e.name, "a2") && e.n == 2 &&
              e.pw == 1,
          "same pubkey replaces its entry");

    /* expiry: 75 s after its last room */
    CHECK(atyha_lister_count(l, T0 + 21100 + 74999) == 1, "still listed at 74.9 s");
    CHECK(atyha_lister_count(l, T0 + 21100 + 75000) == 0, "expired at 75 s");

    /* a room refreshed keeps its entry (the clock only moves forward: later times from here) */
    t = T0 + 100000;
    s.clock = t;
    room_json(json, sizeof json, "HK4M7TRW", "a", 1, 2, 0);
    feed(&s, json, 1);
    tick(&s, l, t);
    t = T0 + 100100;
    s.clock = t;
    feed(&s, json, 1);
    tick(&s, l, t);
    CHECK(atyha_lister_count(l, t + 74999) == 1, "refreshed entry lives 75 s from the refresh");
    CHECK(atyha_lister_count(l, t + 75000) == 0, "and then expires");

    /* minimum pow: 7 bits is below 8 */
    t = T0 + 200000;
    s.clock = t;
    room_json(json, sizeof json, "HK4M7TRW", "low", 1, 2, 0);
    feed_ex(&s, json, 3, 7, 1, t / 1000);
    tick(&s, l, t);
    CHECK(atyha_lister_count(l, t) == 0, "below the minimum pow is ignored");

    /* clock skew: 60 s is the limit, both ways (created_at in whole seconds) */
    t = T0 + 210000;
    s.clock = t;
    room_json(json, sizeof json, "HK4M7TRW", "old", 1, 2, 0);
    feed_ex(&s, json, 3, 8, 0, t / 1000 - 61);
    tick(&s, l, t);
    CHECK(atyha_lister_count(l, t) == 0, "created 61 s ago is ignored");
    feed_ex(&s, json, 3, 8, 0, t / 1000 + 61);
    tick(&s, l, t);
    CHECK(atyha_lister_count(l, t) == 0, "created 61 s ahead is ignored");
    room_json(json, sizeof json, "EEEEAAAA", "edge", 1, 2, 0);
    feed_ex(&s, json, 5, 8, 0, t / 1000 - 60);
    room_json(json, sizeof json, "EEEEAAAB", "edge", 1, 2, 0);
    feed_ex(&s, json, 6, 8, 0, t / 1000 + 60);
    tick(&s, l, t);
    CHECK(find_entry(l, t, "EEEEAAAA") >= 0, "created exactly 60 s ago is accepted");
    CHECK(find_entry(l, t, "EEEEAAAB") >= 0, "created exactly 60 s ahead is accepted");
    CHECK(atyha_lister_count(l, t) == 2, "only the two edge rooms (%zu)", atyha_lister_count(l, t));
    CHECK(atyha_lister_count(l, t + 75000) == 0, "the edge rooms expire too");

    /* 4 entries per pubkey */
    t = T0 + 300000;
    s.clock = t;
    for (i = 0; i < 5; i++) {
        code_of(100 + i, code);
        room_json(json, sizeof json, code, "many", 1, 2, 0);
        feed(&s, json, 4);
    }
    tick(&s, l, t);
    CHECK(atyha_lister_count(l, t) == 4, "at most 4 per pubkey (%zu)", atyha_lister_count(l, t));
    CHECK(atyha_lister_count(l, t + 75000) == 0, "all expired");

    /* 256 entries, the oldest of the weakest is evicted by a stronger one */
    t = T0 + 400000;
    for (k = 0; k < 64; k++) {
        for (i = 0; i < 4; i++) {
            code_of(1000 + k * 4 + i, code);
            room_json(json, sizeof json, code, "full", 1, 2, 0);
            s.clock = t + (k * 4 + i) * 10;
            feed(&s, json, 10 + k);
            tick(&s, l, s.clock);
        }
    }
    t = t + 256 * 10;
    CHECK(atyha_lister_count(l, t) == 256, "256 entries (%zu)", atyha_lister_count(l, t));
    {
        int min = 256, at_min = 0, j;
        char oldest[9] = "";
        int64_t oldest_seen = INT64_MAX;
        size_t n = atyha_lister_count(l, t);
        int sorted = 1;
        char prev[9] = "";
        for (j = 0; j < (int)n; j++) {
            atyha_lister_get(l, t, (size_t)j, &e);
            if (e.pow < min) min = e.pow;
            if (j > 0 && strcmp(prev, e.code) >= 0) sorted = 0;
            strcpy(prev, e.code);
        }
        CHECK(sorted, "the list is sorted by code");
        for (j = 0; j < (int)n; j++) {
            atyha_lister_get(l, t, (size_t)j, &e);
            if (e.pow == min) {
                at_min++;
                if (e.seen_ms < oldest_seen) {
                    oldest_seen = e.seen_ms;
                    strcpy(oldest, e.code);
                }
            }
        }
        CHECK(min >= 8 && min <= 11, "the minimum pow of the full list (%d) is low enough for the test", min);
        /* a newcomer with more bits than the minimum evicts the oldest of the minimum */
        code_of(5000, code);
        room_json(json, sizeof json, code, "strong", 1, 2, 0);
        s.clock = t + 100;
        feed_ex(&s, json, 200, 12, 0, s.clock / 1000);
        tick(&s, l, t + 100);
        CHECK(atyha_lister_count(l, t + 100) == 256, "still 256 after the eviction");
        CHECK(find_entry(l, t + 100, code) >= 0, "the newcomer with 12 bits is listed");
        CHECK(find_entry(l, t + 100, oldest) < 0, "the oldest of the minimum (%s) was evicted", oldest);
        {
            int n_min = 0;
            n = atyha_lister_count(l, t + 100);
            for (j = 0; j < (int)n; j++) {
                atyha_lister_get(l, t + 100, (size_t)j, &e);
                if (e.pow == min) n_min++;
            }
            CHECK(n_min == at_min - 1, "one entry of the minimum was evicted (%d -> %d)", at_min, n_min);
        }
        /* a newcomer with exactly the minimum (after the eviction) is ignored */
        {
            int new_min = 256;
            code_of(5001, code2);
            n = atyha_lister_count(l, t + 100);
            for (j = 0; j < (int)n; j++) {
                atyha_lister_get(l, t + 100, (size_t)j, &e);
                if (e.pow < new_min) new_min = e.pow;
            }
            room_json(json, sizeof json, code2, "equal", 1, 2, 0);
            s.clock = t + 200;
            feed_ex(&s, json, 201, new_min, 1, s.clock / 1000);
            tick(&s, l, t + 200);
            CHECK(find_entry(l, t + 200, code2) < 0, "a newcomer with no more bits than the minimum is ignored");
            CHECK(atyha_lister_count(l, t + 200) == 256, "still 256 (%zu)", atyha_lister_count(l, t + 200));
        }
    }
    /* a gone with its proof of work below the minimum is ignored; with it, only from the same pubkey */
    t = T0 + 500000;
    s.clock = t;
    script_clear(&s);
    room_json(json, sizeof json, "HK4M7TRW", "keep", 1, 2, 0);
    feed(&s, json, 1);
    tick(&s, l, t);
    gone_json(json, sizeof json, "HK4M7TRW");
    feed_ex(&s, json, 1, 7, 1, t / 1000);
    tick(&s, l, t + 10);
    CHECK(find_entry(l, t + 10, "HK4M7TRW") >= 0, "gone below the minimum pow is ignored");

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
    char last_key[65]; /* the author of the last room */
    int rooms_at_gone; /* the rooms heard before the last gone */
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
            snprintf(o->last_key, sizeof o->last_key, "%s", ev.pubkey ? ev.pubkey : "");
            o->last_room_at = now;
            if (o->room_n < 32) o->room_at[o->room_n++] = now;
        } else if (m.type == NJ_DM_GONE) {
            o->gones++;
            o->rooms_at_gone = o->rooms;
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
    if (h && listed) CHECK(atyha_host_set_listing(h, "Sala do Gustavo", 1, 2, 0, 8) == 0, "set_listing");
    return h;
}

/* the in-memory hub stamps created_at with time(NULL), and the lister's clock is the wall clock (ms) */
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
    now = (int64_t)time(NULL) * 1000;
    for (i = 0; i < 100; i++, now += 20) {
        atyha_event ev;
        while (atyha_host_poll(h, now, &ev)) {}
        atyha_lister_poll(l, now);
        observe(obs, &o, now);
    }
    CHECK(atyha_lister_count(l, now) == 1, "the listed room is in the lister (%zu)", atyha_lister_count(l, now));
    CHECK(atyha_lister_get(l, now, 0, &e) && !strcmp(e.code, code) && !strcmp(e.name, "Sala do Gustavo") &&
              e.n == 1 && e.max == 2 && e.pw == 0 && e.pow >= 8,
          "the entry has the host's values");
    CHECK(o.bad_pow == 0 && o.rooms >= 1, "rooms seen on the wire with pow (%d)", o.rooms);
    CHECK(o.gones == 0, "no gone while the room is open");

    /* a change is announced on the next poll */
    CHECK(atyha_host_set_listing(h, "Sala do Gustavo", 2, 2, 1, 8) == 0, "a change is accepted");
    CHECK(atyha_host_set_listing(h, "Sala do Gustavo", 3, 2, 0, 8) == -1, "players above max is refused");
    CHECK(atyha_host_set_listing(h, "Sala do Gustavo", 2, 2, 1, 8) == 0, "the change is accepted again");
    for (i = 0; i < 50; i++, now += 20) {
        atyha_event ev;
        while (atyha_host_poll(h, now, &ev)) {}
        atyha_lister_poll(l, now);
        observe(obs, &o, now);
    }
    /* n and max change; pw stays as the first call set it (0), a later pw is not applied */
    CHECK(atyha_lister_count(l, now) == 1 && atyha_lister_get(l, now, 0, &e) && e.n == 2 && e.pw == 0,
          "the change reaches the lister (n %d pw %d)", atyha_lister_count(l, now) ? e.n : -1,
          atyha_lister_count(l, now) ? e.pw : -1);

    /* the room closes: gone reaches the lister and the observer */
    atyha_host_destroy(h);
    atyha_lister_poll(l, now);
    observe(obs, &o, now);
    CHECK(o.gones >= 1, "gone is published on destroy (%d)", o.gones);
    CHECK(atyha_lister_count(l, now) == 0, "the room disappears after close (%zu)", atyha_lister_count(l, now));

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
        CHECK(o.rooms == rooms_before && atyha_lister_count(l, now) == 0, "an unlisted room is not announced");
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
    int64_t base, now;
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
    base = (int64_t)time(NULL) * 1000;
    /* the first announce, then the observer asks at 11 s, 16 s and 24 s */
    for (i = 0, now = base; i <= 1400; i++, now += 20) {
        atyha_event ev;
        if (now == base + 11000) {
            obs->publish(obs, "{\"v\":1,\"t\":\"ls\"}", now);
            rooms_at_11 = o.rooms;
        }
        if (now == base + 16000) {
            rooms_at_16 = o.rooms;
            obs->publish(obs, "{\"v\":1,\"t\":\"ls\"}", now);
        }
        if (now == base + 24000) {
            rooms_at_24 = o.rooms;
            obs->publish(obs, "{\"v\":1,\"t\":\"ls\"}", now);
        }
        while (atyha_host_poll(h, now, &ev)) {}
        observe(obs, &o, now);
    }
    CHECK(o.rooms > rooms_at_11 && o.room_at[1] > base + 11000 && o.room_at[1] <= base + 13000,
          "ls at 11 s answered by 13 s (rooms %d)", o.rooms);
    CHECK(rooms_at_24 - rooms_at_16 == 0, "ls at 16 s is not answered (10 s after the room at ~12 s)");
    CHECK(o.rooms > rooms_at_24 && o.room_at[o.room_n - 1] > base + 24000 && o.room_at[o.room_n - 1] <= base + 26000,
          "ls at 24 s answered by 26 s");
    atyha_host_destroy(h);
    obs->destroy(obs);
    atyha_memory_hub_destroy(hub);
}

/* 11.4 item 2, the check at the end of the delay: an ls is answered at its delay's end only when no room was sent
   in the 10 s before. Here a room (a changed value) goes out during the delay, so the answer is skipped. */
static void test_ls_delay_gap(void)
{
    atyha_memory_hub* hub = atyha_memory_hub_create();
    atyha_host* h;
    observer o;
    atyha_bus* obs;
    char dt[65];
    int64_t base, now, ls_at, change_at;
    int rooms_before_ls = 0, rooms_after = 0, i;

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
    base = (int64_t)time(NULL) * 1000;
    ls_at = base + 45000;      /* the last room before it was the one at 30 s (about) */
    change_at = base + 45100;  /* a value changes after the ls: a room goes out during the delay */
    for (i = 0, now = base; i <= 2800; i++, now += 20) {
        atyha_event ev;
        if (now == ls_at) {
            rooms_before_ls = o.rooms;
            obs->publish(obs, "{\"v\":1,\"t\":\"ls\"}", now);
        }
        if (now == change_at) CHECK(atyha_host_set_listing(h, "changed", 1, 2, 0, 8) == 0, "change accepted");
        while (atyha_host_poll(h, now, &ev)) {}
        observe(obs, &o, now);
    }
    rooms_after = o.rooms;
    CHECK(rooms_before_ls > 0, "a room before the ls (%d)", rooms_before_ls);
    CHECK(rooms_after - rooms_before_ls == 1,
          "the room of the change, and no answer to the ls at its delay's end (%d rooms after the ls)",
          rooms_after - rooms_before_ls);
    atyha_host_destroy(h);
    obs->destroy(obs);
    atyha_memory_hub_destroy(hub);
}

/* ------------------------------- unlist and list an open room (11.4) */

typedef struct stage {
    atyha_memory_hub* hub;
    atyha_host* h;
    atyha_lister* l; /* NULL: the test runs its clock far from the wall clock */
    atyha_bus* obs;
    observer o;
    int64_t now;
} stage;

static int stage_open(stage* s, int listed, int lister)
{
    char dt[65];
    memset(s, 0, sizeof *s);
    s->hub = atyha_memory_hub_create();
    if (!s->hub) return 0;
    atyha_dir_topic("ngspades", dt);
    s->obs = atyha_memory_bus_open(s->hub, dt);
    if (lister) s->l = atyha_lister_open("ngspades", atyha_memory_bus_open, s->hub, 8);
    s->h = make_listed_host(s->hub, listed);
    s->now = (int64_t)time(NULL) * 1000;
    CHECK(s->obs && s->h && (s->l || !lister), "the stage opens");
    return s->obs && s->h && (s->l || !lister);
}

static void stage_run(stage* s, int polls, int step_ms)
{
    int i;
    for (i = 0; i < polls; i++, s->now += step_ms) {
        atyha_event ev;
        while (s->h && atyha_host_poll(s->h, s->now, &ev)) {}
        if (s->l) atyha_lister_poll(s->l, s->now);
        observe(s->obs, &s->o, s->now);
    }
}

static void stage_close(stage* s)
{
    if (s->h) atyha_host_destroy(s->h);
    if (s->l) atyha_lister_close(s->l);
    if (s->obs) s->obs->destroy(s->obs);
    atyha_memory_hub_destroy(s->hub);
}

/* a joiner with the room's code gets the host's pake */
static int joins_by_code(stage* s)
{
    atyha_join_config jc;
    atyha_joiner* j;
    int i, ok = 0;
    memset(&jc, 0, sizeof jc);
    jc.app = "ngspades";
    jc.code = atyha_host_code(s->h);
    jc.transport.bus_open = atyha_memory_bus_open;
    jc.transport.bus_user = s->hub;
    j = atyha_joiner_create(&jc);
    if (!j) return 0;
    for (i = 0; i < 20 && !ok; i++) {
        atyha_event ev;
        stage_run(s, 1, 20);
        while (atyha_joiner_poll(j, s->now, &ev))
            if (ev.type == ATYHA_EV_NEED_OFFER) ok = 1;
    }
    atyha_joiner_destroy(j);
    return ok;
}

static void test_unlist(void)
{
    stage s;
    atyha_room_entry e;
    char key[65];
    int rooms;
    if (!stage_open(&s, 1, 1)) return;
    CHECK(atyha_host_is_listed(s.h), "listed before the room opens");
    CHECK(atyha_host_relist(s.h) == 0, "relist of a listed room does nothing");
    stage_run(&s, 20, 20);
    CHECK(atyha_lister_count(s.l, s.now) == 1, "the room is listed");
    strcpy(key, s.o.last_key);

    atyha_host_unlist(s.h);
    CHECK(!atyha_host_is_listed(s.h), "not listed after unlist");
    stage_run(&s, 20, 20);
    CHECK(s.o.gones == 1, "unlist publishes one gone (%d)", s.o.gones);
    CHECK(atyha_lister_count(s.l, s.now) == 0, "the room leaves the list");
    CHECK(atyha_host_is_open(s.h), "the room itself stays open");
    CHECK(joins_by_code(&s), "joining by code still works");
    atyha_host_unlist(s.h);
    stage_run(&s, 20, 20);
    CHECK(s.o.gones == 1, "unlist of a room that is not listed does nothing");

    /* not listed: a change is checked and kept, nothing is published; pw and pow stay */
    rooms = s.o.rooms;
    CHECK(atyha_host_set_listing(s.h, "Sala", 2, 2, 1, 8) == 0, "a change while not listed is accepted");
    CHECK(atyha_host_set_listing(s.h, "Sala", 3, 2, 0, 8) == -1, "a bad change while not listed is refused");
    stage_run(&s, 20, 20);
    CHECK(!atyha_host_is_listed(s.h) && s.o.rooms == rooms, "set_listing while not listed publishes nothing");

    CHECK(atyha_host_relist(s.h) == 0 && atyha_host_is_listed(s.h), "relist");
    stage_run(&s, 20, 20);
    CHECK(atyha_lister_count(s.l, s.now) == 1 && atyha_lister_get(s.l, s.now, 0, &e) && e.n == 2 && e.pw == 0 &&
              !strcmp(e.name, "Sala"),
          "listed again with the change made meanwhile");
    CHECK(strcmp(key, s.o.last_key), "the new listing has a new key");
    CHECK(atyha_host_list(s.h, "x", 1, 4, 0, 8) == -1, "list with values is refused while listed");

    /* with no poll between: the room follows the gone, in the same second */
    strcpy(key, s.o.last_key);
    rooms = s.o.rooms;
    atyha_host_unlist(s.h);
    CHECK(atyha_host_relist(s.h) == 0, "relist at once");
    stage_run(&s, 20, 20);
    CHECK(s.o.gones == 2 && strcmp(key, s.o.last_key), "a gone, and a room of a new key");
    CHECK(s.o.rooms_at_gone == rooms && s.o.rooms == rooms + 1, "the gone comes before the room");
    CHECK(atyha_lister_count(s.l, s.now) == 1, "the relisted room is not hidden by the tombstone");

    /* an unlist cancels a relist that waits for the gone */
    rooms = s.o.rooms;
    atyha_host_unlist(s.h);
    CHECK(atyha_host_relist(s.h) == 0, "relist at once, again");
    atyha_host_unlist(s.h);
    stage_run(&s, 20, 20);
    CHECK(s.o.gones == 3 && s.o.rooms == rooms, "one gone and no room");
    CHECK(atyha_host_relist(s.h) == 0, "and back");
    stage_run(&s, 20, 20);

    /* the host closes with the gone of an unlist still to be sent */
    atyha_host_unlist(s.h);
    atyha_host_destroy(s.h);
    s.h = NULL;
    stage_run(&s, 1, 20);
    CHECK(s.o.gones == 4 && atyha_lister_count(s.l, s.now) == 0, "destroy sends the gone of an unlist");
    stage_close(&s);
}

static void test_list_later(void)
{
    stage s;
    atyha_room_entry e;
    char longname[34];
    if (!stage_open(&s, 0, 1)) return;
    memset(longname, 'a', 33);
    longname[33] = 0;
    CHECK(!atyha_host_is_listed(s.h), "never listed");
    CHECK(atyha_host_relist(s.h) == -1, "nothing to list again");
    CHECK(atyha_host_list(s.h, "x", 0, 0, 0, 8) == -1, "max 0 is refused");
    CHECK(atyha_host_list(s.h, "x", 3, 2, 0, 8) == -1, "players above max is refused");
    CHECK(atyha_host_list(s.h, "x", 1, 2, 0, 0) == -1, "pow 0 is refused");
    CHECK(atyha_host_list(s.h, "x", 1, 2, 0, 41) == -1, "pow 41 is refused");
    CHECK(atyha_host_list(s.h, longname, 1, 2, 0, 8) == -1, "a name of 33 is refused");
    CHECK(!atyha_host_is_listed(s.h) && atyha_host_relist(s.h) == -1, "a refused listing leaves nothing");
    atyha_host_unlist(s.h);
    stage_run(&s, 20, 20);
    CHECK(s.o.rooms == 0 && s.o.gones == 0, "nothing was published");

    CHECK(atyha_host_list(s.h, "Depois", 1, 4, 1, 8) == 0 && atyha_host_is_listed(s.h), "listed later");
    stage_run(&s, 20, 20);
    CHECK(atyha_lister_count(s.l, s.now) == 1 && atyha_lister_get(s.l, s.now, 0, &e) && !strcmp(e.name, "Depois") &&
              e.pw == 1 && e.max == 4,
          "the open room is listed");

    /* a new listing may set pw and pow again; a refused one keeps the last values */
    atyha_host_unlist(s.h);
    CHECK(atyha_host_list(s.h, "ruim", 1, 256, 0, 8) == -1 && !atyha_host_is_listed(s.h), "max 256 is refused");
    CHECK(atyha_host_list(s.h, "Outra", 1, 2, 0, 9) == 0, "list with other values");
    stage_run(&s, 20, 20);
    CHECK(atyha_lister_count(s.l, s.now) == 1 && atyha_lister_get(s.l, s.now, 0, &e) && !strcmp(e.name, "Outra") &&
              e.pw == 0 && e.pow >= 9,
          "listed with the new password flag and proof of work");
    CHECK(atyha_host_relist(NULL) == -1 && atyha_host_list(NULL, "", 0, 1, 0, 8) == -1 && !atyha_host_is_listed(NULL),
          "no host");
    atyha_host_unlist(NULL);
    stage_close(&s);
}

/* a room that is not listed neither announces every 30 s nor answers an ls */
static void test_unlisted_is_silent(void)
{
    stage s;
    int rooms;
    if (!stage_open(&s, 1, 0)) return;
    stage_run(&s, 20, 20);
    atyha_host_unlist(s.h);
    stage_run(&s, 20, 20);
    rooms = s.o.rooms;
    stage_run(&s, 200, 100);
    s.obs->publish(s.obs, "{\"v\":1,\"t\":\"ls\"}", s.now);
    stage_run(&s, 700, 100);
    CHECK(rooms >= 1 && s.o.rooms == rooms, "silent for 90 s after unlist (%d rooms, then %d)", rooms, s.o.rooms);
    stage_close(&s);
}

/* a gone whose proof of work takes too long: unlist does not wait, the next listing does, for at most 30 s */
static void test_unlist_slow_pow(void)
{
    stage s;
    int64_t t0;
    if (!stage_open(&s, 0, 0)) return;
    CHECK(atyha_host_list(s.h, "lenta", 1, 2, 0, 40) == 0, "40 bits");
    stage_run(&s, 2, 20);
    t0 = atyha_now_ms();
    atyha_host_unlist(s.h);
    CHECK(atyha_now_ms() - t0 < 1000, "unlist does not wait for the proof of work");
    CHECK(atyha_host_list(s.h, "rapida", 1, 2, 0, 8) == 0, "listed again");
    stage_run(&s, 29, 1000);
    CHECK(s.o.rooms == 0, "the next room waits for the gone");
    stage_run(&s, 5, 1000);
    CHECK(s.o.rooms == 1, "then goes without it (%d)", s.o.rooms);
    stage_close(&s);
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

/* the event object text, to every connection with a subscription (the relay) */
static void relay_forward(const char* event_obj, atyha_ws* except)
{
    atyha_ws* o;
    char wrapped[4200];
    for (o = fake_conns; o; o = o->next) {
        if (o == except || !o->has_sub) continue;
        snprintf(wrapped, sizeof wrapped, "[\"EVENT\",\"%s\",%s]", o->sub, event_obj);
        inbox_push(o, wrapped);
    }
}

static int fake_send(atyha_ws* c, const char* text, size_t len)
{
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
        size_t body = len - 10; /* the {...} between ["EVENT", and the closing ] */
        if (len < 11 || len - 10 >= sizeof last_event) return -1;
        memcpy(last_event, text + 9, body);
        last_event[body] = 0;
        relay_forward(last_event, c);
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

/* the messages b gets from the relays in a few polls */
static int relay_heard(atyha_bus* b, int64_t now)
{
    atyha_bus_event e;
    int i, n = 0;
    for (i = 0; i < 20; i++) {
        while (b->poll(b, now + i, &e)) {
            if (e.type == ATYHA_BUS_MESSAGE) n++;
        }
    }
    return n;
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

    /* spec 11.3 on a relay: an event whose signature or id does not check is ignored. Each case is a
       fresh event (a new key, so no id was seen) delivered by the relays, and a control that is valid */
    {
        nj_nostr_key k;
        char eid[65], forged[160], content[160];
        char* text;
        size_t n;
        int heard;
        if (!nj_nostr_key_new(&k)) {
            snprintf(forged, sizeof forged, "{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M7TRW\"}");
            text = nj_nostr_event(&k, dt, forged, time(NULL), eid);
            n = text ? strlen(text) : 0;
            if (text && n > 10) {
                char* obj = (char*)malloc(n);
                if (obj) {
                    /* the control: the valid event is heard */
                    memcpy(obj, text + 9, n - 10);
                    obj[n - 10] = 0;
                    relay_heard(b, now);
                    relay_forward(obj, NULL);
                    heard = relay_heard(b, now);
                    CHECK(heard == 1, "a valid relay event is heard (%d)", heard);
                    free(obj);
                }
            }
            free(text);
            nj_nostr_key_free(&k);
        }
        /* a changed signature */
        if (!nj_nostr_key_new(&k)) {
            char *obj = NULL, *p;
            snprintf(content, sizeof content, "{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M7TRW\"}");
            text = nj_nostr_event(&k, dt, content, time(NULL), eid);
            n = text ? strlen(text) : 0;
            if (text && n > 10) {
                obj = (char*)malloc(n);
                if (obj) {
                    memcpy(obj, text + 9, n - 10);
                    obj[n - 10] = 0;
                    p = strstr(obj, "\"sig\":\"");
                    CHECK(p != NULL, "the event has a sig");
                    if (p) p[7] = p[7] == '0' ? '1' : '0';
                    relay_heard(b, now);
                    relay_forward(obj, NULL);
                    heard = relay_heard(b, now);
                    CHECK(heard == 0, "a relay event with a bad signature is ignored (%d heard)", heard);
                    free(obj);
                }
            }
            free(text);
            nj_nostr_key_free(&k);
        }
        /* a changed content under the id it was signed with */
        if (!nj_nostr_key_new(&k)) {
            char *obj = NULL, *p;
            snprintf(content, sizeof content, "{\"v\":1,\"t\":\"gone\",\"code\":\"HK4M7TRW\"}");
            text = nj_nostr_event(&k, dt, content, time(NULL), eid);
            n = text ? strlen(text) : 0;
            if (text && n > 10) {
                obj = (char*)malloc(n + 1);
                if (obj) {
                    memcpy(obj, text + 9, n - 10);
                    obj[n - 10] = 0;
                    p = strstr(obj, "HK4M7TRW");
                    CHECK(p != NULL, "the event has the code");
                    if (p) memcpy(p, "HK4M7TRX", 8);
                    relay_heard(b, now);
                    relay_forward(obj, NULL);
                    heard = relay_heard(b, now);
                    CHECK(heard == 0, "a relay event whose id does not match its content is ignored (%d heard)", heard);
                    free(obj);
                }
            }
            free(text);
            nj_nostr_key_free(&k);
        }
    }
    a->destroy(a);
    b->destroy(b);
    CHECK(fake_conns == NULL, "the fake relay connections are closed");
}

int main(int argc, char** argv)
{
    char* text;
    size_t len = 0;
    nj_value* root;
    atyha_memory_hub* hub;
    if (atyha_crypto_init()) return 2;
    if (argc < 2) {
        printf("usage: test_directory vectors/atyha-v1.json\n");
        return 2;
    }
    text = read_file(argv[1], &len);
    if (!text) {
        printf("cannot read %s\n", argv[1]);
        return 2;
    }
    root = nj_parse(text, len);
    if (!root) {
        printf("cannot parse %s\n", argv[1]);
        free(text);
        return 2;
    }
    test_pow_vectors(root);
    test_parse_vectors(root);
    hub = atyha_memory_hub_create();
    if (hub) {
        test_listing_vectors(root, hub);
        atyha_memory_hub_destroy(hub);
    }
    test_scenarios(root);
    test_messages();
    test_lister();
    test_end_to_end();
    test_ls_rule();
    test_ls_delay_gap();
    test_unlist();
    test_list_later();
    test_unlisted_is_silent();
    test_unlist_slow_pow();
    test_nostr_pow();
    nj_free(root);
    free(text);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
