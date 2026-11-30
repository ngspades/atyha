/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   Codes (spec 3), topic (4), CPace, keys and sealing (5), on libsodium. */
#include <stdlib.h>
#include <string.h>

#include <sodium.h>

#include "internal.h"
#include "atyha_crypto.h"

int atyha_crypto_init(void) { return sodium_init() < 0 ? -1 : 0; }

/* ---------------------------------------------------------------- lv_cat */

static size_t leb128(size_t n, uint8_t out[10])
{
    size_t k = 0;
    do {
        uint8_t b = (uint8_t)(n & 0x7f);
        n >>= 7;
        if (n) b |= 0x80;
        out[k++] = b;
    } while (n);
    return k;
}

size_t atyha_lv_cat(uint8_t* out, size_t cap, int n, const uint8_t* const* parts, const size_t* lens)
{
    size_t at = 0;
    int i;
    for (i = 0; i < n; i++) {
        uint8_t l[10];
        size_t k = leb128(lens[i], l), j;
        for (j = 0; j < k; j++, at++)
            if (at < cap) out[at] = l[j];
        for (j = 0; j < lens[i]; j++, at++)
            if (at < cap) out[at] = parts[i][j];
    }
    return at;
}

static size_t lv_str2(const char* a, const char* b, uint8_t* out, size_t cap)
{
    const uint8_t* parts[2];
    size_t lens[2];
    parts[0] = (const uint8_t*)a;
    parts[1] = (const uint8_t*)(b ? b : "");
    lens[0] = strlen(a);
    lens[1] = strlen((const char*)parts[1]);
    return atyha_lv_cat(out, cap, 2, parts, lens);
}

size_t atyha_prs(const char* code, const char* password, uint8_t* out, size_t cap)
{
    return lv_str2(code, password, out, cap);
}

size_t atyha_ci(const char* app, uint8_t* out, size_t cap) { return lv_str2(ATYHA_PROTOCOL, app, out, cap); }

/* ----------------------------------------------------------------- codes */

void atyha_code_generate(char out[ATYHA_CODE_LEN + 1])
{
    int n = 0;
    atyha_crypto_init();
    while (n < ATYHA_CODE_LEN) {
        uint8_t r[16];
        size_t i;
        randombytes_buf(r, sizeof r);
        for (i = 0; i < sizeof r && n < ATYHA_CODE_LEN; i++)
            if (r[i] < 250) out[n++] = ATYHA_ALPHABET[r[i] % 25];
        sodium_memzero(r, sizeof r);
    }
    out[ATYHA_CODE_LEN] = 0;
}

static int is_alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

/* the length of a White_Space character at s (UTF-8), or 0 */
static size_t white_at(const char* s, const char* end)
{
    const unsigned char* u = (const unsigned char*)s;
    size_t n = (size_t)(end - s);
    unsigned cp;
    if (!n) return 0;
    if ((u[0] >= 0x09 && u[0] <= 0x0d) || u[0] == 0x20) return 1;
    if (n >= 2 && u[0] == 0xc2 && (u[1] == 0x85 || u[1] == 0xa0)) return 2;
    if (n >= 3 && (u[0] & 0xf0) == 0xe0 && (u[1] & 0xc0) == 0x80 && (u[2] & 0xc0) == 0x80) {
        cp = (unsigned)(u[0] & 0x0f) << 12 | (unsigned)(u[1] & 0x3f) << 6 | (u[2] & 0x3f);
        if (cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200a) || cp == 0x2028 || cp == 0x2029 || cp == 0x202f ||
            cp == 0x205f || cp == 0x3000)
            return 3;
    }
    return 0;
}

