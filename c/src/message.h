/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The messages of spec section 6: parse (checked field by field) and write. */
#ifndef ATYHA_MESSAGE_H
#define ATYHA_MESSAGE_H

#include <stdint.h>

enum { NJ_HELLO = 1, NJ_PAKE, NJ_OFFER, NJ_ANSWER, NJ_REJECT };

#define NJ_ID_B64 23 /* 16 bytes in b64u (22) + NUL */

typedef struct nj_msg {
    int t;
    char sid[NJ_ID_B64];
    uint8_t sid_bytes[16];
    char from[NJ_ID_B64];
    char to[NJ_ID_B64]; /* "" when absent */
    uint8_t Y[32];
    int has_Y;
    char* c; /* malloc'd, or NULL */
} nj_msg;

const char* nj_msg_type_name(int t);
/* 0 ok (free with nj_msg_free), -1 not a message */
int nj_msg_parse(const char* text, nj_msg* out);
void nj_msg_free(nj_msg* m);
/* the JSON text (malloc'd); to, Y and c may be NULL */
char* nj_msg_write(int t, const char* sid, const char* from, const char* to, const uint8_t* Y, const char* c);

#endif
