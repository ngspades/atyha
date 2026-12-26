/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The directory (spec section 11): a host lists its room on the directory
   topic of its app (the host side, driven by the host's polls), and a
   lister keeps the rooms it hears. Events carry a proof of work (NIP-13),
   counted on the id, and the entries follow the rules of 11.5. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sodium.h>

#include "internal.h"
#include "atyha_crypto.h"

#define DEFAULT_MIN_POW 16
#define POW_MIN 1
#define POW_MAX 40
#define ANNOUNCE_MS 30000
#define LS_ANSWER_GAP_MS 10000
#define LS_DELAY_MS 2000
#define LS_EVERY_MS 20000
#define LIFETIME_MS 75000
#define SKEW_MS 60000
#define SKEW_MAX_S 4000000000LL
#define ENTRIES_MAX 256
#define PER_KEY_MAX 4
#define TOMBSTONES_MAX 256
#define NAME_MAX_CP 32
#define NAME_MAX_BYTES 128
#define LISTED_MAX 255
#define GONE_WAIT_MS 2000
#define LEAVE_MS 30000
#define DIR_POLL_MAX 512

/* ------------------------------------------------------- public helpers */

int atyha_pow_bits(const char* id_hex)
{
    uint8_t id[32];
    if (!id_hex || strlen(id_hex) != 64 || nj_unhex(id_hex, 64, id)) return -1;
    return nj_pow_bits(id);
}

void atyha_dir_topic(const char* app, char out[65])
{
    const char* label = "atyha/1 directory";
    const uint8_t* parts[2];
    size_t lens[2], n;
    uint8_t* buf;
    uint8_t h[32];
    out[0] = 0;
    if (!app) return;
    parts[0] = (const uint8_t*)label, lens[0] = strlen(label);
    parts[1] = (const uint8_t*)app, lens[1] = strlen(app);
    n = atyha_lv_cat(NULL, 0, 2, parts, lens);
    buf = (uint8_t*)malloc(n);
    if (!buf) return;
    atyha_lv_cat(buf, n, 2, parts, lens);
    crypto_hash_sha256(h, buf, n);
    free(buf);
    nj_hex(h, 32, out);
}

/* ------------------------------------------------------------ names */

/* one code point of strict UTF-8 at s[*i] (len bytes); 0 when the bytes are
   not valid UTF-8 (no overlong forms, no surrogates, at most U+10FFFF) */
static int utf8_cp(const unsigned char* s, size_t len, size_t* i, uint32_t* cp)
{
    uint32_t c = s[*i], v;
    size_t k, need;
    if (c < 0x80) {
        *cp = c;
        (*i)++;
        return 1;
    }
    if (c >= 0xc2 && c <= 0xdf) {
        need = 1;
        v = c & 0x1f;
    } else if (c >= 0xe0 && c <= 0xef) {
        need = 2;
        v = c & 0x0f;
    } else if (c >= 0xf0 && c <= 0xf4) {
        need = 3;
        v = c & 0x07;
    } else {
        return 0;
    }
    if (len - *i - 1 < need) return 0;
    for (k = 1; k <= need; k++) {
        uint32_t b = s[*i + k];
        if ((b & 0xc0) != 0x80) return 0;
        v = (v << 6) | (b & 0x3f);
    }
    if ((need == 2 && (v < 0x800 || (v >= 0xd800 && v <= 0xdfff))) || (need == 3 && (v < 0x10000 || v > 0x10ffff)))
        return 0;
    *cp = v;
    *i += need + 1;
    return 1;
}

/* 1 when the len bytes are a name of spec 11.2: valid UTF-8, at most 32 code
   points, none of category Cc (U+0000-U+001F, U+007F-U+009F). Empty is fine. */
static int name_valid(const char* s, size_t len)
{
    const unsigned char* u = (const unsigned char*)s;
    size_t i = 0;
    int cps = 0;
    if (len > NAME_MAX_BYTES) return 0;
    while (i < len) {
        uint32_t cp;
        if (!utf8_cp(u, len, &i, &cp)) return 0;
        if (cp < 0x20 || (cp >= 0x7f && cp <= 0x9f)) return 0;
        if (++cps > NAME_MAX_CP) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------ messages */

/* a JSON number that is an integer in [lo, hi] */
static int int_in(const nj_value* f, int lo, int hi, int* out)
{
    if (!f || f->type != NJ_NUMBER) return 0;
    if (!(f->num >= lo && f->num <= hi)) return 0; /* also false for NaN */
    if ((double)(int)f->num != f->num) return 0;
    *out = (int)f->num;
    return 1;
}

/* the canonical code (section 3): exactly 8 symbols, no other spelling */
static int code_field(const nj_value* obj, char out[ATYHA_CODE_LEN + 1])
{
    const nj_value* f = nj_get(obj, "code");
    char canon[ATYHA_CODE_LEN + 1];
    if (!f || f->type != NJ_STRING || f->len != ATYHA_CODE_LEN) return 0;
    if (!atyha_code_parse(f->str, canon) || memcmp(canon, f->str, ATYHA_CODE_LEN)) return 0;
    memcpy(out, canon, ATYHA_CODE_LEN + 1);
    return 1;
}

static int is_string(const nj_value* v, const char* lit)
{
    size_t n = strlen(lit);
    return v && v->type == NJ_STRING && v->len == n && !memcmp(v->str, lit, n);
}

/* 0 when text is a directory message (spec 11.2), -1 otherwise */
int nj_dir_parse(const char* text, nj_dmsg* m)
{
    nj_value* v;
    const nj_value *t, *name, *pw;
    int vnum, ok = 0;
    memset(m, 0, sizeof *m);
    v = nj_parse(text, strlen(text));
    if (!v || v->type != NJ_OBJECT) goto done;
    if (!int_in(nj_get(v, "v"), 1, 1, &vnum)) goto done;
    t = nj_get(v, "t");
    if (!t || t->type != NJ_STRING) goto done;
    if (is_string(t, "ls")) {
        m->type = NJ_DM_LS;
    } else if (is_string(t, "gone")) {
        if (!code_field(v, m->code)) goto done;
        m->type = NJ_DM_GONE;
    } else if (is_string(t, "room")) {
        if (!code_field(v, m->code)) goto done;
        name = nj_get(v, "name");
        if (!name || name->type != NJ_STRING || !name_valid(name->str, name->len)) goto done;
        memcpy(m->name, name->str, name->len);
        m->name[name->len] = 0;
        m->name_len = name->len;
        if (!int_in(nj_get(v, "max"), 1, LISTED_MAX, &m->max)) goto done;
        if (!int_in(nj_get(v, "n"), 0, m->max, &m->n)) goto done;
        pw = nj_get(v, "pw");
        if (!pw || (pw->type != NJ_TRUE && pw->type != NJ_FALSE)) goto done;
        m->pw = pw->type == NJ_TRUE;
        m->type = NJ_DM_ROOM;
    } else {
        goto done;
    }
    ok = 1;
done:
    nj_free(v);
    return ok ? 0 : -1;
}

static char* room_text(const char* code, const char* name, int n, int max, int pw)
{
    nj_buf b = {0};
    nj_buf_puts(&b, "{\"v\":1,\"t\":\"room\",\"code\":");
    nj_buf_json_str(&b, code, strlen(code));
    nj_buf_puts(&b, ",\"name\":");
    nj_buf_json_str(&b, name, strlen(name));
    nj_buf_printf(&b, ",\"n\":%d,\"max\":%d,\"pw\":%s}", n, max, pw ? "true" : "false");
    return nj_buf_take(&b);
}

static char* gone_text(const char* code)
{
    nj_buf b = {0};
    nj_buf_puts(&b, "{\"v\":1,\"t\":\"gone\",\"code\":");
    nj_buf_json_str(&b, code, strlen(code));
    nj_buf_putc(&b, '}');
    return nj_buf_take(&b);
}

/* ------------------------------------------------------------- the host */

/* spec 11.4: the values are checked, never changed; a bad one changes nothing.
   name NULL or "" is empty. pw and pow are those of a fresh listing (a change
   ignores them, but its pow must still be in range). */
int nj_listing_configure(nj_listing* L, const char* name, int n, int max, int pw, int pow, int fresh)
{
    const char* nm = name ? name : "";
    char* copy;
    if (max < 1 || max > LISTED_MAX) return -1;
    if (n < 0 || n > max) return -1;
    if (pow < POW_MIN || pow > POW_MAX) return -1;
    if (!name_valid(nm, strlen(nm))) return -1;
    copy = nj_strdup(nm);
    if (!copy) return -1;
    free(L->name);
    L->name = copy;
    L->n = n;
    L->max = max;
    if (fresh) {
        L->pw = pw ? 1 : 0;
        L->pow = pow;
        L->known = 1;
        L->on = 1;
    }
    return 0;
}

static void announce(nj_listing* L, const char* code, int64_t now)
{
    char* text = room_text(code, L->name ? L->name : "", L->n, L->max, L->pw);
    if (!text) return;
    if (L->bus->publish_pow && !L->bus->publish_pow(L->bus, text, L->pow, now)) {
        L->room_sent = 1;
        L->last_room = now;
        L->ann_valid = 1;
        free(L->ann_name);
        L->ann_name = nj_strdup(L->name ? L->name : "");
        L->ann_n = L->n;
        L->ann_max = L->max;
        L->ann_pw = L->pw;
    }
    free(text);
}

/* 11.5 item 3: created_at (seconds) within 60 s of the clock now (ms), both ways */
static int within_skew(int64_t created_s, int64_t now_ms)
{
    int64_t d;
    if (created_s > SKEW_MAX_S || created_s < -SKEW_MAX_S) return 0;
    d = created_s * 1000 - now_ms;
    return d <= SKEW_MS && d >= -SKEW_MS;
}

/* spec 11.4 item 2: a room sent in the 10 s before counts */
static int answered_recently(const nj_listing* L, int64_t now)
{
    return L->room_sent && now - L->last_room < LS_ANSWER_GAP_MS;
}

/* polls the subscriptions that wait for their gone (what they hear is dropped) and closes those that sent it */
static void leave(nj_listing* L, int64_t now)
{
    nj_leaving** pv = &L->leaving;
    while (*pv) {
        nj_leaving* v = *pv;
        atyha_bus_event ev;
        int i;
        for (i = 0; i < DIR_POLL_MAX && v->bus->poll(v->bus, now, &ev); i++) {}
        if (v->bus->pow_pending(v->bus) && now - v->since < LEAVE_MS) {
            pv = &v->next;
            continue;
        }
        *pv = v->next;
        v->bus->destroy(v->bus);
        free(v);
    }
}

void nj_listing_tick(nj_listing* L, const atyha_transport* tr, const char* app, const char* code, int room_open,
                     int64_t now)
{
    atyha_bus_event ev;
    char topic[65];
    int i, changed;
    leave(L, now);
    if (!L->on) return;
    if (!L->bus) {
        if (!room_open) return;
        atyha_dir_topic(app, topic);
        L->bus = nj_open_transport(tr, topic);
        if (!L->bus) return;
    }
    for (i = 0; i < DIR_POLL_MAX && L->bus->poll(L->bus, now, &ev); i++) {
        if (ev.type == ATYHA_BUS_READY) {
            L->ready = 1;
        } else if (ev.type == ATYHA_BUS_MESSAGE && ev.text) {
            nj_dmsg m;
            /* 11.5 item 3 applies to every directory event, ls included */
            /* the host's clock is the wall clock here (created_at is Unix seconds, section 8) */
            if (within_skew(ev.created_at, (int64_t)time(NULL) * 1000) && !nj_dir_parse(ev.text, &m) &&
                m.type == NJ_DM_LS && !L->ls_pending && !answered_recently(L, now)) {
                L->ls_pending = 1;
                L->ls_at = now + (int64_t)randombytes_uniform(LS_DELAY_MS + 1);
            }
        }
    }
    if (!L->ready || !L->bus->publish_pow) return;
    /* a room heard before the gone of the listing before it would be ignored: another key (11.5, step 3.2) */
    if (L->leaving) return;

    changed = !L->ann_valid || L->ann_n != L->n || L->ann_max != L->max || L->ann_pw != L->pw ||
              strcmp(L->ann_name, L->name ? L->name : "");
    if (changed || !L->room_sent || now - L->last_room >= ANNOUNCE_MS) announce(L, code, now);

    if (L->ls_pending && now >= L->ls_at) {
        L->ls_pending = 0;
        if (!answered_recently(L, now)) announce(L, code, now);
    }
}

/* queues the gone of a listing that was announced; 1 when the bus still has work to send */
static int queue_gone(nj_listing* L, const char* code, int64_t now)
{
    char* text;
    int queued;
    if (!L->ready || !L->room_sent || !L->bus->publish_pow) return 0;
    text = gone_text(code);
    queued = text && !L->bus->publish_pow(L->bus, text, L->pow, now);
    free(text);
    return queued && L->bus->pow_pending && L->bus->pow_pending(L->bus);
}

/* best effort: the proof of work is a fraction of a second; waits for it until the time t_end */
static void wait_gone(atyha_bus* bus, int64_t t_end)
{
    atyha_bus_event ev;
    while (bus->pow_pending(bus) && atyha_now_ms() < t_end) bus->poll(bus, atyha_now_ms(), &ev);
}

/* the subscription is over: the next listing starts on another one */
static void forget_bus(nj_listing* L)
{
    L->bus = NULL;
    L->ready = 0;
    L->room_sent = 0;
    L->ann_valid = 0;
    L->ls_pending = 0;
}

void nj_listing_unlist(nj_listing* L, const char* code, int64_t now)
{
    L->on = 0;
    if (!L->bus) return;
    if (queue_gone(L, code, now)) {
        nj_leaving* v = (nj_leaving*)malloc(sizeof *v);
        if (v) {
            v->bus = L->bus;
            v->since = now;
            v->next = L->leaving;
            L->leaving = v;
            forget_bus(L);
            return;
        }
    }
    L->bus->destroy(L->bus);
    forget_bus(L);
}

void nj_listing_close(nj_listing* L, const char* code)
{
    int64_t t_end = atyha_now_ms() + GONE_WAIT_MS;
    L->on = 0;
    while (L->leaving) {
        nj_leaving* v = L->leaving;
        L->leaving = v->next;
        wait_gone(v->bus, t_end);
        v->bus->destroy(v->bus);
        free(v);
    }
    if (!L->bus) return;
    if (queue_gone(L, code, atyha_now_ms())) wait_gone(L->bus, t_end);
    L->bus->destroy(L->bus);
    forget_bus(L);
}

void nj_listing_free(nj_listing* L)
{
    free(L->name);
    free(L->ann_name);
    memset(L, 0, sizeof *L);
}

/* ----------------------------------------------------------- the lister */

typedef struct lentry {
    char code[ATYHA_CODE_LEN + 1];
    char name[NAME_MAX_BYTES + 1];
    int n, max, pw, pow;
    int64_t seen;
    char pubkey[65];
} lentry;

/* spec 11.5: an accepted gone, kept 75 s so that older rooms of the same key
   (relays replay newest first) stay out */
typedef struct ltomb {
    char code[ATYHA_CODE_LEN + 1];
    char pubkey[65];
    int64_t created_at; /* seconds */
    int64_t seen;
} ltomb;

struct atyha_lister {
    atyha_bus* bus;
    int min_pow;
    int ready;
    int ls_sent;
    int64_t ls_at;
    int64_t clock; /* the latest time given: time only moves forward */
    int count;
    lentry e[ENTRIES_MAX]; /* sorted by code, byte order */
    int tcount;
    ltomb t[TOMBSTONES_MAX]; /* unordered */
};

atyha_lister* atyha_lister_open(const char* app, atyha_bus_open_fn open_fn, void* user, int min_pow)
{
    atyha_lister* l;
    char topic[65];
    if (min_pow > POW_MAX) return NULL;
    if (!app || !*app || strlen(app) > 64 || !open_fn || atyha_crypto_init()) return NULL;
    l = (atyha_lister*)calloc(1, sizeof *l);
    if (!l) return NULL;
    l->min_pow = min_pow <= 0 ? DEFAULT_MIN_POW : min_pow;
    l->clock = INT64_MIN;
    atyha_dir_topic(app, topic);
    l->bus = open_fn(user, topic);
    if (!l->bus) {
        free(l);
        return NULL;
    }
    return l;
}

static void remove_at(atyha_lister* l, int i)
{
    memmove(&l->e[i], &l->e[i + 1], (size_t)(l->count - i - 1) * sizeof l->e[0]);
    l->count--;
}

/* the entries whose last room is 75 s old or more go, and the tombstones as old */
static void expire(atyha_lister* l)
{
    int i = 0;
    while (i < l->count) {
        if (l->clock - l->e[i].seen >= LIFETIME_MS) remove_at(l, i);
        else i++;
    }
    i = 0;
    while (i < l->tcount) {
        if (l->clock - l->t[i].seen >= LIFETIME_MS) l->t[i] = l->t[--l->tcount];
        else i++;
    }
}

static int find_tomb(const atyha_lister* l, const char* code, const char* pubkey)
{
    int i;
    for (i = 0; i < l->tcount; i++)
        if (!strcmp(l->t[i].code, code) && !strcmp(l->t[i].pubkey, pubkey)) return i;
    return -1;
}

/* 11.5 item 4: records a tombstone for a gone; at most 256, the one received
   first (then the smallest code, then the smallest pubkey) goes */
static void bury(atyha_lister* l, const char* code, const char* pubkey, int64_t created_at)
{
    ltomb* d;
    int i = find_tomb(l, code, pubkey), low;
    if (i >= 0) {
        if (created_at > l->t[i].created_at) l->t[i].created_at = created_at;
        l->t[i].seen = l->clock;
        return;
    }
    if (l->tcount >= TOMBSTONES_MAX) {
        low = 0;
        for (i = 1; i < l->tcount; i++) {
            const ltomb* a = &l->t[i];
            const ltomb* w = &l->t[low];
            int c = strcmp(a->code, w->code);
            if (a->seen < w->seen || (a->seen == w->seen && (c < 0 || (c == 0 && strcmp(a->pubkey, w->pubkey) < 0))))
                low = i;
        }
        l->t[low] = l->t[--l->tcount];
    }
    d = &l->t[l->tcount++];
    memcpy(d->code, code, sizeof d->code);
    memcpy(d->pubkey, pubkey, sizeof d->pubkey);
    d->created_at = created_at;
    d->seen = l->clock;
}

/* the clock moves to now (never back), then the expired entries go */
static void clock_at(atyha_lister* l, int64_t now)
{
    if (now > l->clock) l->clock = now;
    expire(l);
}

static int find_code(const atyha_lister* l, const char* code)
{
    int i;
    for (i = 0; i < l->count; i++)
        if (!strcmp(l->e[i].code, code)) return i;
    return -1;
}

static void insert_entry(atyha_lister* l, const nj_dmsg* m, const char* pubkey, int pow, int64_t seen)
{
    lentry* x;
    int p = 0;
    while (p < l->count && strcmp(l->e[p].code, m->code) < 0) p++;
    memmove(&l->e[p + 1], &l->e[p], (size_t)(l->count - p) * sizeof l->e[0]);
    x = &l->e[p];
    memcpy(x->code, m->code, sizeof x->code);
    memcpy(x->name, m->name, m->name_len + 1);
    x->n = m->n;
    x->max = m->max;
    x->pw = m->pw;
    x->pow = pow;
    x->seen = seen;
    memcpy(x->pubkey, pubkey, 65);
    l->count++;
}

static void lister_message(atyha_lister* l, const atyha_bus_event* ev)
{
    uint8_t id[32];
    nj_dmsg m;
    int bits, i, idx, per_key = 0, min_i;
    if (!ev->id || !ev->pubkey || !ev->text || strlen(ev->id) != 64 || strlen(ev->pubkey) != 64) return;
    if (nj_unhex(ev->id, 64, id)) return;
    bits = nj_pow_bits(id);
    if (bits < l->min_pow) return;
    if (!within_skew(ev->created_at, l->clock)) return;
    if (nj_dir_parse(ev->text, &m)) return;

    if (m.type == NJ_DM_GONE) {
        bury(l, m.code, ev->pubkey, ev->created_at);
        idx = find_code(l, m.code);
        if (idx >= 0 && !strcmp(l->e[idx].pubkey, ev->pubkey)) remove_at(l, idx);
        return;
    }
    if (m.type != NJ_DM_ROOM) return;

    /* the room closed after this was sent: its gone came first (relays replay newest first), or in the same second */
    idx = find_tomb(l, m.code, ev->pubkey);
    if (idx >= 0 && ev->created_at <= l->t[idx].created_at) return;

    idx = find_code(l, m.code);
    if (idx >= 0) {
        /* first seen wins: only the same author replaces its entry */
        lentry* x = &l->e[idx];
        if (strcmp(x->pubkey, ev->pubkey)) return;
        x->n = m.n;
        x->max = m.max;
        x->pw = m.pw;
        memcpy(x->name, m.name, m.name_len + 1);
        x->pow = bits;
        x->seen = l->clock;
        return;
    }
    for (i = 0; i < l->count; i++)
        if (!strcmp(l->e[i].pubkey, ev->pubkey)) per_key++;
    if (per_key >= PER_KEY_MAX) return;
    if (l->count < ENTRIES_MAX) {
        insert_entry(l, &m, ev->pubkey, bits, l->clock);
        return;
    }
    /* full: the weakest entry (fewest bits; among those the oldest) makes room, if this one has more bits */
    min_i = 0;
    for (i = 1; i < l->count; i++) {
        const lentry* a = &l->e[i];
        const lentry* w = &l->e[min_i];
        if (a->pow < w->pow || (a->pow == w->pow && a->seen < w->seen)) min_i = i;
    }
    if (bits <= l->e[min_i].pow) return;
    remove_at(l, min_i);
    insert_entry(l, &m, ev->pubkey, bits, l->clock);
}

void atyha_lister_poll(atyha_lister* l, int64_t now)
{
    atyha_bus_event ev;
    int i;
    if (!l) return;
    clock_at(l, now);
    if (!l->bus) return;
    for (i = 0; i < DIR_POLL_MAX && l->bus->poll(l->bus, l->clock, &ev); i++) {
        if (ev.type == ATYHA_BUS_READY) l->ready = 1;
        else if (ev.type == ATYHA_BUS_MESSAGE && ev.text) lister_message(l, &ev);
    }
    if (l->ready && (!l->ls_sent || l->clock - l->ls_at >= LS_EVERY_MS)) {
        l->bus->publish(l->bus, "{\"v\":1,\"t\":\"ls\"}", l->clock);
        l->ls_sent = 1;
        l->ls_at = l->clock;
    }
}

size_t atyha_lister_count(atyha_lister* l, int64_t now)
{
    if (!l) return 0;
    clock_at(l, now);
    return (size_t)l->count;
}

int atyha_lister_get(atyha_lister* l, int64_t now, size_t index, atyha_room_entry* out)
{
    const lentry* x;
    if (!l || !out) return 0;
    clock_at(l, now);
    if (index >= (size_t)l->count) return 0;
    x = &l->e[index];
    memset(out, 0, sizeof *out);
    memcpy(out->code, x->code, sizeof out->code);
    memcpy(out->name, x->name, sizeof out->name);
    out->n = x->n;
    out->max = x->max;
    out->pw = x->pw;
    out->pow = x->pow;
    out->seen_ms = x->seen;
    return 1;
}

void atyha_lister_close(atyha_lister* l)
{
    if (!l) return;
    if (l->bus) l->bus->destroy(l->bus);
    free(l);
}