int atyha_code_parse(const char* text, char out[ATYHA_CODE_LEN + 1])
{
    const char* s = text;
    const char* end;
    int n = 0;
    out[0] = 0;
    if (!text) return 0;
    /* step 0: surrounding white space (Unicode White_Space) */
    end = s + strlen(s);
    for (;;) {
        size_t k = white_at(s, end);
        if (!k) break;
        s += k;
    }
    while (end > s) {
        size_t k = 0, back;
        for (back = 1; back <= 3 && (size_t)(end - s) >= back && !k; back++)
            if (white_at(end - back, end) == back) k = back;
        if (!k) break;
        end -= k;
    }
    /* a URI scheme: [A-Za-z][A-Za-z0-9+.-]*:// */
    if (is_alpha(*s)) {
        const char* p = s + 1;
        while (p < end && (is_alpha(*p) || (*p >= '0' && *p <= '9') || *p == '+' || *p == '.' || *p == '-')) p++;
        if (end - p >= 3 && p[0] == ':' && p[1] == '/' && p[2] == '/') s = p + 3;
    }
    for (; s < end; s++) {
        char c = *s;
        if (c == '-' || c == ' ' || c == '\t') continue;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (!c || !strchr(ATYHA_ALPHABET, c) || n == ATYHA_CODE_LEN) {
            out[0] = 0;
            return 0;
        }
        out[n++] = c;
    }
    if (n != ATYHA_CODE_LEN) {
        out[0] = 0;
        return 0;
    }
    out[n] = 0;
    return 1;
}

void atyha_code_display(const char* code, char out[ATYHA_CODE_LEN + 2])
{
    if (code && strlen(code) == ATYHA_CODE_LEN) {
        memcpy(out, code, 4);
        out[4] = '-';
        memcpy(out + 5, code + 4, 4);
        out[9] = 0;
    } else {
        size_t n = code ? strlen(code) : 0;
        if (n > ATYHA_CODE_LEN + 1) n = ATYHA_CODE_LEN + 1;
        if (n) memcpy(out, code, n);
        out[n] = 0;
    }
}

void atyha_topic(const char* app, const char* code, char out[65])
{
    const char* label = "atyha/1 topic";
    const uint8_t* parts[3];
    size_t lens[3], n;
    uint8_t* buf;
    uint8_t h[32];
    parts[0] = (const uint8_t*)label, lens[0] = strlen(label);
    parts[1] = (const uint8_t*)app, lens[1] = strlen(app);
    parts[2] = (const uint8_t*)code, lens[2] = strlen(code);
    n = atyha_lv_cat(NULL, 0, 3, parts, lens);
    buf = (uint8_t*)malloc(n);
    if (!buf) {
        out[0] = 0;
        return;
    }
    atyha_lv_cat(buf, n, 3, parts, lens);
    crypto_hash_sha256(h, buf, n);
    free(buf);
    nj_hex(h, 32, out);
}

/* ----------------------------------------------------------------- CPace */

static const char DSI[] = "CPaceRistretto255";
static const char DSI_ISK[] = "CPaceRistretto255_ISK";
#define S_IN_BYTES 128

size_t atyha_cpace_generator_string(const uint8_t* prs, size_t prs_len, const uint8_t* ci, size_t ci_len,
                                     const uint8_t* sid, size_t sid_len, uint8_t* out, size_t cap)
{
    uint8_t l[10];
    size_t dsi_len = sizeof DSI - 1;
    size_t pre = leb128(prs_len, l) + prs_len + leb128(dsi_len, l) + dsi_len;
    size_t zpad = S_IN_BYTES - 1 > pre ? S_IN_BYTES - 1 - pre : 0;
    static const uint8_t zeros[S_IN_BYTES] = {0};
    const uint8_t* parts[5];
    size_t lens[5];
    parts[0] = (const uint8_t*)DSI, lens[0] = dsi_len;
    parts[1] = prs, lens[1] = prs_len;
    parts[2] = zeros, lens[2] = zpad;
    parts[3] = ci, lens[3] = ci_len;
    parts[4] = sid, lens[4] = sid_len;
    return atyha_lv_cat(out, cap, 5, parts, lens);
}

