/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The echo contract of every atyha example, on libdatachannel's C API:
     echo host [--app A] [--password P]        prints "CODE XXXX-XXXX", then
                                               "PEER <meta>" per joiner; echoes
                                               text "x" on reliable as "echo x",
                                               binary back on its channel
     echo join <code> [--app A] [--password P] sends "hi" (reliable) and 3 bytes
                                               (unreliable), prints CONNECTED,
                                               RELIABLE, UNRELIABLE; exit 0 on
                                               success, "FAILED <code>" otherwise
   --ws libdatachannel (default) | curl picks the WebSocket backend that
   reaches the Nostr relays.
   DataChannel profile of spec section 9: "reliable" ordered and reliable,
   "unreliable" unordered with no retransmits, both made by the joiner
   before its offer; no trickle ICE (the SDP is taken once gathering is
   complete, at most 5 s).

   atyha runs on this thread, polled every 10 ms; libdatachannel's
   callbacks run on its own threads and only set state under a mutex. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rtc/rtc.h>

#include "atyha.h"
#include "atyha_libdatachannel.h"
#ifdef ATYHA_ECHO_CURL
#include "atyha_curl.h"
#endif

#ifdef _WIN32
#include <windows.h>
typedef CRITICAL_SECTION lock_t;
#define lock_init(l) InitializeCriticalSection(l)
#define lock(l) EnterCriticalSection(l)
#define unlock(l) LeaveCriticalSection(l)
static void sleep_ms(int ms) { Sleep((DWORD)ms); }
#else
#include <pthread.h>
#include <unistd.h>
typedef pthread_mutex_t lock_t;
#define lock_init(l) pthread_mutex_init(l, NULL)
#define lock(l) pthread_mutex_lock(l)
#define unlock(l) pthread_mutex_unlock(l)
static void sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }
#endif

#define DEFAULT_STUN "stun:stun.l.google.com:19302"
#define GATHER_MS 5000
#define OPEN_MS 20000
#define MAX_PEERS 16

static lock_t mu;

typedef struct peer {
    int used;
    int pc;
    int dc[2]; /* 0 reliable, 1 unreliable */
    int opens;
    int gathered;
    int failed;
    int answered; /* host: the answer went out */
    int announced;
    int64_t t0;
    char attempt[64];
    char* meta;
    /* joiner: what came back */
    char text[256];
    int got_text;
    unsigned char bin[16];
    int bin_len;
} peer;

static peer peers[MAX_PEERS];
static int hosting;

static peer* peer_of_pc(int pc)
{
    int i;
    for (i = 0; i < MAX_PEERS; i++)
        if (peers[i].used && peers[i].pc == pc) return &peers[i];
    return NULL;
}

static void on_gathering(int pc, rtcGatheringState state, void* user)
{
    peer* p = (peer*)user;
    (void)pc;
    if (state == RTC_GATHERING_COMPLETE) {
        lock(&mu);
        p->gathered = 1;
        unlock(&mu);
    }
}

static void on_state(int pc, rtcState state, void* user)
{
    peer* p = (peer*)user;
    (void)pc;
    if (state == RTC_FAILED || state == RTC_CLOSED) {
        lock(&mu);
        p->failed = 1;
        unlock(&mu);
    }
}

static void on_open(int dc, void* user)
{
    peer* p = (peer*)user;
    (void)dc;
    lock(&mu);
    p->opens++;
    unlock(&mu);
}

static void on_message(int dc, const char* msg, int size, void* user)
{
    peer* p = (peer*)user;
    if (hosting) {
        if (size < 0) {
            char reply[600];
            snprintf(reply, sizeof reply, "echo %s", msg);
            rtcSendMessage(dc, reply, -1);
        } else {
            rtcSendMessage(dc, msg, size);
        }
        return;
    }
    lock(&mu);
    if (size < 0) {
        snprintf(p->text, sizeof p->text, "%s", msg);
        p->got_text = 1;
    } else if (!p->bin_len) {
        p->bin_len = size < (int)sizeof p->bin ? size : (int)sizeof p->bin;
        memcpy(p->bin, msg, (size_t)p->bin_len);
    }
    unlock(&mu);
}

