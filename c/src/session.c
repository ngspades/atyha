/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The exchange (spec section 7) over any atyha_bus: the host, which answers
   hellos and hands offers to the program, and the joiner, which turns a code
   and a password into the host's answer SDP. No I/O here: the bus does it,
   and time is what the program passes to the polls. */
#include <stdlib.h>
#include <string.h>

#include <sodium.h>

#include "internal.h"
#include "message.h"
#include "atyha_crypto.h"

#define RETRY_MS 2000
#define DEFAULT_DEADLINE_MS 25000
#define NO_RELAY_MS 10000
#define WRONG_PASSWORD_WAIT_MS 4000
#define ATTEMPT_KEEP_MS 60000
#define ATTEMPT_PENDING_KEEP_MS 300000
#define HELLO_WINDOW_MS 60000
#define DEFAULT_HELLO_BUDGET 20
#define MAX_META 2048
#define MAX_BUS_EVENTS_PER_POLL 512

/* ------------------------------------------------------------ helpers */

typedef struct nj_ice_list {
    atyha_ice_server* servers;
    int count;
    char* json;
} nj_ice_list;

static void ice_list_free(nj_ice_list* l)
{
    int i, k;
    for (i = 0; i < l->count; i++) {
        for (k = 0; k < l->servers[i].url_count; k++) free((char*)l->servers[i].urls[k]);
        free((void*)l->servers[i].urls);
        free((char*)l->servers[i].username);
        free((char*)l->servers[i].credential);
    }
    free(l->servers);
    free(l->json);
    memset(l, 0, sizeof *l);
}

/* an "ice" array (RTCIceServer objects) to C; entries without a usable url are skipped */
static void ice_list_from_json(nj_ice_list* l, const nj_value* arr)
{
    const nj_value* e;
    memset(l, 0, sizeof *l);
    if (!arr || arr->type != NJ_ARRAY || !arr->count) return;
    l->servers = (atyha_ice_server*)calloc(arr->count, sizeof *l->servers);
    if (!l->servers) return;
    l->json = (char*)malloc(arr->raw_len + 1);
    if (l->json) {
        memcpy(l->json, arr->raw, arr->raw_len);
        l->json[arr->raw_len] = 0;
    }
    for (e = arr->child; e; e = e->next) {
        const nj_value* urls = nj_get(e, "urls");
        const char* user = nj_get_str(e, "username");
        const char* cred = nj_get_str(e, "credential");
        atyha_ice_server* s = &l->servers[l->count];
        const char** list;
        int n = 0;
        if (!urls) continue;
        if (urls->type == NJ_STRING) {
            list = (const char**)calloc(1, sizeof *list);
            if (!list) continue;
            list[n++] = nj_strdup(urls->str);
        } else if (urls->type == NJ_ARRAY && urls->count) {
            const nj_value* u;
            list = (const char**)calloc(urls->count, sizeof *list);
            if (!list) continue;
            for (u = urls->child; u; u = u->next)
                if (u->type == NJ_STRING) list[n++] = nj_strdup(u->str);
        } else {
            continue;
        }
        if (!n) {
            free((void*)list);
            continue;
        }
        s->urls = list;
        s->url_count = n;
        s->username = user ? nj_strdup(user) : NULL;
        s->credential = cred ? nj_strdup(cred) : NULL;
        l->count++;
    }
}

/* config ICE servers to their JSON array text */
static char* ice_to_json(const atyha_ice_server* ice, int count)
{
    nj_buf b = {0};
    int i, k;
    nj_buf_putc(&b, '[');
    for (i = 0; i < count; i++) {
        if (i) nj_buf_putc(&b, ',');
        nj_buf_puts(&b, "{\"urls\":");
        if (ice[i].url_count == 1) {
            nj_buf_json_str(&b, ice[i].urls[0], strlen(ice[i].urls[0]));
        } else {
            nj_buf_putc(&b, '[');
            for (k = 0; k < ice[i].url_count; k++) {
                if (k) nj_buf_putc(&b, ',');
                nj_buf_json_str(&b, ice[i].urls[k], strlen(ice[i].urls[k]));
            }
            nj_buf_putc(&b, ']');
        }
        if (ice[i].username) {
            nj_buf_puts(&b, ",\"username\":");
            nj_buf_json_str(&b, ice[i].username, strlen(ice[i].username));
        }
        if (ice[i].credential) {
            nj_buf_puts(&b, ",\"credential\":");
            nj_buf_json_str(&b, ice[i].credential, strlen(ice[i].credential));
        }
        nj_buf_putc(&b, '}');
    }
    nj_buf_putc(&b, ']');
    return nj_buf_take(&b);
}

