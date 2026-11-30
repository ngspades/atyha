/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   libdatachannel's own WebSocket client (rtc/rtc.h) as an atyha backend
   (target atyha_libdatachannel), for programs that already link
   libdatachannel (built with NO_WEBSOCKET OFF) and OpenSSL, and have no
   libcurl with WebSocket support. libdatachannel calls back on its own
   threads; those callbacks only queue under a lock, the polls drain. */
#ifndef ATYHA_LIBDATACHANNEL_H
#define ATYHA_LIBDATACHANNEL_H

#include "atyha.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct atyha_libdatachannel_options {
    int disable_tls_verification; /* 0 (default): verify the relays' certificates */
    int connection_timeout_ms;    /* 0: libdatachannel's default */
} atyha_libdatachannel_options;

/* options may be NULL. The program keeps libdatachannel initialised (it
   calls rtcCleanup itself, after destroying the backend). */
atyha_ws_backend* atyha_libdatachannel_backend_create(const atyha_libdatachannel_options* options);
void atyha_libdatachannel_backend_destroy(atyha_ws_backend* backend);

#ifdef __cplusplus
}
#endif

#endif
