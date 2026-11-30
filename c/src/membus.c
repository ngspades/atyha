/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The in-memory hub (tests): every bus of a hub hears the others of its
   topic; a message is delivered at the receiver's next poll. */
#include <stdlib.h>
#include <string.h>

#include "internal.h"

typedef struct mem_msg {
    char* text;
    struct mem_msg* next;
} mem_msg;

typedef struct mem_bus {
    atyha_bus base;
    atyha_memory_hub* hub;
    char topic[65];
    int ready_sent;
    mem_msg *head, *tail;
    char* current;
    struct mem_bus* next;
} mem_bus;

struct atyha_memory_hub {
    mem_bus* members;
};

atyha_memory_hub* atyha_memory_hub_create(void) { return (atyha_memory_hub*)calloc(1, sizeof(atyha_memory_hub)); }

void atyha_memory_hub_destroy(atyha_memory_hub* hub) { free(hub); }

static void mem_publish(atyha_bus* b, const char* message, int64_t now)
{
    mem_bus* me = (mem_bus*)b;
    mem_bus* m;
    (void)now;
    for (m = me->hub->members; m; m = m->next) {
        mem_msg* q;
        if (m == me || strcmp(m->topic, me->topic)) continue;
        q = (mem_msg*)calloc(1, sizeof *q);
        if (!q) continue;
        q->text = nj_strdup(message);
        if (m->tail) m->tail->next = q;
        else m->head = q;
        m->tail = q;
    }
}

static int mem_poll(atyha_bus* b, int64_t now, atyha_bus_event* ev)
{
    mem_bus* me = (mem_bus*)b;
    mem_msg* q;
    (void)now;
    free(me->current);
    me->current = NULL;
    if (!me->ready_sent) {
        me->ready_sent = 1;
        ev->type = ATYHA_BUS_READY;
        ev->text = NULL;
        return 1;
    }
    q = me->head;
    if (!q) {
        ev->type = ATYHA_BUS_NONE;
        ev->text = NULL;
        return 0;
    }
    me->head = q->next;
    if (!me->head) me->tail = NULL;
    me->current = q->text;
    free(q);
    ev->type = ATYHA_BUS_MESSAGE;
    ev->text = me->current;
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
    free(me->current);
    free(me);
}

atyha_bus* atyha_memory_bus_open(void* hub, const char* topic)
{
    mem_bus* b;
    if (!hub || !topic || strlen(topic) > 64) return NULL;
    b = (mem_bus*)calloc(1, sizeof *b);
    if (!b) return NULL;
    b->base.publish = mem_publish;
    b->base.poll = mem_poll;
    b->base.destroy = mem_destroy;
    b->hub = (atyha_memory_hub*)hub;
    strcpy(b->topic, topic);
    b->next = b->hub->members;
    b->hub->members = b;
    return &b->base;
}
