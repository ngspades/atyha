/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The host and joiner state machines over the in-memory bus, on a simulated
   clock (as ts/test/session.test.ts). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "atyha.h"

static int failures, checks;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(cond)) {                                                                                                 \
            failures++;                                                                                                \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

typedef enum { REPLY_ANSWER, REPLY_REJECT, REPLY_LATE } reply_mode;

typedef struct result {
    atyha_error error;
    char reason[256];
    char sdp[256];
    char host_meta[256];
    char ice_url[256];
    char seen_meta[256]; /* the joiner's meta, as the host saw it */
    int offers;
    int64_t elapsed;
} result;

static atyha_host* make_host(atyha_memory_hub* hub, const char* app, const char* password, int budget)
{
    static const char* urls[] = {"stun:example.org"};
    atyha_ice_server ice;
    atyha_host_config hc;
    memset(&hc, 0, sizeof hc);
    ice.urls = urls;
    ice.url_count = 1;
    ice.username = NULL;
    ice.credential = NULL;
    hc.app = app;
    hc.password = password;
    hc.meta = "{\"name\":\"room\"}";
    hc.ice = &ice;
    hc.ice_count = 1;
    hc.hello_budget = budget;
    hc.transport.bus_open = atyha_memory_bus_open;
    hc.transport.bus_user = hub;
    return atyha_host_create(&hc);
}

/* one join against host, both polled every 20 ms of simulated time */
static result run(atyha_memory_hub* hub, atyha_host* host, const char* app, const char* code, const char* password,
                  int timeout_ms, reply_mode mode, int64_t* clock)
{
    result r;
    atyha_join_config jc;
    atyha_joiner* j;
    atyha_event ev;
    int64_t start = *clock, late_at = -1;
    char late_attempt[64] = "", late_sdp[200] = "";
    memset(&r, 0, sizeof r);
    memset(&jc, 0, sizeof jc);
    jc.app = app;
    jc.code = code;
    jc.password = password;
    jc.meta = "{\"player\":\"p\"}";
    jc.timeout_ms = timeout_ms;
    jc.transport.bus_open = atyha_memory_bus_open;
    jc.transport.bus_user = hub;
    j = atyha_joiner_create(&jc);
    if (!j) {
        r.error = (atyha_error)-1;
        return r;
    }
    while (!atyha_joiner_done(j) && *clock - start < 60000) {
        while (atyha_joiner_poll(j, *clock, &ev)) {
            if (ev.type == ATYHA_EV_NEED_OFFER) {
                snprintf(r.host_meta, sizeof r.host_meta, "%s", ev.meta ? ev.meta : "");
                if (ev.ice_count > 0) snprintf(r.ice_url, sizeof r.ice_url, "%s", ev.ice[0].urls[0]);
                CHECK(atyha_joiner_set_offer(j, "OFFER") == 0, "set_offer");
            } else if (ev.type == ATYHA_EV_ANSWER) {
                snprintf(r.sdp, sizeof r.sdp, "%s", ev.sdp);
                r.error = ATYHA_OK;
            } else if (ev.type == ATYHA_EV_ERROR) {
                r.error = ev.error;
                snprintf(r.reason, sizeof r.reason, "%s", ev.reason ? ev.reason : "");
            }
        }
        while (host && atyha_host_poll(host, *clock, &ev)) {
            if (ev.type == ATYHA_EV_OFFER) {
                char answer[200];
                r.offers++;
                snprintf(r.seen_meta, sizeof r.seen_meta, "%s", ev.meta ? ev.meta : "");
                snprintf(answer, sizeof answer, "answer to %s", ev.sdp);
                if (mode == REPLY_ANSWER) {
                    CHECK(atyha_host_answer(host, ev.attempt, answer) == 0, "answer");
                    CHECK(atyha_host_answer(host, ev.attempt, answer) < 0, "a second reply is refused");
                } else if (mode == REPLY_REJECT) {
                    CHECK(atyha_host_reject(host, ev.attempt, "server full") == 0, "reject");
                } else {
                    /* the program answers 3 s later, from its own loop */
                    snprintf(late_attempt, sizeof late_attempt, "%s", ev.attempt);
                    snprintf(late_sdp, sizeof late_sdp, "%s", answer);
                    late_at = *clock + 3000;
                }
            }
        }
        if (late_at >= 0 && *clock >= late_at) {
            CHECK(atyha_host_answer(host, late_attempt, late_sdp) == 0, "late answer");
            late_at = -1;
        }
        *clock += 20;
    }
    r.elapsed = *clock - start;
    atyha_joiner_destroy(j);
    return r;
}

int main(void)
{
    int64_t clock = 1000000;
    atyha_memory_hub* hub = atyha_memory_hub_create();
    atyha_host* host;
    result r;
    char shown[ATYHA_CODE_LEN + 2], lower[ATYHA_CODE_LEN + 2];
    int i;

    /* right password, the code as a person would type it */
    host = make_host(hub, "test", "123", 0);
    CHECK(host != NULL, "host");
    atyha_code_display(atyha_host_code(host), shown);
    for (i = 0; shown[i]; i++) lower[i] = (char)(shown[i] >= 'A' && shown[i] <= 'Z' ? shown[i] + 32 : shown[i]);
    lower[i] = 0;
    r = run(hub, host, "test", lower, "123", 0, REPLY_ANSWER, &clock);
    CHECK(r.error == ATYHA_OK, "right password: %s %s", atyha_error_name(r.error), r.reason);
    CHECK(!strcmp(r.sdp, "answer to OFFER"), "answer sdp %s", r.sdp);
    CHECK(!strcmp(r.host_meta, "{\"name\":\"room\"}"), "host meta %s", r.host_meta);
    CHECK(!strcmp(r.ice_url, "stun:example.org"), "ice %s", r.ice_url);
    CHECK(!strcmp(r.seen_meta, "{\"player\":\"p\"}"), "joiner meta %s", r.seen_meta);
    CHECK(atyha_host_is_open(host), "host open");
    printf("right password: %s in %lld ms (simulated)\n", atyha_error_name(r.error), (long long)r.elapsed);
    atyha_host_destroy(host);

    /* no password on either side */
    host = make_host(hub, "test", NULL, 0);
    r = run(hub, host, "test", atyha_host_code(host), "", 0, REPLY_ANSWER, &clock);
    CHECK(r.error == ATYHA_OK && !strcmp(r.sdp, "answer to OFFER"), "no password: %s", atyha_error_name(r.error));
    printf("no password: %s\n", atyha_error_name(r.error));

    /* the same host, a late (asynchronous) answer */
    r = run(hub, host, "test", atyha_host_code(host), NULL, 0, REPLY_LATE, &clock);
    CHECK(r.error == ATYHA_OK && r.offers == 1, "late answer: %s, %d offers", atyha_error_name(r.error), r.offers);
    CHECK(r.elapsed >= 3000, "late answer took %lld ms", (long long)r.elapsed);
    printf("late answer: %s after %lld ms\n", atyha_error_name(r.error), (long long)r.elapsed);
    atyha_host_destroy(host);

    /* wrong password: reported after the 4 s wait */
    host = make_host(hub, "test", "123", 0);
    r = run(hub, host, "test", atyha_host_code(host), "124", 0, REPLY_ANSWER, &clock);
    CHECK(r.error == ATYHA_ERR_WRONG_PASSWORD, "wrong password: %s", atyha_error_name(r.error));
    CHECK(r.offers == 0, "no offer reached the program");
    CHECK(r.elapsed >= 4000 && r.elapsed < 6000, "wrong password after %lld ms", (long long)r.elapsed);
    printf("wrong password: %s after %lld ms\n", atyha_error_name(r.error), (long long)r.elapsed);
    atyha_host_destroy(host);

    /* another application never reaches the host */
    host = make_host(hub, "test", NULL, 0);
    r = run(hub, host, "other", atyha_host_code(host), NULL, 300, REPLY_ANSWER, &clock);
    CHECK(r.error == ATYHA_ERR_NO_ROOM, "other app: %s", atyha_error_name(r.error));
    printf("other app: %s\n", atyha_error_name(r.error));
    atyha_host_destroy(host);

    /* nobody hosts the code, with the default 25 s deadline */
    r = run(hub, NULL, "test", "HK4M-7TRW", NULL, 0, REPLY_ANSWER, &clock);
    CHECK(r.error == ATYHA_ERR_NO_ROOM && r.elapsed >= 25000 && r.elapsed < 26000, "no room: %s after %lld",
          atyha_error_name(r.error), (long long)r.elapsed);
    printf("no room: %s after %lld ms\n", atyha_error_name(r.error), (long long)r.elapsed);

    /* the application refuses */
    host = make_host(hub, "test", NULL, 0);
    r = run(hub, host, "test", atyha_host_code(host), NULL, 0, REPLY_REJECT, &clock);
    CHECK(r.error == ATYHA_ERR_REJECTED && !strcmp(r.reason, "server full"), "rejected: %s %s",
          atyha_error_name(r.error), r.reason);
    printf("rejected: %s \"%s\"\n", atyha_error_name(r.error), r.reason);
    atyha_host_destroy(host);

    /* the hello budget: two guesses spend it, the right password then meets nobody */
    host = make_host(hub, "test", "pw", 2);
    r = run(hub, host, "test", atyha_host_code(host), "a", 0, REPLY_ANSWER, &clock);
    CHECK(r.error == ATYHA_ERR_WRONG_PASSWORD, "guess a: %s", atyha_error_name(r.error));
    r = run(hub, host, "test", atyha_host_code(host), "b", 0, REPLY_ANSWER, &clock);
    CHECK(r.error == ATYHA_ERR_WRONG_PASSWORD, "guess b: %s", atyha_error_name(r.error));
    r = run(hub, host, "test", atyha_host_code(host), "pw", 300, REPLY_ANSWER, &clock);
    CHECK(r.error == ATYHA_ERR_NO_ROOM, "budget spent: %s", atyha_error_name(r.error));
    printf("hello budget: third join %s\n", atyha_error_name(r.error));
    /* a minute later the window has moved on */
    clock += 61000;
    r = run(hub, host, "test", atyha_host_code(host), "pw", 0, REPLY_ANSWER, &clock);
    CHECK(r.error == ATYHA_OK, "budget renewed: %s", atyha_error_name(r.error));
    printf("hello budget: a minute later %s\n", atyha_error_name(r.error));
    atyha_host_destroy(host);

    /* a bad code, and a cancel */
    r = run(hub, NULL, "test", "HK4M-7TR0", NULL, 0, REPLY_ANSWER, &clock);
    CHECK(r.error == ATYHA_ERR_BAD_CODE, "bad code: %s", atyha_error_name(r.error));
    {
        atyha_join_config jc;
        atyha_joiner* j;
        atyha_event ev;
        int got = 0;
        memset(&jc, 0, sizeof jc);
        jc.app = "test";
        jc.code = "HK4M7TRW";
        jc.transport.bus_open = atyha_memory_bus_open;
        jc.transport.bus_user = hub;
        j = atyha_joiner_create(&jc);
        while (atyha_joiner_poll(j, clock, &ev)) {}
        atyha_joiner_cancel(j);
        while (atyha_joiner_poll(j, clock, &ev))
            if (ev.type == ATYHA_EV_ERROR) got = ev.error;
        CHECK(got == ATYHA_ERR_CANCELLED, "cancelled: %s", atyha_error_name((atyha_error)got));
        atyha_joiner_destroy(j);
    }

    /* configs the library refuses */
    {
        atyha_host_config hc;
        memset(&hc, 0, sizeof hc);
        hc.transport.bus_open = atyha_memory_bus_open;
        hc.transport.bus_user = hub;
        CHECK(atyha_host_create(&hc) == NULL, "no app");
        hc.app = "test";
        hc.meta = "[1]";
        CHECK(atyha_host_create(&hc) == NULL, "meta not an object");
        hc.meta = NULL;
        hc.code = "nope";
        CHECK(atyha_host_create(&hc) == NULL, "bad host code");
        hc.code = "hk4m-7trw";
        host = atyha_host_create(&hc);
        CHECK(host && !strcmp(atyha_host_code(host), "HK4M7TRW"), "host with a given code");
        atyha_host_destroy(host);
    }

    /* libdatachannel's form of a TURN url */
    {
        const char* urls[] = {"turn:turn.example.org:3478?transport=udp"};
        atyha_ice_server s;
        char out[256];
        s.urls = urls;
        s.url_count = 1;
        s.username = "user";
        s.credential = "p@ss:w";
        atyha_ice_url_libdatachannel(&s, 0, out, sizeof out);
        CHECK(!strcmp(out, "turn:user:p%40ss%3Aw@turn.example.org:3478?transport=udp"), "turn url %s", out);
    }

    atyha_memory_hub_destroy(hub);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
