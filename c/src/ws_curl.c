/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   WebSocket backend on libcurl (8.11+): CONNECT_ONLY = 2 easy handles on a
   multi handle, so the connection is made without blocking, then
   curl_ws_send / curl_ws_recv. */
#include <stdlib.h>
#include <string.h>

#include <curl/curl.h>

#include "internal.h"
#include "atyha_curl.h"

#define MAX_MESSAGE (1u << 20)

enum { C_CONNECTING, C_OPEN, C_CLOSED };

typedef struct out_msg {
    char* data;
    size_t len, off;
    struct out_msg* next;
} out_msg;

typedef struct curl_backend curl_backend;

struct atyha_ws {
    curl_backend* be;
    CURL* easy;
    int state;
    int open_reported, closed_reported;
    out_msg *out_head, *out_tail;
    nj_buf in;        /* the message being received */
    int in_binary;    /* it is binary: dropped */
    int in_oversize;  /* too large: dropped */
    char* current;    /* the last message handed over */
    char err[CURL_ERROR_SIZE];
    struct atyha_ws* next;
};

struct curl_backend {
    atyha_ws_backend base;
    CURLM* multi;
    char* ca_file;
    char* user_agent;
    long connect_timeout_ms;
    atyha_ws* conns;
};

static void set_closed(atyha_ws* ws, const char* why)
{
    if (ws->state == C_CLOSED) return;
    ws->state = C_CLOSED;
    if (why && !ws->err[0]) {
        strncpy(ws->err, why, sizeof ws->err - 1);
        ws->err[sizeof ws->err - 1] = 0;
    }
}

static void be_update(atyha_ws_backend* base)
{
    curl_backend* be = (curl_backend*)base;
    int running = 0, left = 0;
    CURLMsg* msg;
    curl_multi_perform(be->multi, &running);
    while ((msg = curl_multi_info_read(be->multi, &left)) != NULL) {
        atyha_ws* ws = NULL;
        if (msg->msg != CURLMSG_DONE) continue;
        curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, (char**)&ws);
        if (!ws || ws->state != C_CONNECTING) continue;
        if (msg->data.result == CURLE_OK) {
            long code = 0;
            curl_easy_getinfo(ws->easy, CURLINFO_RESPONSE_CODE, &code);
            if (code == 101) ws->state = C_OPEN;
            else set_closed(ws, "the server did not upgrade to WebSocket");
        } else {
            set_closed(ws, ws->err[0] ? ws->err : curl_easy_strerror(msg->data.result));
        }
    }
}