static void watch_channel(peer* p, int dc)
{
    rtcSetUserPointer(dc, p);
    rtcSetOpenCallback(dc, on_open);
    rtcSetMessageCallback(dc, on_message);
}

static void on_datachannel(int pc, int dc, void* user)
{
    peer* p = (peer*)user;
    char label[32] = "";
    (void)pc;
    rtcGetDataChannelLabel(dc, label, sizeof label);
    lock(&mu);
    if (!strcmp(label, "reliable")) p->dc[0] = dc;
    else if (!strcmp(label, "unreliable")) p->dc[1] = dc;
    unlock(&mu);
    if (!strcmp(label, "reliable") || !strcmp(label, "unreliable")) watch_channel(p, dc);
    else rtcClose(dc);
}

/* a peer connection with the host's ICE servers, or the default STUN */
static int make_pc(peer* p, const atyha_ice_server* ice, int ice_count)
{
    const char* urls[16];
    char store[16][512];
    int n = 0, i, k;
    rtcConfiguration cfg;
    for (i = 0; i < ice_count; i++)
        for (k = 0; k < ice[i].url_count && n < 16; k++, n++) {
            atyha_ice_url_libdatachannel(&ice[i], k, store[n], sizeof store[n]);
            urls[n] = store[n];
        }
    if (!n) urls[n++] = DEFAULT_STUN;
    memset(&cfg, 0, sizeof cfg);
    cfg.iceServers = urls;
    cfg.iceServersCount = n;
    p->pc = rtcCreatePeerConnection(&cfg);
    if (p->pc < 0) return -1;
    rtcSetUserPointer(p->pc, p);
    rtcSetGatheringStateChangeCallback(p->pc, on_gathering);
    rtcSetStateChangeCallback(p->pc, on_state);
    return 0;
}

static char* local_sdp(int pc)
{
    int n = rtcGetLocalDescription(pc, NULL, 0);
    char* s;
    if (n <= 0) return NULL;
    s = (char*)malloc((size_t)n);
    if (s && rtcGetLocalDescription(pc, s, n) < 0) {
        free(s);
        return NULL;
    }
    return s;
}

static const char* opt(int argc, char** argv, const char* name, const char* dflt)
{
    int i;
    for (i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], name)) return argv[i + 1];
    return dflt;
}

static void log_line(const char* text)
{
    if (getenv("ATYHA_LOG")) fprintf(stderr, "atyha: %s\n", text);
}

/* ------------------------------------------------------------- host */

