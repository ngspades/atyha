/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   Proof of work for the directory (spec 11.3, NIP-13): counting the leading
   zero bits of an event id, and an incremental search for a counter that
   gives an id enough of them. The search is budgeted (a few thousand hashes
   per call) so that it never blocks the program's frame. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sodium.h>

#include "internal.h"

#define MAX_TARGET 64

int nj_pow_bits(const uint8_t id[32])
{
    int bits = 0, i;
    for (i = 0; i < 32; i++) {
        unsigned c = id[i];
        int b = 0;
        if (!c) {
            bits += 8;
            continue;
        }
        while (!(c & 0x80)) {
            b++;
            c <<= 1;
        }
        return bits + b;
    }
    return bits;
}

struct nj_miner {
    char* head; /* [0,"pk",created,kind,[["x","topic"],["nonce","  */
    size_t head_len;
    char* tail; /* ","target"]],content] */
    size_t tail_len;
    char* buf;  /* scratch: head, the counter, tail */
    size_t cap;
    char* content;
    char pubkey[65];
    char topic[65];
    int64_t created;
    int target;
    uint64_t nonce;
    int found;
    uint8_t id[32];
};

nj_miner* nj_miner_new(const char* pubkey_hex, int64_t created_at, const char* topic, const char* content, int target)
{
    nj_miner* m;
    nj_buf h = {0}, t = {0};
    if (!pubkey_hex || strlen(pubkey_hex) != 64 || !topic || strlen(topic) > 64 || !content) return NULL;
    if (target < 0 || target > MAX_TARGET) return NULL;
    m = (nj_miner*)calloc(1, sizeof *m);
    if (!m) return NULL;
    strcpy(m->pubkey, pubkey_hex);
    strcpy(m->topic, topic);
    m->created = created_at;
    m->target = target;
    m->content = nj_strdup(content);

    nj_buf_puts(&h, "[0,\"");
    nj_buf_puts(&h, pubkey_hex);
    nj_buf_printf(&h, "\",%lld,%d,", (long long)created_at, 21490);
    nj_buf_puts(&h, "[[\"x\",");
    nj_buf_json_str(&h, topic, strlen(topic));
    nj_buf_puts(&h, "],[\"nonce\",\"");

    nj_buf_printf(&t, "\",\"%d\"]],", target);
    nj_buf_json_str(&t, content, strlen(content));
    nj_buf_putc(&t, ']');

    m->head_len = h.n;
    m->head = nj_buf_take(&h);
    m->tail_len = t.n;
    m->tail = nj_buf_take(&t);
    m->cap = m->head_len + m->tail_len + 24;
    m->buf = (char*)malloc(m->cap);
    if (!m->head || !m->tail || !m->buf || !m->content) {
        nj_miner_free(m);
        return NULL;
    }
    return m;
}

void nj_miner_free(nj_miner* m)
{
    if (!m) return;
    free(m->head);
    free(m->tail);
    free(m->buf);
    free(m->content);
    free(m);
}

int nj_miner_run(nj_miner* m, int budget)
{
    if (m->found) return 1;
    while (budget-- > 0) {
        char digits[24];
        int dl = snprintf(digits, sizeof digits, "%llu", (unsigned long long)m->nonce);
        size_t n = 0;
        memcpy(m->buf, m->head, m->head_len);
        n = m->head_len;
        memcpy(m->buf + n, digits, (size_t)dl);
        n += (size_t)dl;
        memcpy(m->buf + n, m->tail, m->tail_len);
        n += m->tail_len;
        crypto_hash_sha256(m->id, (const unsigned char*)m->buf, n);
        if (nj_pow_bits(m->id) >= m->target) {
            m->found = 1;
            return 1;
        }
        m->nonce++;
    }
    return 0;
}

void nj_miner_skip(nj_miner* m)
{
    m->nonce++;
    m->found = 0;
}

uint64_t nj_miner_nonce(const nj_miner* m) { return m->nonce; }
const uint8_t* nj_miner_id(const nj_miner* m) { return m->id; }
int64_t nj_miner_created(const nj_miner* m) { return m->created; }
const char* nj_miner_content(const nj_miner* m) { return m->content; }
const char* nj_miner_pubkey(const nj_miner* m) { return m->pubkey; }

char* nj_miner_tags(const nj_miner* m)
{
    nj_buf b = {0};
    nj_buf_puts(&b, "[[\"x\",");
    nj_buf_json_str(&b, m->topic, strlen(m->topic));
    nj_buf_printf(&b, "],[\"nonce\",\"%llu\",\"%d\"]]", (unsigned long long)m->nonce, m->target);
    return nj_buf_take(&b);
}
