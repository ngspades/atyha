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

#define DEFAULT_POW 18
#define DEFAULT_MIN_POW 16
#define POW_MAX 64
#define ANNOUNCE_MS 30000
#define LS_ANSWER_GAP_MS 10000
#define LS_DELAY_MS 2000
#define LS_EVERY_MS 20000
#define LIFETIME_MS 75000
#define SKEW_S 60
#define ENTRIES_MAX 256
#define PER_KEY_MAX 4
#define NAME_MAX_CP 32
#define NAME_MAX_BYTES 128
#define GONE_WAIT_MS 2000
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

/* ------------------------------------------------------------ messages */

/* the name rules of 11.2: at most 32 code points, no control characters */
static int name_ok(const char* s, size_t len)
{
    size_t i;
    int cp = 0;
    if (len > NAME_MAX_BYTES) return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) return 0;
        if (c == 0xc2 && i + 1 < len && (unsigned char)s[i + 1] >= 0x80 && (unsigned char)s[i + 1] <= 0x9f) return 0;
        if ((c & 0xc0) != 0x80) cp++;
    }
    return cp <= NAME_MAX_CP;
}

static int int_field(const nj_value* obj, const char* key, int lo, int hi, int* out)
{
    const nj_value* f = nj_get(obj, key);
    if (!f || f->type != NJ_NUMBER || f->num < lo || f->num > hi) return 0;
    if (f->num != (double)(int)f->num) return 0;
    *out = (int)f->num;
    return 1;
}

static int code_field(const nj_value* obj, char out[ATYHA_CODE_LEN + 1])
{
    const char* s = nj_get_str(obj, "code");
    char canon[ATYHA_CODE_LEN + 1];
    if (!s || !atyha_code_parse(s, canon) || strcmp(canon, s)) return 0;
    memcpy(out, canon, sizeof canon);
    return 1;
}