static int run_host(const char* app, const char* password, atyha_ws_backend* ws)
{
    atyha_host_config hc;
    atyha_host* host;
    atyha_event ev;
    char shown[16];
    int i;
    memset(&hc, 0, sizeof hc);
    hc.app = app;
    hc.password = password;
    hc.meta = "{\"name\":\"c reference host\"}";
    hc.transport.ws = ws;
    host = atyha_host_create(&hc);
    if (!host) {
        printf("FAILED cannot host\n");
        return 2;
    }
    hosting = 1;
    for (;;) {
        int64_t now = atyha_now_ms();
        while (atyha_host_poll(host, now, &ev)) {
            if (ev.type == ATYHA_EV_OPEN) {
                atyha_code_display(atyha_host_code(host), shown);
                printf("CODE %s\n", shown);
                fflush(stdout);
            } else if (ev.type == ATYHA_EV_LOG) {
                log_line(ev.text);
            } else if (ev.type == ATYHA_EV_OFFER) {
                peer* p = NULL;
                for (i = 0; i < MAX_PEERS; i++)
                    if (!peers[i].used) {
                        p = &peers[i];
                        break;
                    }
                if (!p) {
                    atyha_host_reject(host, ev.attempt, "room full");
                    continue;
                }
                lock(&mu);
                memset(p, 0, sizeof *p);
                p->used = 1;
                unlock(&mu);
                p->t0 = now;
                snprintf(p->attempt, sizeof p->attempt, "%s", ev.attempt);
                p->meta = strdup(ev.meta ? ev.meta : "null");
                if (make_pc(p, NULL, 0)) {
                    atyha_host_reject(host, ev.attempt, "the host could not answer");
                    p->used = 0;
                    continue;
                }
                rtcSetDataChannelCallback(p->pc, on_datachannel);
                /* the answer is made at once (auto negotiation); sent once gathered */
                if (rtcSetRemoteDescription(p->pc, ev.sdp, "offer") < 0) {
                    atyha_host_reject(host, ev.attempt, "bad offer");
                    rtcDeletePeerConnection(p->pc);
                    p->used = 0;
                }
            }
        }
        /* the program's side of the asynchronous reply */
        for (i = 0; i < MAX_PEERS; i++) {
            peer* p = &peers[i];
            int gathered, opens, failed;
            if (!p->used) continue;
            lock(&mu);
            gathered = p->gathered, opens = p->opens, failed = p->failed;
            unlock(&mu);
            if (!p->answered && (gathered || now - p->t0 > GATHER_MS)) {
                char* sdp = local_sdp(p->pc);
                if (sdp) atyha_host_answer(host, p->attempt, sdp);
                else atyha_host_reject(host, p->attempt, "the host could not answer");
                free(sdp);
                p->answered = 1;
            }
            if (opens == 2 && !p->announced) {
                p->announced = 1;
                printf("PEER %s\n", p->meta);
                fflush(stdout);
            }
            if (failed || (!p->announced && now - p->t0 > GATHER_MS + OPEN_MS + 5000)) {
                rtcDeletePeerConnection(p->pc);
                free(p->meta);
                lock(&mu);
                p->used = 0;
                unlock(&mu);
            }
        }
        sleep_ms(10);
    }
    /* not reached: the host runs until killed */
}

/* ------------------------------------------------------------- join */

