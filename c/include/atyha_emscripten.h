/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The browser's WebSocket as an atyha backend (Emscripten builds; compiled
   into atyha when EMSCRIPTEN is set). Link with -lwebsocket.js. The
   browser calls back on the main thread between frames; the callbacks only
   queue, the polls drain. */
#ifndef ATYHA_EMSCRIPTEN_H
#define ATYHA_EMSCRIPTEN_H

#include "atyha.h"

#ifdef __cplusplus
extern "C" {
#endif

atyha_ws_backend* atyha_emscripten_backend_create(void);
void atyha_emscripten_backend_destroy(atyha_ws_backend* backend);

#ifdef __cplusplus
}
#endif

#endif