static int pct_unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
           c == '_' || c == '~';
}

static void put_pct(nj_buf* b, const char* s)
{
    static const char hexd[] = "0123456789ABCDEF";
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (pct_unreserved(c)) {
            nj_buf_putc(b, (char)c);
        } else {
            char e[3];
            e[0] = '%', e[1] = hexd[c >> 4], e[2] = hexd[c & 15];
            nj_buf_put(b, e, 3);
        }
    }
}

size_t atyha_ice_url_libdatachannel(const atyha_ice_server* s, int index, char* out, size_t cap)
{
    nj_buf b = {0};
    const char *url, *colon;
    size_t n;
    if (!s || index < 0 || index >= s->url_count) {
        if (cap) out[0] = 0;
        return 0;
    }
    url = s->urls[index];
    colon = strchr(url, ':');
    if (colon && s->username && s->credential && !strchr(colon, '@')) {
        const char* rest = colon + 1;
        while (*rest == '/') rest++;
        nj_buf_put(&b, url, (size_t)(colon - url + 1));
        put_pct(&b, s->username);
        nj_buf_putc(&b, ':');
        put_pct(&b, s->credential);
        nj_buf_putc(&b, '@');
        nj_buf_puts(&b, rest);
    } else {
        nj_buf_puts(&b, url);
    }
    if (b.oom) {
        nj_buf_free(&b);
        if (cap) out[0] = 0;
        return 0;
    }
    n = b.n;
    if (cap) {
        size_t k = n < cap - 1 ? n : cap - 1;
        memcpy(out, b.p, k);
        out[k] = 0;
    }
    nj_buf_free(&b);
    return n;
}

static char* seal_text(const uint8_t key[32], int n, int t, const uint8_t sid[16], const char* plain)
{
    size_t len = strlen(plain);
    size_t need = atyha_seal(key, n, nj_msg_type_name(t), sid, (const uint8_t*)plain, len, NULL, 0);
    char* out = (char*)malloc(need + 1);
    if (!out) return NULL;
    atyha_seal(key, n, nj_msg_type_name(t), sid, (const uint8_t*)plain, len, out, need + 1);
    return out;
}

/* the sealed payload as a JSON object, or NULL; *keep holds the plaintext
   the values point into (free it with close_object after nj_free) */
static void close_object(nj_value* v, uint8_t* keep)
{
    nj_free(v);
    if (keep) {
        sodium_memzero(keep, strlen((const char*)keep));
        free(keep);
    }
}

static nj_value* open_object(const uint8_t key[32], int n, int t, const uint8_t sid[16], const char* c, uint8_t** keep)
{
    size_t cap = strlen(c);
    uint8_t* plain = (uint8_t*)malloc(cap + 1);
    long got;
    nj_value* v = NULL;
    if (!plain) return NULL;
    got = atyha_open(key, n, nj_msg_type_name(t), sid, c, plain, cap + 1);
    if (got >= 0) {
        v = nj_parse((const char*)plain, (size_t)got);
        if (v && v->type != NJ_OBJECT) {
            nj_free(v);
            v = NULL;
        }
    }
    if (!v) {
        sodium_memzero(plain, cap + 1);
        free(plain);
        plain = NULL;
    }
    *keep = plain;
    return v;
}

static char* raw_text(const nj_value* v)
{
    char* s;
    if (!v) return NULL;
    s = (char*)malloc(v->raw_len + 1);
    if (!s) return NULL;
    memcpy(s, v->raw, v->raw_len);
    s[v->raw_len] = 0;
    return s;
}

static void random_id(char out[NJ_ID_B64])
{
    uint8_t r[16];
    randombytes_buf(r, sizeof r);
    atyha_b64u_encode(r, 16, out, NJ_ID_B64);
}

/* ---- event queue: each event owns its strings until the next poll ---- */

typedef struct nj_qev {
    atyha_event ev;
    char* owned[6];
    nj_ice_list ice;
    struct nj_qev* next;
} nj_qev;

typedef struct nj_queue {
    nj_qev *head, *tail, *current;
} nj_queue;

static void qev_free(nj_qev* q)
{
    int i;
    if (!q) return;
    for (i = 0; i < 6; i++) free(q->owned[i]);
    ice_list_free(&q->ice);
    free(q);
}

static nj_qev* queue_push(nj_queue* q, atyha_event_type type)
{
    nj_qev* e = (nj_qev*)calloc(1, sizeof *e);
    if (!e) return NULL;
    e->ev.type = type;
    if (q->tail) q->tail->next = e;
    else q->head = e;
    q->tail = e;
    return e;
}