int atyha_cpace_generator(const uint8_t* prs, size_t prs_len, const uint8_t* ci, size_t ci_len,
                           const uint8_t* sid, size_t sid_len, uint8_t g[32])
{
    size_t n = atyha_cpace_generator_string(prs, prs_len, ci, ci_len, sid, sid_len, NULL, 0);
    uint8_t* s = (uint8_t*)malloc(n);
    uint8_t h[64];
    if (!s) return -1;
    atyha_cpace_generator_string(prs, prs_len, ci, ci_len, sid, sid_len, s, n);
    crypto_hash_sha512(h, s, n);
    sodium_memzero(s, n); /* holds the password */
    free(s);
    /* RFC 9496 element derivation from 64 bytes */
    crypto_core_ristretto255_from_hash(g, h);
    sodium_memzero(h, sizeof h);
    return 0;
}

void atyha_cpace_sample_scalar(uint8_t y[32])
{
    for (;;) {
        int i, zero = 1;
        randombytes_buf(y, 32);
        y[31] &= 0x0f; /* < 2^252 < the group order */
        for (i = 0; i < 32; i++)
            if (y[i]) zero = 0;
        if (!zero) return;
    }
}

/* libsodium's crypto_scalarmult_ristretto255 clears the scalar's top bit
   (a no-op below 2^252), refuses an input that does not decode and a result
   that is the identity: CPace's scalar_mult_vfy for our scalars */
int atyha_cpace_share(const uint8_t g[32], const uint8_t y[32], uint8_t Y[32])
{
    return crypto_scalarmult_ristretto255(Y, y, g) == 0 ? 0 : -1;
}

int atyha_cpace_scalar_mult_vfy(const uint8_t y[32], const uint8_t X[32], uint8_t K[32])
{
    if (y[31] & 0xf0) {
        /* a scalar of ours never has these bits; reduce anything else */
        uint8_t wide[64] = {0}, r[32];
        int ok;
        memcpy(wide, y, 32);
        crypto_core_ristretto255_scalar_reduce(r, wide);
        ok = crypto_scalarmult_ristretto255(K, r, X) == 0;
        sodium_memzero(r, sizeof r);
        return ok ? 0 : -1;
    }
    return crypto_scalarmult_ristretto255(K, y, X) == 0 ? 0 : -1;
}

void atyha_cpace_isk(const uint8_t* sid, size_t sid_len, const uint8_t K[32], const uint8_t Ya[32],
                      const uint8_t Yb[32], uint8_t isk[64])
{
    uint8_t buf[256];
    const uint8_t* parts[3];
    size_t lens[3], n;
    crypto_hash_sha512_state st;
    crypto_hash_sha512_init(&st);
    parts[0] = (const uint8_t*)DSI_ISK, lens[0] = sizeof DSI_ISK - 1;
    parts[1] = sid, lens[1] = sid_len;
    parts[2] = K, lens[2] = 32;
    n = atyha_lv_cat(NULL, 0, 3, parts, lens);
    if (n <= sizeof buf) {
        atyha_lv_cat(buf, sizeof buf, 3, parts, lens);
        crypto_hash_sha512_update(&st, buf, n);
    } else {
        uint8_t l[10];
        int i;
        for (i = 0; i < 3; i++) {
            crypto_hash_sha512_update(&st, l, leb128(lens[i], l));
            crypto_hash_sha512_update(&st, parts[i], lens[i]);
        }
    }
    /* transcript_ir: lv_cat(Ya, ADa) || lv_cat(Yb, ADb), AD empty */
    buf[0] = 32;
    memcpy(buf + 1, Ya, 32);
    buf[33] = 0;
    buf[34] = 32;
    memcpy(buf + 35, Yb, 32);
    buf[67] = 0;
    crypto_hash_sha512_update(&st, buf, 68);
    crypto_hash_sha512_final(&st, isk);
    sodium_memzero(buf, sizeof buf);
}

/* ------------------------------------------------------------------ keys */

