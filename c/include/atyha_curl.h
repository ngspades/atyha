/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The libcurl WebSocket backend (target atyha_curl): every connection is an
   easy handle with CURLOPT_CONNECT_ONLY = 2 driven by one multi handle, so
   connecting (DNS, TCP, TLS, the upgrade) never blocks the poll; then
   curl_ws_send / curl_ws_recv, non-blocking. Needs libcurl 8.11 or later
   built with WebSocket support ("ws"/"wss" in `curl -V`'s protocols). */
#ifndef ATYHA_CURL_H
#define ATYHA_CURL_H

#include "atyha.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct atyha_curl_options {
    const char* ca_file;     /* CURLOPT_CAINFO, or NULL for libcurl's default */
    const char* user_agent;  /* NULL: "atyha/1" */
    int connect_timeout_ms;  /* 0: 10000 */
} atyha_curl_options;

/* NULL when libcurl lacks WebSocket support or out of memory. Calls
   curl_global_init(CURL_GLOBAL_DEFAULT) (libcurl's own global state). One
   backend serves any number of buses; it must outlive them. */
atyha_ws_backend* atyha_curl_backend_create(const atyha_curl_options* options);
void atyha_curl_backend_destroy(atyha_ws_backend* backend);

#ifdef __cplusplus
}
#endif

#endif
