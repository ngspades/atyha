/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors */
#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "message.h"
#include "atyha_crypto.h"

static const char* const NAMES[] = {"", "hello", "pake", "offer", "answer", "reject"};

const char* nj_msg_type_name(int t) { return t >= NJ_HELLO && t <= NJ_REJECT ? NAMES[t] : ""; }

static int id16(const nj_value* v, char out[NJ_ID_B64], uint8_t bytes[16])
{
    uint8_t tmp[16];
    if (!v || v->type != NJ_STRING || v->len != 22) return 0;
    if (atyha_b64u_decode(v->str, v->len, bytes ? bytes : tmp, 16) != 16) return 0;
    memcpy(out, v->str, 23);
    return 1;
}

int nj_msg_parse(const char* text, nj_msg* out)
{
    nj_value *m, *v, *t, *Y, *c;
    int i, type = 0;
    memset(out, 0, sizeof *out);
    m = nj_parse(text, strlen(text));
    if (!m || m->type != NJ_OBJECT) goto fail;
    v = nj_get(m, "v");
    if (!v || v->type != NJ_NUMBER || v->num != 1) goto fail;
    t = nj_get(m, "t");
    if (!t || t->type != NJ_STRING) goto fail;
    for (i = NJ_HELLO; i <= NJ_REJECT; i++)
        if (!strcmp(t->str, NAMES[i])) type = i;
    if (!type) goto fail;
    out->t = type;
    if (!id16(nj_get(m, "sid"), out->sid, out->sid_bytes) || !id16(nj_get(m, "from"), out->from, NULL)) goto fail;
    if (type != NJ_HELLO && !id16(nj_get(m, "to"), out->to, NULL)) goto fail;
    if (type == NJ_HELLO || type == NJ_PAKE) {
        Y = nj_get(m, "Y");
        if (!Y || Y->type != NJ_STRING || atyha_b64u_decode(Y->str, Y->len, out->Y, 32) != 32) goto fail;
        out->has_Y = 1;
    }
    if (type != NJ_HELLO) {
        long n;
        uint8_t* scratch;
        c = nj_get(m, "c");
        if (!c || c->type != NJ_STRING) goto fail;
        scratch = (uint8_t*)malloc(c->len + 1);
        if (!scratch) goto fail;
        n = atyha_b64u_decode(c->str, c->len, scratch, c->len);
        free(scratch);
        if (n < 0) goto fail;
        out->c = nj_strdup(c->str);
        if (!out->c) goto fail;
    }
    nj_free(m);
    return 0;
fail:
    nj_free(m);
    nj_msg_free(out);
    return -1;
}

void nj_msg_free(nj_msg* m)
{
    free(m->c);
    m->c = NULL;
}

char* nj_msg_write(int t, const char* sid, const char* from, const char* to, const uint8_t* Y, const char* c)
{
    nj_buf b = {0};
    nj_buf_puts(&b, "{\"v\":1,\"t\":\"");
    nj_buf_puts(&b, nj_msg_type_name(t));
    nj_buf_puts(&b, "\",\"sid\":\"");
    nj_buf_puts(&b, sid);
    nj_buf_puts(&b, "\",\"from\":\"");
    nj_buf_puts(&b, from);
    nj_buf_putc(&b, '"');
    if (to) {
        nj_buf_puts(&b, ",\"to\":\"");
        nj_buf_puts(&b, to);
        nj_buf_putc(&b, '"');
    }
    if (Y) {
        char y64[44];
        atyha_b64u_encode(Y, 32, y64, sizeof y64);
        nj_buf_puts(&b, ",\"Y\":\"");
        nj_buf_puts(&b, y64);
        nj_buf_putc(&b, '"');
    }
    if (c) {
        nj_buf_puts(&b, ",\"c\":\"");
        nj_buf_puts(&b, c);
        nj_buf_putc(&b, '"');
    }
    nj_buf_putc(&b, '}');
    return nj_buf_take(&b);
}