static int run_join(const char* app, const char* code, const char* password, atyha_ws_backend* ws)
{
    atyha_join_config jc;
    atyha_joiner* j;
    atyha_event ev;
    peer* p = &peers[0];
    int64_t t_offer = 0, t_open = 0, t_bin = 0, deadline = 0;
    int stage = 0; /* 0 atyha, 1 gathering, 2 waiting for the answer, 3 opening, 4 echo */
    char host_meta[2100] = "null";
    rtcDataChannelInit unrel;

    memset(&jc, 0, sizeof jc);
    jc.app = app;
    jc.code = code;
    jc.password = password;
    jc.meta = "{\"player\":\"c reference joiner\"}";
    jc.transport.ws = ws;
    j = atyha_joiner_create(&jc);
    if (!j) {
        printf("FAILED cannot join\n");
        return 2;
    }
    memset(p, 0, sizeof *p);
    p->used = 1;
    for (;;) {
        int64_t now = atyha_now_ms();
        int opens, failed, gathered;
        while (atyha_joiner_poll(j, now, &ev)) {
            if (ev.type == ATYHA_EV_LOG) {
                log_line(ev.text);
            } else if (ev.type == ATYHA_EV_NEED_OFFER) {
                if (ev.meta) snprintf(host_meta, sizeof host_meta, "%s", ev.meta);
                if (make_pc(p, ev.ice, ev.ice_count)) {
                    printf("FAILED no_answer cannot make the peer connection\n");
                    return 2;
                }
                p->dc[0] = rtcCreateDataChannel(p->pc, "reliable");
                memset(&unrel, 0, sizeof unrel);
                unrel.reliability.unordered = true;
                unrel.reliability.unreliable = true;
                unrel.reliability.maxRetransmits = 0;
                p->dc[1] = rtcCreateDataChannelEx(p->pc, "unreliable", &unrel);
                watch_channel(p, p->dc[0]);
                watch_channel(p, p->dc[1]);
                t_offer = now;
                stage = 1;
            } else if (ev.type == ATYHA_EV_ANSWER) {
                rtcSetRemoteDescription(p->pc, ev.sdp, "answer");
                t_open = now;
                stage = 3;
            } else if (ev.type == ATYHA_EV_ERROR) {
                printf("FAILED %s %s\n", atyha_error_name(ev.error), ev.reason ? ev.reason : "");
                atyha_joiner_destroy(j);
                return 2;
            }
        }
        lock(&mu);
        opens = p->opens, failed = p->failed, gathered = p->gathered;
        unlock(&mu);
        if (stage == 1 && (gathered || now - t_offer > GATHER_MS)) {
            char* sdp = local_sdp(p->pc);
            if (!sdp || atyha_joiner_set_offer(j, sdp)) {
                printf("FAILED no_answer cannot make the offer\n");
                return 2;
            }
            free(sdp);
            stage = 2;
        }
        if (stage == 3) {
            if (failed || now - t_open > OPEN_MS) {
                printf("FAILED the connection did not open\n");
                return 2;
            }
            if (opens == 2) {
                printf("CONNECTED %s\n", host_meta);
                fflush(stdout);
                rtcSendMessage(p->dc[0], "hi", -1);
                deadline = now + 10000;
                stage = 4;
            }
        }
        if (stage == 4) {
            int got_text, bin_len;
            lock(&mu);
            got_text = p->got_text, bin_len = p->bin_len;
            unlock(&mu);
            /* unreliable: sent again every 500 ms until it comes back */
            if (got_text && !bin_len && now - t_bin > 500) {
                static const unsigned char three[3] = {1, 2, 3};
                rtcSendMessage(p->dc[1], (const char*)three, 3);
                t_bin = now;
            }
            if (got_text && bin_len) {
                int i, ok;
                printf("RELIABLE %s\n", p->text);
                printf("UNRELIABLE ");
                for (i = 0; i < bin_len; i++) printf(i ? ",%d" : "%d", p->bin[i]);
                printf("\n");
                fflush(stdout);
                ok = !strcmp(p->text, "echo hi");
                rtcDeletePeerConnection(p->pc);
                atyha_joiner_destroy(j);
                return ok ? 0 : 1;
            }
            if (now > deadline) {
                printf("FAILED no echo\n");
                return 1;
            }
        }
        sleep_ms(10);
    }
}

int main(int argc, char** argv)
{
    const char* app = opt(argc, argv, "--app", "atyha-example");
    const char* password = opt(argc, argv, "--password", "");
    const char* wsname = opt(argc, argv, "--ws", "libdatachannel");
    atyha_ws_backend* ws;
    int rc;
    setvbuf(stdout, NULL, _IOLBF, 0);
    lock_init(&mu);
    rtcInitLogger(RTC_LOG_ERROR, NULL);
    if (!strcmp(wsname, "curl")) {
#ifdef ATYHA_ECHO_CURL
        ws = atyha_curl_backend_create(NULL);
        if (!ws) {
            printf("FAILED no_relay libcurl has no WebSocket support\n");
            return 2;
        }
#else
        printf("FAILED no_relay built without the curl backend\n");
        return 2;
#endif
    } else if (!strcmp(wsname, "libdatachannel")) {
        ws = atyha_libdatachannel_backend_create(NULL);
        if (!ws) {
            printf("FAILED no_relay cannot start the libdatachannel backend\n");
            return 2;
        }
    } else {
        fprintf(stderr, "--ws curl|libdatachannel\n");
        return 64;
    }
    if (argc >= 2 && !strcmp(argv[1], "host")) {
        rc = run_host(app, password, ws);
    } else if (argc >= 3 && !strcmp(argv[1], "join")) {
        rc = run_join(app, argv[2], password, ws);
    } else {
        fprintf(stderr, "usage: echo host|join <code> [--app A] [--password P] [--ws curl|libdatachannel]\n");
        rc = 64;
    }
#ifdef ATYHA_ECHO_CURL
    if (!strcmp(wsname, "curl")) atyha_curl_backend_destroy(ws);
    else
#endif
        atyha_libdatachannel_backend_destroy(ws);
    rtcCleanup();
    return rc;
}
