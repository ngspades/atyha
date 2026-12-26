# Atyha in C and C++

`c/` in the repository is a C99 library: poll-driven and single-threaded (call `atyha_*_poll(obj, now_ms)` every
frame and drain its events; nothing runs behind your back), for macOS, Linux, Windows (MSVC), iOS, Android and
Emscripten. It is **signalling only**: your program makes the peer connection with its own WebRTC stack
(libdatachannel is the usual choice; the echo example uses it). Read `c/README.md` for the full API and build
options.

## Build

```bash
brew install libsodium curl      # or: apt install libsodium-dev libcurl4-openssl-dev
cmake -S c -B build -DCMAKE_PREFIX_PATH="$(brew --prefix curl);$(brew --prefix)"
cmake --build build && ctest --test-dir build
```

In your CMake project: `add_subdirectory(path/to/atyha/c)` and link `atyha` plus a WebSocket backend for the
relays: `atyha_curl` (needs libcurl **8.11+ built with WebSockets**; macOS's system libcurl has none, use
Homebrew's) or `atyha_libdatachannel` (reuses libdatachannel's WebSocket, good when the game already links
libdatachannel and OpenSSL). Under Emscripten the browser WebSocket backend is built in; link with
`-lwebsocket.js` and a libsodium built with emcc (`-DSODIUM_ROOT=...`).

## Host

```c
#include "atyha.h"
#include "atyha_curl.h"

atyha_ws_backend* ws = atyha_curl_backend_create(NULL);   /* one for the program */
atyha_transport tr = {0};
tr.ws = ws;                                                /* default public relays */

atyha_host_config hc = {0};
hc.app = APP_ID;                         /* your own long random id */
hc.password = NULL;                      /* or a password */
hc.meta = "{\"name\":\"Ana's room\"}";   /* JSON object sent to joiners, or NULL */
hc.transport = tr;
atyha_host* host = atyha_host_create(&hc);

/* every frame */
atyha_event ev;
while (atyha_host_poll(host, atyha_now_ms(), &ev)) {
    if (ev.type == ATYHA_EV_OPEN) {
        char shown[ATYHA_CODE_LEN + 2];
        atyha_code_display(atyha_host_code(host), shown);   /* "HK4M-7TRW": show it */
    }
    if (ev.type == ATYHA_EV_OFFER) {
        /* ev.sdp (the joiner's complete offer), ev.meta (its JSON or NULL), ev.attempt:
           create the peer connection, set the offer, create the answer, wait for ICE gathering
           (at most 5 s), then, from this or any later frame: */
        /* atyha_host_answer(host, ev.attempt, answer_sdp);  or  atyha_host_reject(host, ev.attempt, "room full"); */
    }
}
/* atyha_host_destroy(host) closes the room */
```

## Joiner

```c
atyha_join_config jc = {0};
jc.app = APP_ID; jc.code = typed_text; jc.password = pw; jc.meta = "{\"player\":\"p1\"}";
jc.transport = tr;
atyha_joiner* j = atyha_joiner_create(&jc);

while (atyha_joiner_poll(j, atyha_now_ms(), &ev)) switch (ev.type) {
case ATYHA_EV_NEED_OFFER:  /* ev.ice / ev.ice_count: the host's servers (use them when > 0), ev.meta: the host's.
                              Create the connection and both channels, gather, then: */
    atyha_joiner_set_offer(j, offer_sdp); break;
case ATYHA_EV_ANSWER:      /* ev.sdp: set it as the remote description; the joiner is done */ break;
case ATYHA_EV_ERROR:       /* atyha_error_name(ev.error): "no_room", "wrong_password", "rejected" (ev.reason)... */ break;
case ATYHA_EV_LOG:         /* ev.text */ break;
}
```

## The data channel profile (what other Atyha clients expect)

To interoperate with the browser, Unity, Godot and Go clients, the **joiner** creates two channels before its
offer: `reliable` (ordered, reliable) and `unreliable` (unordered, `maxRetransmits = 0`). The host accepts them by
label and closes any other. No trickle ICE: wait for gathering to complete (at most 5 s) and send the complete SDP.
Default ICE server: `stun:stun.l.google.com:19302`; `atyha_ice_url_libdatachannel` formats the host's list for
libdatachannel. `c/examples/` (the echo example) is the reference for doing this with libdatachannel.

## Notes

- Strings an event points to stay valid until the next poll of the same object; copy what you keep.
- `now_ms` may be any monotonic millisecond clock (`atyha_now_ms()`). The directory lister is the exception: it
  takes the wall clock in milliseconds.
- Directory: `atyha_host_set_listing(host, name, players, max, has_password, pow_bits)` on the host
  (the first call lists the room, later ones change it); `atyha_host_unlist(host)` takes an open room off the
  directory (joining by code still works; keep polling, the polls send its `gone`), `atyha_host_relist(host)` lists
  it again with the last values, `atyha_host_list(host, ...)` with new ones, `atyha_host_is_listed(host)`;
  `atyha_lister_open`, `atyha_lister_poll`, `atyha_lister_count`, `atyha_lister_get` to read the open rooms.
- C++ engines (custom, SDL, raylib, Defold native extensions, Unreal plugins) wrap the same calls: create the
  objects at startup, poll them from the game loop's tick.