/* a string the event owns (copied); NULL stays NULL */
static const char* qev_own(nj_qev* e, int slot, const char* s)
{
    if (!e || !s) return NULL;
    e->owned[slot] = nj_strdup(s);
    return e->owned[slot];
}

static int queue_pop(nj_queue* q, atyha_event* ev)
{
    qev_free(q->current);
    q->current = NULL;
    if (!q->head) {
        memset(ev, 0, sizeof *ev);
        return 0;
    }
    q->current = q->head;
    q->head = q->head->next;
    if (!q->head) q->tail = NULL;
    *ev = q->current->ev;
    return 1;
}

static void queue_free(nj_queue* q)
{
    nj_qev* e = q->head;
    while (e) {
        nj_qev* n = e->next;
        qev_free(e);
        e = n;
    }
    qev_free(q->current);
    memset(q, 0, sizeof *q);
}

static void queue_log(nj_queue* q, const char* text)
{
    nj_qev* e = queue_push(q, ATYHA_EV_LOG);
    if (e) e->ev.text = qev_own(e, 0, text);
}

/* ---- transport ---- */

atyha_bus* nj_open_transport(const atyha_transport* tr, const char* topic)
{
    if (tr->bus_open) return tr->bus_open(tr->bus_user, topic);
    if (tr->ws) {
        atyha_nostr_config nc;
        nc.ws = tr->ws;
        nc.relays = tr->relays;
        nc.relay_count = tr->relay_count;
        return atyha_nostr_bus_open(&nc, topic);
    }
    return NULL;
}

static int meta_ok(const char* meta) { return !meta || (strlen(meta) <= MAX_META && nj_is_object_text(meta)); }

static int app_ok(const char* app) { return app && *app && strlen(app) <= 64; }

const char* atyha_error_name(atyha_error e)
{
    switch (e) {
    case ATYHA_OK: return "ok";
    case ATYHA_ERR_BAD_CODE: return "bad_code";
    case ATYHA_ERR_NO_RELAY: return "no_relay";
    case ATYHA_ERR_NO_ROOM: return "no_room";
    case ATYHA_ERR_WRONG_PASSWORD: return "wrong_password";
    case ATYHA_ERR_REJECTED: return "rejected";
    case ATYHA_ERR_NO_ANSWER: return "no_answer";
    case ATYHA_ERR_CANCELLED: return "cancelled";
    }
    return "unknown";
}

/* ================================================================ host */

typedef struct nj_attempt {
    char sid[NJ_ID_B64];
    uint8_t sid_bytes[16];
    char joiner[NJ_ID_B64];
    uint8_t k_hj[32], k_jh[32];
    char* pake;
    char* reply;
    int pending; /* handed to the program, no reply yet */
    int64_t at;
    struct nj_attempt* next;
} nj_attempt;

struct atyha_host {
    char* app;
    char code[ATYHA_CODE_LEN + 1];
    char* password;
    char* payload; /* the pake's sealed payload, {"ice":[...],"meta":{...}} */
    char id[NJ_ID_B64];
    int budget;
    int64_t* hellos; /* ring of the last hello times */
    int hello_head, hello_n;
    atyha_bus* bus;
    int open;
    int64_t now; /* of the last poll */
    nj_attempt* attempts;
    nj_queue q;
    atyha_transport tr;   /* a copy, for the directory's subscription (spec 11) */
    char** relay_copy;    /* the copy's relay URLs */
    int relay_copy_n;
    nj_listing listing;
};

/* keeps the transport the host opens its buses with (the relay list is copied) */
static int host_keep_transport(atyha_host* h, const atyha_transport* in)
{
    int i;
    h->tr = *in;
    if (!in->relays || in->relay_count <= 0) return 0;
    h->relay_copy = (char**)calloc((size_t)in->relay_count, sizeof *h->relay_copy);
    if (!h->relay_copy) return -1;
    h->relay_copy_n = in->relay_count;
    for (i = 0; i < in->relay_count; i++) {
        h->relay_copy[i] = nj_strdup(in->relays[i]);
        if (!h->relay_copy[i]) return -1;
    }
    h->tr.relays = (const char* const*)h->relay_copy;
    return 0;
}

static void attempt_free(nj_attempt* a)
{
    sodium_memzero(a->k_hj, 32);
    sodium_memzero(a->k_jh, 32);
    free(a->pake);
    free(a->reply);
    free(a);
}

