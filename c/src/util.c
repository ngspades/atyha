/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__EMSCRIPTEN__)
#include <emscripten.h>
#else
#include <time.h>
#endif

#include "internal.h"
#include "atyha_crypto.h"

void nj_buf_reserve(nj_buf* b, size_t more)
{
    size_t want, cap;
    char* p;
    if (b->oom) return;
    want = b->n + more + 1;
    if (want <= b->cap) return;
    cap = b->cap ? b->cap : 64;
    while (cap < want) cap *= 2;
    p = (char*)realloc(b->p, cap);
    if (!p) {
        b->oom = 1;
        return;
    }
    b->p = p;
    b->cap = cap;
    b->p[b->n] = 0;
}

void nj_buf_put(nj_buf* b, const void* data, size_t len)
{
    nj_buf_reserve(b, len);
    if (b->oom) return;
    if (len) memcpy(b->p + b->n, data, len);
    b->n += len;
    b->p[b->n] = 0;
}

void nj_buf_puts(nj_buf* b, const char* s) { nj_buf_put(b, s, strlen(s)); }
void nj_buf_putc(nj_buf* b, char c) { nj_buf_put(b, &c, 1); }

void nj_buf_printf(nj_buf* b, const char* fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    nj_buf_reserve(b, (size_t)n);
    if (b->oom) return;
    va_start(ap, fmt);
    vsnprintf(b->p + b->n, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->n += (size_t)n;
}

void nj_buf_json_str(nj_buf* b, const char* s, size_t len)
{
    static const char hexd[] = "0123456789abcdef";
    size_t i, run = 0;
    nj_buf_putc(b, '"');
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        const char* esc = NULL;
        char u[7];
        if (c == '"') esc = "\\\"";
        else if (c == '\\') esc = "\\\\";
        else if (c == '\b') esc = "\\b";
        else if (c == '\f') esc = "\\f";
        else if (c == '\n') esc = "\\n";
        else if (c == '\r') esc = "\\r";
        else if (c == '\t') esc = "\\t";
        else if (c < 0x20) {
            u[0] = '\\', u[1] = 'u', u[2] = '0', u[3] = '0', u[4] = hexd[c >> 4], u[5] = hexd[c & 15], u[6] = 0;
            esc = u;
        }
        if (esc) {
            nj_buf_put(b, s + i - run, run);
            run = 0;
            nj_buf_puts(b, esc);
        } else {
            run++;
        }
    }
    nj_buf_put(b, s + len - run, run);
    nj_buf_putc(b, '"');
}

char* nj_buf_take(nj_buf* b)
{
    char* p;
    if (b->oom || !b->p) {
        free(b->p);
        memset(b, 0, sizeof *b);
        return NULL;
    }
    p = b->p;
    memset(b, 0, sizeof *b);
    return p;
}

void nj_buf_free(nj_buf* b)
{
    free(b->p);
    memset(b, 0, sizeof *b);
}

char* nj_strdup(const char* s)
{
    size_t n;
    char* p;
    if (!s) return NULL;
    n = strlen(s);
    p = (char*)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

void nj_hex(const uint8_t* in, size_t len, char* out)
{
    static const char hexd[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < len; i++) {
        out[2 * i] = hexd[in[i] >> 4];
        out[2 * i + 1] = hexd[in[i] & 15];
    }
    out[2 * len] = 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int nj_unhex(const char* in, size_t len, uint8_t* out)
{
    size_t i;
    if (len % 2) return -1;
    for (i = 0; i < len; i += 2) {
        int h = hexval(in[i]), l = hexval(in[i + 1]);
        if (h < 0 || l < 0) return -1;
        out[i / 2] = (uint8_t)(h << 4 | l);
    }
    return 0;
}

/* ---- base64url, no padding ---- */

static const char B64U[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

size_t atyha_b64u_encode(const uint8_t* in, size_t len, char* out, size_t cap)
{
    size_t need = len / 3 * 4 + (len % 3 ? len % 3 + 1 : 0);
    size_t i, o = 0;
    char tmp[4];
    for (i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        size_t k, chunk = len - i < 3 ? len - i : 3;
        if (chunk > 1) v |= (uint32_t)in[i + 1] << 8;
        if (chunk > 2) v |= in[i + 2];
        tmp[0] = B64U[v >> 18 & 63];
        tmp[1] = B64U[v >> 12 & 63];
        tmp[2] = B64U[v >> 6 & 63];
        tmp[3] = B64U[v & 63];
        for (k = 0; k < chunk + 1; k++, o++)
            if (o < cap) out[o] = tmp[k];
    }
    if (cap > need) out[need] = 0;
    return need;
}

static int b64val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

long atyha_b64u_decode(const char* in, size_t in_len, uint8_t* out, size_t cap)
{
    size_t i, o = 0, rem = in_len % 4;
    size_t need = in_len / 4 * 3 + (rem ? rem - 1 : 0);
    if (rem == 1) return -1;
    if (need > cap) return -1;
    for (i = 0; i < in_len; i += 4) {
        uint32_t v = 0;
        size_t k, chunk = in_len - i < 4 ? in_len - i : 4;
        for (k = 0; k < 4; k++) {
            int d = 0;
            if (k < chunk) {
                d = b64val(in[i + k]);
                if (d < 0) return -1;
            }
            v = v << 6 | (uint32_t)d;
        }
        if (chunk == 2 && (v & 0xffff)) return -1; /* trailing bits must be zero */
        if (chunk == 3 && (v & 0xff)) return -1;
        out[o++] = (uint8_t)(v >> 16);
        if (chunk > 2) out[o++] = (uint8_t)(v >> 8);
        if (chunk > 3) out[o++] = (uint8_t)v;
    }
    return (long)o;
}

/* ---- clock ---- */

int64_t atyha_now_ms(void)
{
#if defined(_WIN32)
    return (int64_t)GetTickCount64();
#elif defined(__EMSCRIPTEN__)
    return (int64_t)emscripten_get_now();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}
