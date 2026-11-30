/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   WebSocket backend on libdatachannel's C API (rtcCreateWebSocketEx...).
   Its callbacks run on libdatachannel's threads: they only append to the
   connection's queue under the connection's lock; atyha drains the queue
   from its poll, on the program's thread. Closing deletes the rtc
   WebSocket first (rtcDeleteWebSocket resets its callbacks, waiting for one
   in flight), then frees the queue. */
#include <stdlib.h>
#include <string.h>

#include <rtc/rtc.h>

#include "internal.h"
#include "atyha_libdatachannel.h"

#ifdef _WIN32
#include <windows.h>
typedef CRITICAL_SECTION nj_lock;
#define LOCK_INIT(l) InitializeCriticalSection(l)
#define LOCK_FREE(l) DeleteCriticalSection(l)
#define LOCK(l) EnterCriticalSection(l)
#define UNLOCK(l) LeaveCriticalSection(l)
#else
#include <pthread.h>
typedef pthread_mutex_t nj_lock;
#define LOCK_INIT(l) pthread_mutex_init(l, NULL)
#define LOCK_FREE(l) pthread_mutex_destroy(l)
#define LOCK(l) pthread_mutex_lock(l)
#define UNLOCK(l) pthread_mutex_unlock(l)
#endif

#define MAX_QUEUED (4u << 20) /* bytes waiting to be polled; beyond, messages are dropped */

typedef struct in_msg {
    atyha_ws_event_type type;
    char* data;
    size_t len;
    struct in_msg* next;
} in_msg;

typedef struct ldc_backend {
    atyha_ws_backend base;
    int disable_tls_verification;
    int connection_timeout_ms;
    struct atyha_ws* conns; /* program thread only */
} ldc_backend;

struct atyha_ws {
    ldc_backend* be;
    int id; /* the rtc WebSocket */
    nj_lock lock;
    /* under lock: */
    in_msg *head, *tail;
    size_t queued;
    int open, closed;
    /* program thread only: */
    char* current;
    struct atyha_ws* next;
};

/* under ws->lock */
static void push_locked(struct atyha_ws* ws, atyha_ws_event_type type, const char* data, size_t len)
{
    in_msg* m;
    if (ws->closed) return;
    if (type == ATYHA_WS_TEXT && ws->queued + len > MAX_QUEUED) return;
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
    if (type == ATYHA_WS_OPEN) ws->open = 1;
    if (type == ATYHA_WS_CLOSED) ws->closed = 1;
    if (type == ATYHA_WS_TEXT) ws->queued += len;
    if (ws->tail) ws->tail->next = m;
    else ws->head = m;
    ws->tail = m;
}

static void push(struct atyha_ws* ws, atyha_ws_event_type type, const char* data, size_t len)
{
    LOCK(&ws->lock);
    push_locked(ws, type, data, len);
    UNLOCK(&ws->lock);
}

/* ---- libdatachannel's threads ---- */

static void RTC_API on_open(int id, void* ptr)
{
    (void)id;
    if (ptr) push((struct atyha_ws*)ptr, ATYHA_WS_OPEN, NULL, 0);
}

static void RTC_API on_closed(int id, void* ptr)
{
    (void)id;
    if (ptr) push((struct atyha_ws*)ptr, ATYHA_WS_CLOSED, "closed", 6);
}

static void RTC_API on_error(int id, const char* error, void* ptr)
{
    (void)id;
    if (ptr) push((struct atyha_ws*)ptr, ATYHA_WS_CLOSED, error ? error : "error", error ? strlen(error) : 5);
}

static void RTC_API on_message(int id, const char* message, int size, void* ptr)
{
    (void)id;
    /* size < 0: a text message, NUL-terminated; binary ones are dropped */
    if (ptr && size < 0 && message) push((struct atyha_ws*)ptr, ATYHA_WS_TEXT, message, strlen(message));
}

/* ---- the program's thread ---- */