atyha_host* atyha_host_create(const atyha_host_config* cfg)
{
    atyha_host* h;
    nj_buf p = {0};
    char topic[65];
    if (!cfg || !app_ok(cfg->app) || !meta_ok(cfg->meta) || atyha_crypto_init()) return NULL;
    if (cfg->ice_count < 0 || (cfg->ice_count && !cfg->ice)) return NULL;
    h = (atyha_host*)calloc(1, sizeof *h);
    if (!h) return NULL;
    if (cfg->code) {
        if (!atyha_code_parse(cfg->code, h->code)) {
            free(h);
            return NULL;
        }
    } else {
        atyha_code_generate(h->code);
    }
    h->app = nj_strdup(cfg->app);
    h->password = nj_strdup(cfg->password ? cfg->password : "");
    random_id(h->id);
    h->budget = cfg->hello_budget > 0 ? cfg->hello_budget : DEFAULT_HELLO_BUDGET;
    h->hellos = (int64_t*)calloc((size_t)h->budget, sizeof *h->hellos);
    nj_buf_putc(&p, '{');
    if (cfg->ice_count > 0) {
        char* ice = ice_to_json(cfg->ice, cfg->ice_count);
        nj_buf_puts(&p, "\"ice\":");
        nj_buf_puts(&p, ice ? ice : "[]");
        free(ice);
    }
    if (cfg->meta) {
        if (cfg->ice_count > 0) nj_buf_putc(&p, ',');
        nj_buf_puts(&p, "\"meta\":");
        nj_buf_puts(&p, cfg->meta);
    }
    nj_buf_putc(&p, '}');
    h->payload = nj_buf_take(&p);
    if (!h->app || !h->password || !h->hellos || !h->payload) {
        atyha_host_destroy(h);
        return NULL;
    }
    if (host_keep_transport(h, &cfg->transport)) {
        atyha_host_destroy(h);
        return NULL;
    }
    atyha_topic(h->app, h->code, topic);
    h->bus = nj_open_transport(&cfg->transport, topic);
    if (!h->bus) {
        atyha_host_destroy(h);
        return NULL;
    }
    return h;
}

const char* atyha_host_code(const atyha_host* h) { return h->code; }
int atyha_host_is_open(const atyha_host* h) { return h->open; }

static nj_attempt* host_find(atyha_host* h, const char* sid)
{
    nj_attempt* a;
    for (a = h->attempts; a; a = a->next)
        if (!strcmp(a->sid, sid)) return a;
    return NULL;
}

static void host_hello(atyha_host* h, const nj_msg* m, int64_t now)
{
    nj_attempt* a = host_find(h, m->sid);
    uint8_t prs[512 + 16], ci[96], g[32], yb[32], Yb[32], K[32], isk[64];
    size_t prs_len, ci_len;
    char* c;
    if (a) {
        if (!strcmp(a->joiner, m->from)) h->bus->publish(h->bus, a->pake, now);
        return;
    }
    while (h->hello_n && h->hellos[h->hello_head] <= now - HELLO_WINDOW_MS) {
        h->hello_head = (h->hello_head + 1) % h->budget;
        h->hello_n--;
    }
    if (h->hello_n >= h->budget) {
        queue_log(&h->q, "hello ignored: over the budget");
        return;
    }
    h->hellos[(h->hello_head + h->hello_n) % h->budget] = now;
    h->hello_n++;

    prs_len = atyha_prs(h->code, h->password, NULL, 0);
    if (prs_len > sizeof prs) {
        /* a password longer than 512 bytes: an allocation */
        uint8_t* big = (uint8_t*)malloc(prs_len);
        if (!big) return;
        atyha_prs(h->code, h->password, big, prs_len);
        ci_len = atyha_ci(h->app, ci, sizeof ci);
        atyha_cpace_generator(big, prs_len, ci, ci_len, m->sid_bytes, 16, g);
        sodium_memzero(big, prs_len);
        free(big);
    } else {
        atyha_prs(h->code, h->password, prs, sizeof prs);
        ci_len = atyha_ci(h->app, ci, sizeof ci);
        atyha_cpace_generator(prs, prs_len, ci, ci_len, m->sid_bytes, 16, g);
        sodium_memzero(prs, sizeof prs);
    }
    atyha_cpace_sample_scalar(yb);
    if (atyha_cpace_share(g, yb, Yb) || atyha_cpace_scalar_mult_vfy(yb, m->Y, K)) {
        sodium_memzero(yb, sizeof yb);
        return; /* Ya is no point */
    }
    sodium_memzero(yb, sizeof yb);
    a = (nj_attempt*)calloc(1, sizeof *a);
    if (!a) return;
    atyha_cpace_isk(m->sid_bytes, 16, K, m->Y, Yb, isk);
    atyha_keys(isk, m->sid_bytes, 16, a->k_hj, a->k_jh);
    sodium_memzero(isk, sizeof isk);
    sodium_memzero(K, sizeof K);
    memcpy(a->sid, m->sid, NJ_ID_B64);
    memcpy(a->sid_bytes, m->sid_bytes, 16);
    memcpy(a->joiner, m->from, NJ_ID_B64);
    a->at = now;
    c = seal_text(a->k_hj, 0, NJ_PAKE, a->sid_bytes, h->payload);
    a->pake = c ? nj_msg_write(NJ_PAKE, a->sid, h->id, a->joiner, Yb, c) : NULL;
    free(c);
    if (!a->pake) {
        attempt_free(a);
        return;
    }
    a->next = h->attempts;
    h->attempts = a;
    h->bus->publish(h->bus, a->pake, now);
}

