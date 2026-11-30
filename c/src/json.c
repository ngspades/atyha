/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   A small strict JSON parser (RFC 8259): one value, no trailing text, UTF-8
   checked, \u escapes decoded (surrogate pairs joined, lone ones refused),
   nesting at most 64 deep. Every value keeps its span in the source, so an
   object can be handed on as the text it came as. */
#include <stdlib.h>
#include <string.h>

#include "internal.h"

#define MAX_DEPTH 64

typedef struct {
    const char* s;
    size_t n, i;
    int depth;
} parser;

static void skip_ws(parser* p)
{
    while (p->i < p->n) {
        char c = p->s[p->i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->i++;
        else break;
    }
}

static nj_value* new_value(nj_type t, parser* p)
{
    nj_value* v = (nj_value*)calloc(1, sizeof *v);
    if (v) {
        v->type = t;
        v->raw = p->s + p->i;
    }
    return v;
}

void nj_free(nj_value* v)
{
    while (v) {
        nj_value* next = v->next;
        nj_free(v->child);
        free(v->str);
        free(v->key);
        free(v);
        v = next;
    }
}

/* the length of the UTF-8 sequence at s (n bytes left), or 0 when invalid */
static size_t utf8_len(const unsigned char* s, size_t n)
{
    unsigned c = s[0];
    if (c < 0x80) return 1;
    if (c >= 0xc2 && c <= 0xdf) return n >= 2 && (s[1] & 0xc0) == 0x80 ? 2 : 0;
    if (c >= 0xe0 && c <= 0xef) {
        if (n < 3 || (s[1] & 0xc0) != 0x80 || (s[2] & 0xc0) != 0x80) return 0;
        if (c == 0xe0 && s[1] < 0xa0) return 0; /* overlong */
        if (c == 0xed && s[1] >= 0xa0) return 0; /* surrogate */
        return 3;
    }
    if (c >= 0xf0 && c <= 0xf4) {
        if (n < 4 || (s[1] & 0xc0) != 0x80 || (s[2] & 0xc0) != 0x80 || (s[3] & 0xc0) != 0x80) return 0;
        if (c == 0xf0 && s[1] < 0x90) return 0;
        if (c == 0xf4 && s[1] >= 0x90) return 0;
        return 4;
    }
    return 0;
}

static int hex4(parser* p, unsigned* out)
{
    unsigned v = 0;
    int k;
    if (p->i + 4 > p->n) return -1;
    for (k = 0; k < 4; k++) {
        char c = p->s[p->i++];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

static void put_utf8(nj_buf* b, unsigned cp)
{
    char u[4];
    if (cp < 0x80) {
        u[0] = (char)cp;
        nj_buf_put(b, u, 1);
    } else if (cp < 0x800) {
        u[0] = (char)(0xc0 | cp >> 6);
        u[1] = (char)(0x80 | (cp & 63));
        nj_buf_put(b, u, 2);
    } else if (cp < 0x10000) {
        u[0] = (char)(0xe0 | cp >> 12);
        u[1] = (char)(0x80 | (cp >> 6 & 63));
        u[2] = (char)(0x80 | (cp & 63));
        nj_buf_put(b, u, 3);
    } else {
        u[0] = (char)(0xf0 | cp >> 18);
        u[1] = (char)(0x80 | (cp >> 12 & 63));
        u[2] = (char)(0x80 | (cp >> 6 & 63));
        u[3] = (char)(0x80 | (cp & 63));
        nj_buf_put(b, u, 4);
    }
}

/* at the opening quote; the decoded string in *out (malloc'd) */
static int parse_string(parser* p, char** out, size_t* out_len)
{
    nj_buf b = {0};
    p->i++; /* " */
    nj_buf_reserve(&b, 16);
    for (;;) {
        unsigned char c;
        if (p->i >= p->n) goto fail;
        c = (unsigned char)p->s[p->i];
        if (c == '"') {
            p->i++;
            break;
        }
        if (c < 0x20) goto fail;
        if (c == '\\') {
            char e;
            p->i++;
            if (p->i >= p->n) goto fail;
            e = p->s[p->i++];
            switch (e) {
            case '"': nj_buf_putc(&b, '"'); break;
            case '\\': nj_buf_putc(&b, '\\'); break;
            case '/': nj_buf_putc(&b, '/'); break;
            case 'b': nj_buf_putc(&b, '\b'); break;
            case 'f': nj_buf_putc(&b, '\f'); break;
            case 'n': nj_buf_putc(&b, '\n'); break;
            case 'r': nj_buf_putc(&b, '\r'); break;
            case 't': nj_buf_putc(&b, '\t'); break;
            case 'u': {
                unsigned cp, lo;
                if (hex4(p, &cp)) goto fail;
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    if (p->i + 2 > p->n || p->s[p->i] != '\\' || p->s[p->i + 1] != 'u') goto fail;
                    p->i += 2;
                    if (hex4(p, &lo) || lo < 0xdc00 || lo > 0xdfff) goto fail;
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                    goto fail;
                }
                put_utf8(&b, cp);
                break;
            }
            default: goto fail;
            }
        } else {
            size_t k = utf8_len((const unsigned char*)p->s + p->i, p->n - p->i);
            if (!k) goto fail;
            nj_buf_put(&b, p->s + p->i, k);
            p->i += k;
        }
    }
    if (b.oom) goto fail;
    *out_len = b.n;
    *out = nj_buf_take(&b);
    return *out ? 0 : -1;
fail:
    nj_buf_free(&b);
    return -1;
}

static int parse_number(parser* p, double* out)
{
    size_t start = p->i;
    double mant = 0, scale = 1;
    int neg = 0, eneg = 0, ex = 0;
    if (p->s[p->i] == '-') {
        neg = 1;
        p->i++;
    }
    if (p->i >= p->n) return -1;
    if (p->s[p->i] == '0') {
        p->i++;
    } else if (p->s[p->i] >= '1' && p->s[p->i] <= '9') {
        while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') mant = mant * 10 + (p->s[p->i++] - '0');
    } else {
        return -1;
    }
    if (p->i < p->n && p->s[p->i] == '.') {
        p->i++;
        if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') return -1;
        while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') {
            scale /= 10;
            mant += (p->s[p->i++] - '0') * scale;
        }
    }
    if (p->i < p->n && (p->s[p->i] == 'e' || p->s[p->i] == 'E')) {
        p->i++;
        if (p->i < p->n && (p->s[p->i] == '+' || p->s[p->i] == '-')) eneg = p->s[p->i++] == '-';
        if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') return -1;
        while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') {
            if (ex < 100000) ex = ex * 10 + (p->s[p->i] - '0');
            p->i++;
        }
        while (ex-- > 0) {
            mant = eneg ? mant / 10 : mant * 10;
            if (mant == 0 || mant > 1e308) break;
        }
    }
    (void)start;
    *out = neg ? -mant : mant;
    return 0;
}

