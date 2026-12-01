/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The in-memory hub (tests): every bus of a hub hears the others of its
   topic; a message is delivered at the receiver's next poll. Each bus has
   its own random pubkey, and a publish_pow builds the same unsigned event
   as the Nostr bus (its id is the NIP-01 hash), so the directory's proof of
   work can be tested without relays. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sodium.h>

#include "internal.h"
#include "atyha_crypto.h"

#define POW_SLICE 4096

typedef struct mem_msg {
    char* text;
    int has_id;
    char id[65];
    char pubkey[65];
    int64_t created;
    struct mem_msg* next;
} mem_msg;

typedef struct mem_job {
    nj_miner* miner;
    struct mem_job* next;
} mem_job;

typedef struct mem_bus {
    atyha_bus base;
    atyha_memory_hub* hub;
    char topic[65];
    char pubkey[65];
    int ready_sent;
    mem_msg *head, *tail;
    mem_msg* current;
    mem_job *jobs, *jobs_tail;
    struct mem_bus* next;
} mem_bus;

struct atyha_memory_hub {
    mem_bus* members;
};

atyha_memory_hub* atyha_memory_hub_create(void) { return (atyha_memory_hub*)calloc(1, sizeof(atyha_memory_hub)); }

void atyha_memory_hub_destroy(atyha_memory_hub* hub) { free(hub); }

static void deliver(mem_bus* me, const char* text, const char* id_hex, int64_t created)
{
    mem_bus* m;
    for (m = me->hub->members; m; m = m->next) {
        mem_msg* q;
        if (m == me || strcmp(m->topic, me->topic)) continue;
        q = (mem_msg*)calloc(1, sizeof *q);
        if (!q) continue;
        q->text = nj_strdup(text);
        if (id_hex) {
            q->has_id = 1;
            memcpy(q->id, id_hex, 65);
        }
        memcpy(q->pubkey, me->pubkey, 65);
        q->created = created;
        if (!q->text) {
            free(q);
            continue;
        }
        if (m->tail) m->tail->next = q;
        else m->head = q;
        m->tail = q;
    }
}

static void mem_publish(atyha_bus* b, const char* message, int64_t now)
{
    (void)now;
    deliver((mem_bus*)b, message, NULL, (int64_t)time(NULL));
}

static int mem_publish_pow(atyha_bus* b, const char* message, int pow_bits, int64_t now)
{
    mem_bus* me = (mem_bus*)b;
    mem_job* j;
    (void)now;
    if (!message || pow_bits < 0) return -1;
    j = (mem_job*)calloc(1, sizeof *j);
    if (!j) return -1;
    j->miner = nj_miner_new(me->pubkey, (int64_t)time(NULL), me->topic, message, pow_bits);
    if (!j->miner) {
        free(j);
        return -1;
    }
    if (me->jobs_tail) me->jobs_tail->next = j;
    else me->jobs = j;
    me->jobs_tail = j;
    return 0;
}

static int mem_pow_pending(const atyha_bus* b) { return ((const mem_bus*)b)->jobs != NULL; }

static void jobs_step(mem_bus* me)
{
    mem_job* j = me->jobs;
    char id[65];
    if (!j) return;
    if (nj_miner_run(j->miner, POW_SLICE)) {
        nj_hex(nj_miner_id(j->miner), 32, id);
        deliver(me, nj_miner_content(j->miner), id, nj_miner_created(j->miner));
        me->jobs = j->next;
        if (!me->jobs) me->jobs_tail = NULL;
        nj_miner_free(j->miner);
        free(j);
    }
}

static int mem_poll(atyha_bus* b, int64_t now, atyha_bus_event* ev)
{
    mem_bus* me = (mem_bus*)b;
    mem_msg* q;
    (void)now;
    if (me->current) {
        free(me->current->text);
        free(me->current);
        me->current = NULL;
    }
    ev->id = NULL;
    ev->pubkey = NULL;
    ev->created_at = 0;
    ev->text = NULL;
    jobs_step(me);
    if (!me->ready_sent) {
        me->ready_sent = 1;
        ev->type = ATYHA_BUS_READY;
        return 1;
    }
    q = me->head;
    if (!q) {
        ev->type = ATYHA_BUS_NONE;
        return 0;
    }
    me->head = q->next;
    if (!me->head) me->tail = NULL;
    me->current = q;
    ev->type = ATYHA_BUS_MESSAGE;
    ev->text = q->text;
    ev->pubkey = q->pubkey;
    ev->created_at = q->created;
    if (q->has_id) ev->id = q->id;
    return 1;
}

static void mem_destroy(atyha_bus* b)
{
    mem_bus* me = (mem_bus*)b;
    mem_bus** pm;
    for (pm = &me->hub->members; *pm; pm = &(*pm)->next)
        if (*pm == me) {
            *pm = me->next;
            break;
        }
    while (me->head) {
        mem_msg* q = me->head;
        me->head = q->next;
        free(q->text);
        free(q);
    }
    while (me->jobs) {
        mem_job* j = me->jobs;
        me->jobs = j->next;
        nj_miner_free(j->miner);
        free(j);
    }
    if (me->current) {
        free(me->current->text);
        free(me->current);
    }
    free(me);
}

atyha_bus* atyha_memory_bus_open(void* hub, const char* topic)
{
    mem_bus* b;
    uint8_t key[32];
    if (!hub || !topic || strlen(topic) > 64 || atyha_crypto_init()) return NULL;
    b = (mem_bus*)calloc(1, sizeof *b);
    if (!b) return NULL;
    b->base.publish = mem_publish;
    b->base.poll = mem_poll;
    b->base.destroy = mem_destroy;
    b->base.publish_pow = mem_publish_pow;
    b->base.pow_pending = mem_pow_pending;
    b->hub = (atyha_memory_hub*)hub;
    strcpy(b->topic, topic);
    randombytes_buf(key, sizeof key);
    nj_hex(key, sizeof key, b->pubkey);
    b->next = b->hub->members;
    b->hub->members = b;
    return &b->base;
}