static void host_offer(atyha_host* h, const nj_msg* m, int64_t now)
{
    nj_attempt* a = host_find(h, m->sid);
    nj_value *p, *sdp, *meta;
    uint8_t* keep = NULL;
    nj_qev* e;
    if (!a || strcmp(a->joiner, m->from)) return;
    if (a->reply) {
        h->bus->publish(h->bus, a->reply, now);
        return;
    }
    if (a->pending) return;
    p = open_object(a->k_jh, 0, NJ_OFFER, a->sid_bytes, m->c, &keep);
    sdp = nj_get(p, "sdp");
    if (!p || !sdp || sdp->type != NJ_STRING) {
        close_object(p, keep); /* wrong password, or forged */
        return;
    }
    meta = nj_get(p, "meta");
    if (meta && meta->type != NJ_OBJECT) meta = NULL;
    a->pending = 1;
    e = queue_push(&h->q, ATYHA_EV_OFFER);
    if (e) {
        e->ev.sdp = qev_own(e, 0, sdp->str);
        e->owned[1] = raw_text(meta);
        e->ev.meta = e->owned[1];
        e->ev.attempt = qev_own(e, 2, a->sid);
        e->ev.joiner = qev_own(e, 3, a->joiner);
    }
    close_object(p, keep);
}

static void host_message(atyha_host* h, const char* text, int64_t now)
{
    nj_msg m;
    if (nj_msg_parse(text, &m)) return;
    if (m.t == NJ_HELLO) host_hello(h, &m, now);
    else if (m.t == NJ_OFFER && !strcmp(m.to, h->id)) host_offer(h, &m, now);
    nj_msg_free(&m);
}

int atyha_host_poll(atyha_host* h, int64_t now, atyha_event* ev)
{
    atyha_bus_event be;
    nj_attempt** pa;
    int i;
    h->now = now;
    for (i = 0; i < MAX_BUS_EVENTS_PER_POLL && h->bus->poll(h->bus, now, &be); i++) {
        if (be.type == ATYHA_BUS_READY) {
            if (!h->open) {
                h->open = 1;
                queue_push(&h->q, ATYHA_EV_OPEN);
            }
        } else if (be.type == ATYHA_BUS_MESSAGE && be.text) {
            host_message(h, be.text, now);
        } else if (be.type == ATYHA_BUS_LOG && be.text) {
            queue_log(&h->q, be.text);
        }
    }
    nj_listing_tick(&h->listing, &h->tr, h->app, h->code, h->open, now);
    for (pa = &h->attempts; *pa;) {
        nj_attempt* a = *pa;
        if (a->at < now - (a->pending ? ATTEMPT_PENDING_KEEP_MS : ATTEMPT_KEEP_MS)) {
            *pa = a->next;
            attempt_free(a);
        } else {
            pa = &a->next;
        }
    }
    return queue_pop(&h->q, ev);
}

static int host_reply(atyha_host* h, const char* attempt, int t, const char* key, const char* value)
{
    nj_attempt* a = attempt ? host_find(h, attempt) : NULL;
    nj_buf b = {0};
    char *plain, *c;
    if (!a || a->reply || !value) return -1;
    nj_buf_puts(&b, "{\"");
    nj_buf_puts(&b, key);
    nj_buf_puts(&b, "\":");
    nj_buf_json_str(&b, value, strlen(value));
    nj_buf_putc(&b, '}');
    plain = nj_buf_take(&b);
    if (!plain) return -1;
    c = seal_text(a->k_hj, 1, t, a->sid_bytes, plain);
    free(plain);
    if (!c) return -1;
    a->reply = nj_msg_write(t, a->sid, h->id, a->joiner, NULL, c);
    free(c);
    if (!a->reply) return -1;
    a->pending = 0;
    a->at = h->now; /* refreshed: kept 60 s for repeats of the offer */
    h->bus->publish(h->bus, a->reply, h->now);
    return 0;
}