static void hkdf32(const uint8_t* ikm, size_t ikm_len, const uint8_t* salt, size_t salt_len, const char* info,
                   uint8_t out[32])
{
    uint8_t prk[32];
    uint8_t one = 1;
    crypto_auth_hmacsha256_state st;
    /* extract: PRK = HMAC(salt, IKM) */
    crypto_auth_hmacsha256_init(&st, salt, salt_len);
    crypto_auth_hmacsha256_update(&st, ikm, ikm_len);
    crypto_auth_hmacsha256_final(&st, prk);
    /* expand, one block: T(1) = HMAC(PRK, info || 0x01) */
    crypto_auth_hmacsha256_init(&st, prk, sizeof prk);
    crypto_auth_hmacsha256_update(&st, (const uint8_t*)info, strlen(info));
    crypto_auth_hmacsha256_update(&st, &one, 1);
    crypto_auth_hmacsha256_final(&st, out);
    sodium_memzero(prk, sizeof prk);
    sodium_memzero(&st, sizeof st);
}

void atyha_keys(const uint8_t isk[64], const uint8_t* sid, size_t sid_len, uint8_t k_hj[32], uint8_t k_jh[32])
{
    hkdf32(isk, 64, sid, sid_len, "atyha/1 host to joiner", k_hj);
    hkdf32(isk, 64, sid, sid_len, "atyha/1 joiner to host", k_jh);
}

/* --------------------------------------------------------------- sealing */

static size_t aad_of(const char* t, const uint8_t sid[16], uint8_t out[64])
{
    const uint8_t* parts[3];
    size_t lens[3];
    parts[0] = (const uint8_t*)ATYHA_PROTOCOL, lens[0] = strlen(ATYHA_PROTOCOL);
    parts[1] = (const uint8_t*)t, lens[1] = strlen(t);
    parts[2] = sid, lens[2] = 16;
    return atyha_lv_cat(out, 64, 3, parts, lens);
}

size_t atyha_seal(const uint8_t key[32], int n, const char* t, const uint8_t sid[16], const uint8_t* plain,
                   size_t plain_len, char* out, size_t cap)
{
    uint8_t nonce[crypto_aead_chacha20poly1305_ietf_NPUBBYTES] = {0};
    uint8_t aad[64];
    size_t aad_len = aad_of(t, sid, aad);
    size_t clen = plain_len + crypto_aead_chacha20poly1305_ietf_ABYTES;
    size_t need = clen / 3 * 4 + (clen % 3 ? clen % 3 + 1 : 0);
    uint8_t* c;
    unsigned long long got = 0;
    if (cap <= need) return need;
    c = (uint8_t*)malloc(clen);
    if (!c) return 0;
    nonce[11] = (uint8_t)n;
    crypto_aead_chacha20poly1305_ietf_encrypt(c, &got, plain, plain_len, aad, aad_len, NULL, nonce, key);
    atyha_b64u_encode(c, (size_t)got, out, cap);
    free(c);
    return need;
}

long atyha_open(const uint8_t key[32], int n, const char* t, const uint8_t sid[16], const char* c, uint8_t* plain,
                 size_t cap)
{
    uint8_t nonce[crypto_aead_chacha20poly1305_ietf_NPUBBYTES] = {0};
    uint8_t aad[64];
    size_t aad_len = aad_of(t, sid, aad), clen_max = strlen(c), mlen;
    long clen;
    uint8_t *cbuf, *m;
    unsigned long long got = 0;
    int ok;
    cbuf = (uint8_t*)malloc(clen_max + 1);
    if (!cbuf) return -1;
    clen = atyha_b64u_decode(c, clen_max, cbuf, clen_max);
    if (clen < (long)crypto_aead_chacha20poly1305_ietf_ABYTES) {
        free(cbuf);
        return -1;
    }
    mlen = (size_t)clen - crypto_aead_chacha20poly1305_ietf_ABYTES;
    m = (uint8_t*)malloc(mlen + 1);
    if (!m) {
        free(cbuf);
        return -1;
    }
    nonce[11] = (uint8_t)n;
    ok = crypto_aead_chacha20poly1305_ietf_decrypt(m, &got, NULL, cbuf, (unsigned long long)clen, aad, aad_len, nonce,
                                                   key) == 0;
    free(cbuf);
    if (!ok) {
        free(m);
        return -1;
    }
    if (plain && cap) {
        size_t k = got < cap ? (size_t)got : cap;
        memcpy(plain, m, k);
        if (k < cap) plain[k] = 0;
    }
    free(m);
    return (long)got;
}