/* 0 when text is a directory message (spec 11.2), -1 otherwise */
int nj_dir_parse(const char* text, nj_dmsg* m)
{
    nj_value* v;
    const nj_value* f;
    const char* t;
    int ok = 0;
    memset(m, 0, sizeof *m);
    v = nj_parse(text, strlen(text));
    if (!v || v->type != NJ_OBJECT) goto done;
    f = nj_get(v, "v");
    if (!f || f->type != NJ_NUMBER || f->num != 1) goto done;
    t = nj_get_str(v, "t");
    if (!t) goto done;
    if (!strcmp(t, "ls")) {
        m->type = NJ_DM_LS;
    } else if (!strcmp(t, "gone")) {
        if (!code_field(v, m->code)) goto done;
        m->type = NJ_DM_GONE;
    } else if (!strcmp(t, "room")) {
        const nj_value* name = nj_get(v, "name");
        const nj_value* pw = nj_get(v, "pw");
        if (!code_field(v, m->code) || !name || name->type != NJ_STRING) goto done;
        if (!name_ok(name->str, name->len)) goto done;
        memcpy(m->name, name->str, name->len);
        m->name[name->len] = 0;
        m->name_len = name->len;
        if (!int_field(v, "max", 1, 255, &m->max)) goto done;
        if (!int_field(v, "n", 0, m->max, &m->n)) goto done;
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

/* the name as announced: control characters dropped, at most 32 code points */
static char* clean_name(const char* in)
{
    nj_buf b = {0};
    const unsigned char* s = (const unsigned char*)(in ? in : "");
    int cp = 0;
    size_t i;
    for (i = 0; s[i]; i++) {
        unsigned char c = s[i];
        if (c < 0x20 || c == 0x7f) continue;
        if (c == 0xc2 && s[i + 1] >= 0x80 && s[i + 1] <= 0x9f) {
            i++;
            continue;
        }
        if ((c & 0xc0) != 0x80) {
            if (cp == NAME_MAX_CP) break;
            cp++;
        }
        if (b.n >= NAME_MAX_BYTES) break;
        nj_buf_putc(&b, (char)c);
    }
    return nj_buf_take(&b);
}

void nj_listing_configure(nj_listing* L, const char* name, int n, int max, int pw, int pow)
{
    char* nm = clean_name(name);
    if (max < 1) max = 1;
    if (max > 255) max = 255;
    if (n < 0) n = 0;
    if (n > max) n = max;
    if (pow <= 0) pow = DEFAULT_POW;
    if (pow > POW_MAX) pow = POW_MAX;
    free(L->name);
    L->name = nm;
    L->n = n;
    L->max = max;
    L->pw = pw ? 1 : 0;
    L->pow = pow;
    L->on = 1;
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

void nj_listing_tick(nj_listing* L, const atyha_transport* tr, const char* app, const char* code, int room_open,
                     int64_t now)
{
    atyha_bus_event ev;
    char topic[65];
    int i, changed;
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
            if (!nj_dir_parse(ev.text, &m) && m.type == NJ_DM_LS && !L->ls_pending) {
                L->ls_pending = 1;
                L->ls_at = now + (int64_t)randombytes_uniform(LS_DELAY_MS + 1);
            }
        }
    }
    if (!L->ready || !L->bus->publish_pow) return;

    changed = !L->ann_valid || L->ann_n != L->n || L->ann_max != L->max || L->ann_pw != L->pw ||
              strcmp(L->ann_name, L->name ? L->name : "");
    if (changed || !L->room_sent || now - L->last_room >= ANNOUNCE_MS) announce(L, code, now);

    if (L->ls_pending && now >= L->ls_at) {
        L->ls_pending = 0;
        /* a room sent for another reason counts for this window */
        if (!L->room_sent || now - L->last_room >= LS_ANSWER_GAP_MS) announce(L, code, now);
    }
}

void nj_listing_close(nj_listing* L, const char* code)
{
    if (!L->bus) return;
    if (L->ready && L->room_sent && L->bus->publish_pow) {
        char* text = gone_text(code);
        if (text && !L->bus->publish_pow(L->bus, text, L->pow, atyha_now_ms())) {
            int64_t t0 = atyha_now_ms();
            atyha_bus_event ev;
            /* best effort: the proof of work is a fraction of a second; wait a bounded time for it */
            while (L->bus->pow_pending && L->bus->pow_pending(L->bus) && atyha_now_ms() - t0 < GONE_WAIT_MS)
                L->bus->poll(L->bus, atyha_now_ms(), &ev);
        }
        free(text);
    }
    L->bus->destroy(L->bus);
    L->bus = NULL;
    L->ready = 0;
    L->room_sent = 0;
    L->ls_pending = 0;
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

struct atyha_lister {
    atyha_bus* bus;
    int min_pow;
    int ready;
    int ls_sent;
    int64_t ls_at;
    int count;
    lentry e[ENTRIES_MAX];
};

atyha_lister* atyha_lister_open(const char* app, atyha_bus_open_fn open_fn, void* user, int min_pow)
{
    atyha_lister* l;
    char topic[65];
    if (!app || !*app || strlen(app) > 64 || !open_fn || atyha_crypto_init()) return NULL;
    l = (atyha_lister*)calloc(1, sizeof *l);
    if (!l) return NULL;
    l->min_pow = min_pow <= 0 ? DEFAULT_MIN_POW : min_pow;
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

static void expire(atyha_lister* l, int64_t now)
{
    int i = 0;
    while (i < l->count) {
        if (now - l->e[i].seen >= LIFETIME_MS) remove_at(l, i);
        else i++;
    }
}

static int find_code(const atyha_lister* l, const char* code)
{
    int i;
    for (i = 0; i < l->count; i++)
        if (!strcmp(l->e[i].code, code)) return i;
    return -1;
}

static void fill(lentry* x, const nj_dmsg* m, const char* pubkey, int pow, int64_t now)
{
    memcpy(x->code, m->code, sizeof x->code);
    memcpy(x->name, m->name, m->name_len + 1);
    x->n = m->n;
    x->max = m->max;
    x->pw = m->pw;
    x->pow = pow;
    x->seen = now;
    memcpy(x->pubkey, pubkey, 65);
}

static void lister_message(atyha_lister* l, const atyha_bus_event* ev, int64_t now)
{
    uint8_t id[32];
    nj_dmsg m;
    int bits, i, idx, per_key = 0, min_i;
    int64_t skew;
    if (!ev->id || !ev->pubkey || strlen(ev->id) != 64 || strlen(ev->pubkey) != 64) return;
    if (nj_unhex(ev->id, 64, id)) return;
    bits = nj_pow_bits(id);
    if (bits < l->min_pow) return;
    skew = ev->created_at - (int64_t)time(NULL);
    if (skew > SKEW_S || skew < -SKEW_S) return;
    if (nj_dir_parse(ev->text, &m)) return;

    if (m.type == NJ_DM_GONE) {
        idx = find_code(l, m.code);
        if (idx >= 0 && !strcmp(l->e[idx].pubkey, ev->pubkey)) remove_at(l, idx);
        return;
    }
    if (m.type != NJ_DM_ROOM) return;

    idx = find_code(l, m.code);
    if (idx >= 0) {
        /* first seen wins: only the same author replaces its entry */
        if (!strcmp(l->e[idx].pubkey, ev->pubkey)) fill(&l->e[idx], &m, ev->pubkey, bits, now);
        return;
    }
    for (i = 0; i < l->count; i++)
        if (!strcmp(l->e[i].pubkey, ev->pubkey)) per_key++;
    if (per_key >= PER_KEY_MAX) return;
    if (l->count < ENTRIES_MAX) {
        fill(&l->e[l->count], &m, ev->pubkey, bits, now);
        l->count++;
        return;
    }
    /* full: the entry with the fewest bits makes room, if this one has more */
    min_i = 0;
    for (i = 1; i < l->count; i++)
        if (l->e[i].pow < l->e[min_i].pow) min_i = i;
    if (bits <= l->e[min_i].pow) return;
    remove_at(l, min_i);
    fill(&l->e[l->count], &m, ev->pubkey, bits, now);
    l->count++;
}

void atyha_lister_poll(atyha_lister* l, int64_t now)
{
    atyha_bus_event ev;
    int i;
    if (!l) return;
    expire(l, now);
    if (!l->bus) return;
    for (i = 0; i < DIR_POLL_MAX && l->bus->poll(l->bus, now, &ev); i++) {
        if (ev.type == ATYHA_BUS_READY) l->ready = 1;
        else if (ev.type == ATYHA_BUS_MESSAGE && ev.text) lister_message(l, &ev, now);
    }
    if (l->ready && (!l->ls_sent || now - l->ls_at >= LS_EVERY_MS)) {
        l->bus->publish(l->bus, "{\"v\":1,\"t\":\"ls\"}", now);
        l->ls_sent = 1;
        l->ls_at = now;
    }
}

size_t atyha_lister_count(const atyha_lister* l) { return l ? (size_t)l->count : 0; }

int atyha_lister_get(const atyha_lister* l, size_t index, atyha_room_entry* out)
{
    const lentry* x;
    if (!l || !out || index >= (size_t)l->count) return 0;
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