int atyha_host_answer(atyha_host* h, const char* attempt, const char* sdp)
{
    return host_reply(h, attempt, NJ_ANSWER, "sdp", sdp);
}

int atyha_host_reject(atyha_host* h, const char* attempt, const char* reason)
{
    return host_reply(h, attempt, NJ_REJECT, "reason", reason ? reason : "refused");
}

int atyha_host_set_listing(atyha_host* h, const char* name, int n, int max, int pw, int pow)
{
    return h ? nj_listing_configure(&h->listing, name, n, max, pw, pow, !h->listing.known) : -1;
}

int atyha_host_list(atyha_host* h, const char* name, int n, int max, int pw, int pow)
{
    if (!h || h->listing.on) return -1;
    return nj_listing_configure(&h->listing, name, n, max, pw, pow, 1);
}

int atyha_host_relist(atyha_host* h)
{
    if (!h || !h->listing.known) return -1;
    h->listing.on = 1;
    return 0;
}

void atyha_host_unlist(atyha_host* h)
{
    if (h) nj_listing_unlist(&h->listing, h->code, h->now);
}

int atyha_host_is_listed(const atyha_host* h) { return h && h->listing.on; }

void atyha_host_destroy(atyha_host* h)
{
    int i;
    if (!h) return;
    nj_listing_close(&h->listing, h->code);
    nj_listing_free(&h->listing);
    for (i = 0; i < h->relay_copy_n; i++) free(h->relay_copy[i]);
    free(h->relay_copy);
    if (h->bus) h->bus->destroy(h->bus);
    while (h->attempts) {
        nj_attempt* a = h->attempts;
        h->attempts = a->next;
        attempt_free(a);
    }
    queue_free(&h->q);
    if (h->password) sodium_memzero(h->password, strlen(h->password));
    free(h->password);
    free(h->app);
    free(h->payload);
    free(h->hellos);
    free(h);
}

/* ============================================================== joiner */

enum { J_START, J_WAIT_BUS, J_HELLO, J_NEED_OFFER, J_OFFER, J_DONE };

struct atyha_joiner {
    char* app;
    char code[ATYHA_CODE_LEN + 1];
    int bad_code;
    char* password;
    char* meta;
    int64_t deadline_ms;
    atyha_bus* bus;
    int state;
    int cancelled;
    int64_t t_start, t_next, t_deadline, t_bad;
    int64_t now; /* of the last poll */
    int bad_pake;
    uint8_t sid[16];
    char sid_b64[NJ_ID_B64];
    char me[NJ_ID_B64];
    char host[NJ_ID_B64];
    uint8_t y[32], Ya[32];
    uint8_t k_hj[32], k_jh[32];
    char* hello;
    char* offer;
    nj_queue q;
};

atyha_joiner* atyha_joiner_create(const atyha_join_config* cfg)
{
    atyha_joiner* j;
    if (!cfg || !app_ok(cfg->app) || !meta_ok(cfg->meta) || atyha_crypto_init()) return NULL;
    if (!cfg->transport.bus_open && !cfg->transport.ws) return NULL;
    j = (atyha_joiner*)calloc(1, sizeof *j);
    if (!j) return NULL;
    j->app = nj_strdup(cfg->app);
    j->password = nj_strdup(cfg->password ? cfg->password : "");
    j->meta = cfg->meta ? nj_strdup(cfg->meta) : NULL;
    j->deadline_ms = cfg->timeout_ms > 0 ? cfg->timeout_ms : DEFAULT_DEADLINE_MS;
    if (!j->app || !j->password || (cfg->meta && !j->meta)) {
        atyha_joiner_destroy(j);
        return NULL;
    }
    if (!atyha_code_parse(cfg->code, j->code)) {
        j->bad_code = 1;
        return j;
    }
    {
        uint8_t prs[512 + 16], ci[96], g[32];
        uint8_t* pp = prs;
        size_t prs_len = atyha_prs(j->code, j->password, NULL, 0), ci_len;
        char topic[65];
        if (prs_len > sizeof prs) pp = (uint8_t*)malloc(prs_len);
        if (!pp) {
            atyha_joiner_destroy(j);
            return NULL;
        }
        atyha_prs(j->code, j->password, pp, prs_len);
        ci_len = atyha_ci(j->app, ci, sizeof ci);
        randombytes_buf(j->sid, 16);
        atyha_b64u_encode(j->sid, 16, j->sid_b64, sizeof j->sid_b64);
        random_id(j->me);
        atyha_cpace_generator(pp, prs_len, ci, ci_len, j->sid, 16, g);
        sodium_memzero(pp, prs_len);
        if (pp != prs) free(pp);
        do atyha_cpace_sample_scalar(j->y);
        while (atyha_cpace_share(g, j->y, j->Ya));
        j->hello = nj_msg_write(NJ_HELLO, j->sid_b64, j->me, NULL, j->Ya, NULL);
        atyha_topic(j->app, j->code, topic);
        j->bus = j->hello ? nj_open_transport(&cfg->transport, topic) : NULL;
        if (!j->bus) {
            atyha_joiner_destroy(j);
            return NULL;
        }
    }
    return j;
}