static struct atyha_ws* ldc_connect(atyha_ws_backend* base, const char* url)
{
    ldc_backend* be = (ldc_backend*)base;
    rtcWsConfiguration cfg;
    struct atyha_ws* ws = (struct atyha_ws*)calloc(1, sizeof *ws);
    if (!ws) return NULL;
    LOCK_INIT(&ws->lock);
    ws->be = be;
    memset(&cfg, 0, sizeof cfg);
    cfg.disableTlsVerification = be->disable_tls_verification != 0;
    cfg.connectionTimeoutMs = be->connection_timeout_ms;
    ws->id = rtcCreateWebSocketEx(url, &cfg);
    if (ws->id < 0) {
        LOCK_FREE(&ws->lock);
        free(ws);
        return NULL;
    }
    /* the user pointer first, so that no callback sees a NULL one... */
    rtcSetUserPointer(ws->id, ws);
    rtcSetOpenCallback(ws->id, on_open);
    rtcSetClosedCallback(ws->id, on_closed);
    rtcSetErrorCallback(ws->id, on_error);
    rtcSetMessageCallback(ws->id, on_message);
    /* ...and an open that happened before the callback was set is not lost */
    if (rtcIsOpen(ws->id)) {
        LOCK(&ws->lock);
        if (!ws->open) push_locked(ws, ATYHA_WS_OPEN, NULL, 0);
        UNLOCK(&ws->lock);
    }
    ws->next = be->conns;
    be->conns = ws;
    return ws;
}

static int ldc_send(struct atyha_ws* ws, const char* text, size_t len)
{
    char* s;
    int r;
    if (len > 0x7fffffff) return -1;
    s = (char*)malloc(len + 1);
    if (!s) return -1;
    memcpy(s, text, len);
    s[len] = 0;
    r = rtcSendMessage(ws->id, s, -1); /* thread-safe; size -1: a text message */
    free(s);
    return r < 0 ? -1 : 0;
}

static int ldc_poll(struct atyha_ws* ws, atyha_ws_event* ev)
{
    in_msg* m;
    free(ws->current);
    ws->current = NULL;
    memset(ev, 0, sizeof *ev);
    LOCK(&ws->lock);
    m = ws->head;
    if (m) {
        ws->head = m->next;
        if (!ws->head) ws->tail = NULL;
        if (m->type == ATYHA_WS_TEXT) ws->queued -= m->len;
    }
    UNLOCK(&ws->lock);
    if (!m) return 0;
    ev->type = m->type;
    ev->data = m->data;
    ev->len = m->len;
    ws->current = m->data;
    free(m);
    return 1;
}

static void ldc_close(struct atyha_ws* ws)
{
    ldc_backend* be = ws->be;
    struct atyha_ws** p;
    /* not under our lock: deleting may run the closed callback here */
    rtcDeleteWebSocket(ws->id); /* closes, resets the callbacks (waits for one in flight) */
    for (p = &be->conns; *p; p = &(*p)->next)
        if (*p == ws) {
            *p = ws->next;
            break;
        }
    LOCK(&ws->lock);
    while (ws->head) {
        in_msg* m = ws->head;
        ws->head = m->next;
        free(m->data);
        free(m);
    }
    UNLOCK(&ws->lock);
    LOCK_FREE(&ws->lock);
    free(ws->current);
    free(ws);
}

atyha_ws_backend* atyha_libdatachannel_backend_create(const atyha_libdatachannel_options* o)
{
    ldc_backend* be = (ldc_backend*)calloc(1, sizeof *be);
    if (!be) return NULL;
    be->disable_tls_verification = o ? o->disable_tls_verification : 0;
    be->connection_timeout_ms = o && o->connection_timeout_ms > 0 ? o->connection_timeout_ms : 0;
    be->base.connect = ldc_connect;
    be->base.send = ldc_send;
    be->base.poll = ldc_poll;
    be->base.close = ldc_close;
    be->base.update = NULL;
    return &be->base;
}

void atyha_libdatachannel_backend_destroy(atyha_ws_backend* base)
{
    ldc_backend* be = (ldc_backend*)base;
    if (!be) return;
    while (be->conns) ldc_close(be->conns);
    free(be);
}