static nj_value* parse_value(parser* p);

static int literal(parser* p, const char* word)
{
    size_t k = strlen(word);
    if (p->n - p->i < k || memcmp(p->s + p->i, word, k)) return -1;
    p->i += k;
    return 0;
}

static nj_value* parse_value(parser* p)
{
    nj_value* v = NULL;
    char c;
    skip_ws(p);
    if (p->i >= p->n) return NULL;
    c = p->s[p->i];
    if (c == '{' || c == '[') {
        nj_value** tail;
        int obj = c == '{';
        if (++p->depth > MAX_DEPTH) return NULL;
        v = new_value(obj ? NJ_OBJECT : NJ_ARRAY, p);
        if (!v) return NULL;
        tail = &v->child;
        p->i++;
        skip_ws(p);
        if (p->i < p->n && p->s[p->i] == (obj ? '}' : ']')) {
            p->i++;
        } else {
            for (;;) {
                nj_value* item;
                char* key = NULL;
                size_t key_len = 0;
                if (obj) {
                    skip_ws(p);
                    if (p->i >= p->n || p->s[p->i] != '"' || parse_string(p, &key, &key_len)) goto fail;
                    skip_ws(p);
                    if (p->i >= p->n || p->s[p->i] != ':') {
                        free(key);
                        goto fail;
                    }
                    p->i++;
                }
                item = parse_value(p);
                if (!item) {
                    free(key);
                    goto fail;
                }
                item->key = key;
                item->key_len = key_len;
                *tail = item;
                tail = &item->next;
                v->count++;
                skip_ws(p);
                if (p->i >= p->n) goto fail;
                if (p->s[p->i] == ',') {
                    p->i++;
                    continue;
                }
                if (p->s[p->i] == (obj ? '}' : ']')) {
                    p->i++;
                    break;
                }
                goto fail;
            }
        }
        p->depth--;
    } else if (c == '"') {
        v = new_value(NJ_STRING, p);
        if (!v || parse_string(p, &v->str, &v->len)) goto fail;
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        v = new_value(NJ_NUMBER, p);
        if (!v || parse_number(p, &v->num)) goto fail;
    } else if (c == 't') {
        v = new_value(NJ_TRUE, p);
        if (!v || literal(p, "true")) goto fail;
    } else if (c == 'f') {
        v = new_value(NJ_FALSE, p);
        if (!v || literal(p, "false")) goto fail;
    } else if (c == 'n') {
        v = new_value(NJ_NULL, p);
        if (!v || literal(p, "null")) goto fail;
    } else {
        return NULL;
    }
    v->raw_len = (size_t)(p->s + p->i - v->raw);
    return v;
fail:
    nj_free(v);
    return NULL;
}

nj_value* nj_parse(const char* text, size_t len)
{
    parser p;
    nj_value* v;
    if (!text) return NULL;
    p.s = text;
    p.n = len;
    p.i = 0;
    p.depth = 0;
    v = parse_value(&p);
    if (!v) return NULL;
    skip_ws(&p);
    if (p.i != p.n) {
        nj_free(v);
        return NULL;
    }
    return v;
}

nj_value* nj_get(const nj_value* obj, const char* key)
{
    nj_value *c, *found = NULL;
    size_t k;
    if (!obj || obj->type != NJ_OBJECT) return NULL;
    k = strlen(key);
    for (c = obj->child; c; c = c->next)
        if (c->key_len == k && !memcmp(c->key, key, k)) found = c;
    return found;
}

nj_value* nj_at(const nj_value* arr, size_t index)
{
    nj_value* c;
    if (!arr || arr->type != NJ_ARRAY) return NULL;
    for (c = arr->child; c && index; c = c->next) index--;
    return c;
}

const char* nj_get_str(const nj_value* obj, const char* key)
{
    nj_value* v = nj_get(obj, key);
    return v && v->type == NJ_STRING ? v->str : NULL;
}

int nj_is_object_text(const char* text)
{
    nj_value* v = text ? nj_parse(text, strlen(text)) : NULL;
    int ok = v && v->type == NJ_OBJECT;
    nj_free(v);
    return ok;
}