static void joiner_finish(atyha_joiner* j, atyha_error err, const char* reason, const char* sdp)
{
    nj_qev* e;
    if (j->state == J_DONE) return;
    j->state = J_DONE;
    if (j->bus) {
        j->bus->destroy(j->bus);
        j->bus = NULL;
    }
    sodium_memzero(j->y, sizeof j->y);
    e = queue_push(&j->q, err ? ATYHA_EV_ERROR : ATYHA_EV_ANSWER);
    if (!e) return;
    e->ev.error = err;
    e->ev.reason = qev_own(e, 0, reason);
    e->ev.sdp = qev_own(e, 1, sdp);
}

static void joiner_pake(atyha_joiner* j, const nj_msg* m, int64_t now)
{
    uint8_t K[32], isk[64], k_hj[32], k_jh[32];
    nj_value *p = NULL, *meta;
    uint8_t* keep = NULL;
    nj_qev* e;
    if (!atyha_cpace_scalar_mult_vfy(j->y, m->Y, K)) {
        atyha_cpace_isk(j->sid, 16, K, j->Ya, m->Y, isk);
        atyha_keys(isk, j->sid, 16, k_hj, k_jh);
        sodium_memzero(isk, sizeof isk);
        p = open_object(k_hj, 0, NJ_PAKE, j->sid, m->c, &keep);
    }
    sodium_memzero(K, sizeof K);
    if (!p) {
        if (!j->bad_pake) {
            j->bad_pake = 1;
            j->t_bad = now + WRONG_PASSWORD_WAIT_MS;
            queue_log(&j->q, "a pake that does not open: wrong password?");
        }
        return;
    }
    memcpy(j->host, m->from, NJ_ID_B64);
    memcpy(j->k_hj, k_hj, 32);
    memcpy(j->k_jh, k_jh, 32);
    j->state = J_NEED_OFFER;
    j->t_deadline = now + j->deadline_ms; /* for the program's offer */
    e = queue_push(&j->q, ATYHA_EV_NEED_OFFER);
    if (e) {
        meta = nj_get(p, "meta");
        if (meta && meta->type == NJ_OBJECT) {
            e->owned[0] = raw_text(meta);
            e->ev.meta = e->owned[0];
        }
        ice_list_from_json(&e->ice, nj_get(p, "ice"));
        e->ev.ice = e->ice.count ? e->ice.servers : NULL;
        e->ev.ice_count = e->ice.count;
        e->ev.ice_json = e->ice.count ? e->ice.json : NULL;
    }
    close_object(p, keep);
}

static void joiner_reply(atyha_joiner* j, const nj_msg* m)
{
    uint8_t* keep = NULL;
    nj_value* p = open_object(j->k_hj, 1, m->t, j->sid, m->c, &keep);
    const char* s;
    if (!p) return;
    if (m->t == NJ_ANSWER) {
        s = nj_get_str(p, "sdp");
        if (s) joiner_finish(j, ATYHA_OK, NULL, s);
    } else {
        s = nj_get_str(p, "reason");
        joiner_finish(j, ATYHA_ERR_REJECTED, s ? s : "refused", NULL);
    }
    close_object(p, keep);
}

static void joiner_message(atyha_joiner* j, const char* text, int64_t now)
{
    nj_msg m;
    if (nj_msg_parse(text, &m)) return;
    if (!strcmp(m.sid, j->sid_b64) && !strcmp(m.to, j->me)) {
        if (m.t == NJ_PAKE && j->state == J_HELLO) joiner_pake(j, &m, now);
        else if ((m.t == NJ_ANSWER || m.t == NJ_REJECT) && j->state == J_OFFER && !strcmp(m.from, j->host))
            joiner_reply(j, &m);
    }
    nj_msg_free(&m);
}

