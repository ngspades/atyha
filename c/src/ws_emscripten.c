/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   WebSocket backend on <emscripten/websocket.h> (the browser's WebSocket). */
#ifdef __EMSCRIPTEN__
#include <stdlib.h>
#include <string.h>

#include <emscripten/websocket.h>

#include "internal.h"
#include "atyha_emscripten.h"

typedef struct in_msg {
    atyha_ws_event_type type;
    char* data;
    size_t len;
    struct in_msg* next;
} in_msg;

typedef struct em_backend {
    atyha_ws_backend base;
    struct atyha_ws* conns;
} em_backend;

struct atyha_ws {
    em_backend* be;
    EMSCRIPTEN_WEBSOCKET_T sock;
    int open, closed;
    in_msg *head, *tail;
    char* current;
    struct atyha_ws* next;
};

static void push(struct atyha_ws* ws, atyha_ws_event_type type, const char* data, size_t len)
{
    in_msg* m;
    if (ws->closed) return;
    m = (in_msg*)calloc(1, sizeof *m);
    if (!m) return;
    m->type = type;
    if (data) {
        m->data = (char*)malloc(len + 1);
        if (!m->data) {
            free(m);
            return;
        }
        memcpy(m->data, data, len);
        m->data[len] = 0;
        m->len = len;
    }
    if (type == ATYHA_WS_CLOSED) ws->closed = 1;
    if (ws->tail) ws->tail->next = m;
    else ws->head = m;
    ws->tail = m;
}

static EM_BOOL on_open(int type, const EmscriptenWebSocketOpenEvent* e, void* user)
{
    struct atyha_ws* ws = (struct atyha_ws*)user;
    (void)type, (void)e;
    ws->open = 1;
    push(ws, ATYHA_WS_OPEN, NULL, 0);
    return EM_TRUE;
}

static EM_BOOL on_message(int type, const EmscriptenWebSocketMessageEvent* e, void* user)
{
    struct atyha_ws* ws = (struct atyha_ws*)user;
    (void)type;
    /* text arrives NUL-terminated, numBytes counting the NUL */
    if (e->isText && e->numBytes > 0) push(ws, ATYHA_WS_TEXT, (const char*)e->data, e->numBytes - 1);
    return EM_TRUE;
}

static EM_BOOL on_error(int type, const EmscriptenWebSocketErrorEvent* e, void* user)
{
    (void)type, (void)e, (void)user;
    return EM_TRUE; /* a close event follows */
}

static EM_BOOL on_close(int type, const EmscriptenWebSocketCloseEvent* e, void* user)
{
    struct atyha_ws* ws = (struct atyha_ws*)user;
    (void)type;
    push(ws, ATYHA_WS_CLOSED, e->reason, strlen(e->reason));
    ws->open = 0;
    return EM_TRUE;
}

static struct atyha_ws* em_connect(atyha_ws_backend* base, const char* url)
{
    em_backend* be = (em_backend*)base;
    EmscriptenWebSocketCreateAttributes attr;
    struct atyha_ws* ws;
    if (!emscripten_websocket_is_supported()) return NULL;
    ws = (struct atyha_ws*)calloc(1, sizeof *ws);
    if (!ws) return NULL;
    emscripten_websocket_init_create_attributes(&attr);
    attr.url = url;
    attr.protocols = NULL;
    attr.createOnMainThread = EM_TRUE;
    ws->sock = emscripten_websocket_new(&attr);
    if (ws->sock <= 0) {
        free(ws);
        return NULL;
    }
    ws->be = be;
    emscripten_websocket_set_onopen_callback(ws->sock, ws, on_open);
    emscripten_websocket_set_onmessage_callback(ws->sock, ws, on_message);
    emscripten_websocket_set_onerror_callback(ws->sock, ws, on_error);
    emscripten_websocket_set_onclose_callback(ws->sock, ws, on_close);
    ws->next = be->conns;
    be->conns = ws;
    return ws;
}

static int em_send(struct atyha_ws* ws, const char* text, size_t len)
{
    char* s;
    EMSCRIPTEN_RESULT r;
    if (!ws->open || ws->closed) return -1;
    /* send_utf8_text takes a NUL-terminated string */
    s = (char*)malloc(len + 1);
    if (!s) return -1;
    memcpy(s, text, len);
    s[len] = 0;
    r = emscripten_websocket_send_utf8_text(ws->sock, s);
    free(s);
    return r == EMSCRIPTEN_RESULT_SUCCESS ? 0 : -1;
}

static int em_poll(struct atyha_ws* ws, atyha_ws_event* ev)
{
    in_msg* m;
    free(ws->current);
    ws->current = NULL;
    memset(ev, 0, sizeof *ev);
    m = ws->head;
    if (!m) return 0;
    ws->head = m->next;
    if (!ws->head) ws->tail = NULL;
    ev->type = m->type;
    ev->data = m->data;
    ev->len = m->len;
    ws->current = m->data;
    free(m);
    return 1;
}

static void em_close(struct atyha_ws* ws)
{
    em_backend* be = ws->be;
    struct atyha_ws** p;
    unsigned short state = 0;
    emscripten_websocket_get_ready_state(ws->sock, &state);
    if (state <= 1) emscripten_websocket_close(ws->sock, 1000, "bye");
    /* no callback may reach the freed connection */
    emscripten_websocket_set_onopen_callback(ws->sock, NULL, NULL);
    emscripten_websocket_set_onmessage_callback(ws->sock, NULL, NULL);
    emscripten_websocket_set_onerror_callback(ws->sock, NULL, NULL);
    emscripten_websocket_set_onclose_callback(ws->sock, NULL, NULL);
    emscripten_websocket_delete(ws->sock);
    for (p = &be->conns; *p; p = &(*p)->next)
        if (*p == ws) {
            *p = ws->next;
            break;
        }
    while (ws->head) {
        in_msg* m = ws->head;
        ws->head = m->next;
        free(m->data);
        free(m);
    }
    free(ws->current);
    free(ws);
}

atyha_ws_backend* atyha_emscripten_backend_create(void)
{
    em_backend* be = (em_backend*)calloc(1, sizeof *be);
    if (!be) return NULL;
    be->base.connect = em_connect;
    be->base.send = em_send;
    be->base.poll = em_poll;
    be->base.close = em_close;
    be->base.update = NULL;
    return &be->base;
}

void atyha_emscripten_backend_destroy(atyha_ws_backend* base)
{
    em_backend* be = (em_backend*)base;
    if (!be) return;
    while (be->conns) em_close(be->conns);
    free(be);
}
#endif