static atyha_ws* be_connect(atyha_ws_backend* base, const char* url)
{
    curl_backend* be = (curl_backend*)base;
    atyha_ws* ws = (atyha_ws*)calloc(1, sizeof *ws);
    if (!ws) return NULL;
    ws->be = be;
    ws->easy = curl_easy_init();
    if (!ws->easy) {
        free(ws);
        return NULL;
    }
    curl_easy_setopt(ws->easy, CURLOPT_URL, url);
    curl_easy_setopt(ws->easy, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(ws->easy, CURLOPT_PRIVATE, (char*)ws);
    curl_easy_setopt(ws->easy, CURLOPT_ERRORBUFFER, ws->err);
    curl_easy_setopt(ws->easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(ws->easy, CURLOPT_CONNECTTIMEOUT_MS, be->connect_timeout_ms);
    curl_easy_setopt(ws->easy, CURLOPT_USERAGENT, be->user_agent);
    if (be->ca_file) curl_easy_setopt(ws->easy, CURLOPT_CAINFO, be->ca_file);
    if (curl_multi_add_handle(be->multi, ws->easy) != CURLM_OK) {
        curl_easy_cleanup(ws->easy);
        free(ws);
        return NULL;
    }
    ws->next = be->conns;
    be->conns = ws;
    return ws;
}

static int be_send(atyha_ws* ws, const char* text, size_t len)
{
    out_msg* m;
    if (ws->state == C_CLOSED) return -1;
    m = (out_msg*)calloc(1, sizeof *m);
    if (!m) return -1;
    m->data = (char*)malloc(len ? len : 1);
    if (!m->data) {
        free(m);
        return -1;
    }
    memcpy(m->data, text, len);
    m->len = len;
    if (ws->out_tail) ws->out_tail->next = m;
    else ws->out_head = m;
    ws->out_tail = m;
    return 0;
}

static void flush(atyha_ws* ws)
{
    while (ws->state == C_OPEN && ws->out_head) {
        out_msg* m = ws->out_head;
        size_t sent = 0;
        CURLcode rc = curl_ws_send(ws->easy, m->data + m->off, m->len - m->off, &sent, 0, CURLWS_TEXT);
        if (rc == CURLE_AGAIN) {
            m->off += sent;
            return;
        }
        if (rc != CURLE_OK) {
            set_closed(ws, curl_easy_strerror(rc));
            return;
        }
        m->off += sent;
        if (m->off < m->len) continue;
        ws->out_head = m->next;
        if (!ws->out_head) ws->out_tail = NULL;
        free(m->data);
        free(m);
    }
}

/* 1 when a whole text message is in ws->in */
static int receive(atyha_ws* ws)
{
    char buf[16384];
    for (;;) {
        size_t n = 0;
        const struct curl_ws_frame* meta = NULL;
        CURLcode rc = curl_ws_recv(ws->easy, buf, sizeof buf, &n, &meta);
        if (rc == CURLE_AGAIN) return 0;
        if (rc != CURLE_OK) {
            set_closed(ws, rc == CURLE_GOT_NOTHING ? "closed by the server" : curl_easy_strerror(rc));
            return 0;
        }
        if (!meta) continue;
        if (meta->flags & CURLWS_CLOSE) {
            set_closed(ws, "closed by the server");
            return 0;
        }
        if (meta->flags & (CURLWS_PING | CURLWS_PONG)) continue;
        if (meta->flags & CURLWS_BINARY) ws->in_binary = 1;
        if (!ws->in_binary && !ws->in_oversize) {
            if (ws->in.n + n > MAX_MESSAGE) {
                ws->in_oversize = 1;
                nj_buf_free(&ws->in);
            } else {
                nj_buf_put(&ws->in, buf, n);
            }
        }
        if (meta->bytesleft == 0 && !(meta->flags & CURLWS_CONT)) {
            int whole = !ws->in_binary && !ws->in_oversize && !ws->in.oom;
            ws->in_binary = ws->in_oversize = 0;
            if (whole) return 1;
            nj_buf_free(&ws->in);
        }
    }
}

static int be_poll(atyha_ws* ws, atyha_ws_event* ev)
{
    free(ws->current);
    ws->current = NULL;
    memset(ev, 0, sizeof *ev);
    if (ws->state == C_OPEN && !ws->open_reported) {
        ws->open_reported = 1;
        ev->type = ATYHA_WS_OPEN;
        return 1;
    }
    if (ws->state == C_OPEN) {
        flush(ws);
        if (ws->state == C_OPEN && receive(ws)) {
            if (!ws->in.p) nj_buf_put(&ws->in, "", 0);
            ev->type = ATYHA_WS_TEXT;
            ev->len = ws->in.n;
            ws->current = nj_buf_take(&ws->in);
            ev->data = ws->current;
            if (!ev->data) {
                ev->type = ATYHA_WS_NONE;
                return 0;
            }
            return 1;
        }
    }
    if (ws->state == C_CLOSED && !ws->closed_reported) {
        ws->closed_reported = 1;
        ev->type = ATYHA_WS_CLOSED;
        ev->data = ws->err;
        ev->len = strlen(ws->err);
        return 1;
    }
    return 0;
}

static void be_close(atyha_ws* ws)
{
    curl_backend* be = ws->be;
    atyha_ws** p;
    if (ws->state == C_OPEN) {
        size_t sent = 0;
        flush(ws); /* what is queued (a CLOSE of the subscription), if it goes at once */
        curl_ws_send(ws->easy, "", 0, &sent, 0, CURLWS_CLOSE);
    }
    curl_multi_remove_handle(be->multi, ws->easy);
    curl_easy_cleanup(ws->easy);
    for (p = &be->conns; *p; p = &(*p)->next)
        if (*p == ws) {
            *p = ws->next;
            break;
        }
    while (ws->out_head) {
        out_msg* m = ws->out_head;
        ws->out_head = m->next;
        free(m->data);
        free(m);
    }
    nj_buf_free(&ws->in);
    free(ws->current);
    free(ws);
}

atyha_ws_backend* atyha_curl_backend_create(const atyha_curl_options* o)
{
    curl_backend* be;
    const curl_version_info_data* info;
    const char* const* p;
    int has_ws = 0;
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return NULL;
    info = curl_version_info(CURLVERSION_NOW);
    for (p = info->protocols; p && *p; p++)
        if (!strcmp(*p, "wss")) has_ws = 1;
    if (!has_ws) return NULL;
    be = (curl_backend*)calloc(1, sizeof *be);
    if (!be) return NULL;
    be->multi = curl_multi_init();
    be->user_agent = nj_strdup(o && o->user_agent ? o->user_agent : "atyha/1");
    be->ca_file = o && o->ca_file ? nj_strdup(o->ca_file) : NULL;
    be->connect_timeout_ms = o && o->connect_timeout_ms > 0 ? o->connect_timeout_ms : 10000;
    if (!be->multi || !be->user_agent) {
        atyha_curl_backend_destroy(&be->base);
        return NULL;
    }
    be->base.connect = be_connect;
    be->base.send = be_send;
    be->base.poll = be_poll;
    be->base.close = be_close;
    be->base.update = be_update;
    return &be->base;
}

void atyha_curl_backend_destroy(atyha_ws_backend* base)
{
    curl_backend* be = (curl_backend*)base;
    if (!be) return;
    while (be->conns) be_close(be->conns);
    if (be->multi) curl_multi_cleanup(be->multi);
    free(be->ca_file);
    free(be->user_agent);
    free(be);
}