int atyha_joiner_poll(atyha_joiner* j, int64_t now, atyha_event* ev)
{
    j->now = now;
    if (j->state == J_START) {
        j->t_start = now;
        j->state = J_WAIT_BUS;
        if (j->bad_code) joiner_finish(j, ATYHA_ERR_BAD_CODE, "that is not a room code", NULL);
    }
    if (j->cancelled) joiner_finish(j, ATYHA_ERR_CANCELLED, "cancelled", NULL);
    if (j->state != J_DONE) {
        atyha_bus_event be;
        int i;
        for (i = 0; i < MAX_BUS_EVENTS_PER_POLL && j->bus && j->bus->poll(j->bus, now, &be); i++) {
            if (be.type == ATYHA_BUS_READY) {
                if (j->state == J_WAIT_BUS) {
                    j->state = J_HELLO;
                    j->bus->publish(j->bus, j->hello, now);
                    j->t_next = now + RETRY_MS;
                    j->t_deadline = now + j->deadline_ms;
                }
            } else if (be.type == ATYHA_BUS_MESSAGE && be.text) {
                joiner_message(j, be.text, now);
            } else if (be.type == ATYHA_BUS_LOG && be.text) {
                queue_log(&j->q, be.text);
            }
            if (j->state == J_DONE) break;
        }
    }
    switch (j->state) {
    case J_WAIT_BUS:
        if (now - j->t_start >= NO_RELAY_MS) joiner_finish(j, ATYHA_ERR_NO_RELAY, "no relay could be reached", NULL);
        break;
    case J_HELLO:
        if (j->bad_pake && now >= j->t_bad) {
            joiner_finish(j, ATYHA_ERR_WRONG_PASSWORD, "wrong password", NULL);
        } else if (now >= j->t_deadline) {
            joiner_finish(j, j->bad_pake ? ATYHA_ERR_WRONG_PASSWORD : ATYHA_ERR_NO_ROOM,
                          j->bad_pake ? "wrong password" : "nobody is hosting that code", NULL);
        } else if (now >= j->t_next) {
            j->bus->publish(j->bus, j->hello, now);
            j->t_next = now + RETRY_MS;
        }
        break;
    case J_NEED_OFFER:
        if (now >= j->t_deadline) joiner_finish(j, ATYHA_ERR_NO_ANSWER, "no offer was made in time", NULL);
        break;
    case J_OFFER:
        if (now >= j->t_deadline) {
            joiner_finish(j, ATYHA_ERR_NO_ANSWER, "the host did not answer", NULL);
        } else if (now >= j->t_next) {
            j->bus->publish(j->bus, j->offer, now);
            j->t_next = now + RETRY_MS;
        }
        break;
    default: break;
    }
    return queue_pop(&j->q, ev);
}

int atyha_joiner_set_offer(atyha_joiner* j, const char* sdp)
{
    nj_buf b = {0};
    char *plain, *c;
    if (!j || j->state != J_NEED_OFFER || !sdp) return -1;
    nj_buf_puts(&b, "{\"sdp\":");
    nj_buf_json_str(&b, sdp, strlen(sdp));
    if (j->meta) {
        nj_buf_puts(&b, ",\"meta\":");
        nj_buf_puts(&b, j->meta);
    }
    nj_buf_putc(&b, '}');
    plain = nj_buf_take(&b);
    if (!plain) return -1;
    c = seal_text(j->k_jh, 0, NJ_OFFER, j->sid, plain);
    free(plain);
    if (!c) return -1;
    j->offer = nj_msg_write(NJ_OFFER, j->sid_b64, j->me, j->host, NULL, c);
    free(c);
    if (!j->offer) return -1;
    j->state = J_OFFER;
    /* sent now, again every 2 s; the answer deadline starts (clock of the last poll) */
    j->bus->publish(j->bus, j->offer, j->now);
    j->t_next = j->now + RETRY_MS;
    j->t_deadline = j->now + j->deadline_ms;
    return 0;
}

void atyha_joiner_cancel(atyha_joiner* j)
{
    if (j) j->cancelled = 1;
}

int atyha_joiner_done(const atyha_joiner* j) { return j->state == J_DONE; }

void atyha_joiner_destroy(atyha_joiner* j)
{
    if (!j) return;
    if (j->bus) j->bus->destroy(j->bus);
    queue_free(&j->q);
    sodium_memzero(j->y, sizeof j->y);
    sodium_memzero(j->k_hj, sizeof j->k_hj);
    sodium_memzero(j->k_jh, sizeof j->k_jh);
    if (j->password) sodium_memzero(j->password, strlen(j->password));
    free(j->password);
    free(j->app);
    free(j->meta);
    free(j->hello);
    free(j->offer);
    free(j);
}
