/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   Nostr events: the NIP-01 id against a hand-written serialization, the
   BIP-340 signature against libsecp256k1's verify, the escaping. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <secp256k1.h>
#include <secp256k1_extrakeys.h>
#include <secp256k1_schnorrsig.h>
#include <sodium.h>

#include "internal.h"
#include "atyha_crypto.h"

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

int main(void)
{
    nj_nostr_key key;
    const char* topic = "1897085f16940740700492fa8a9c76821a294b44c804e1266c5f1472a9af9a3a";
    /* quotes, a backslash, every escape NIP-01 names, another control
       character, and UTF-8 that must stay raw */
    const char* content = "{\"v\":1,\"x\":\"a\\\\b\"}\n\r\t\b\f\x01 ação ✓ </script>";
    const char* escaped =
        "\"{\\\"v\\\":1,\\\"x\\\":\\\"a\\\\\\\\b\\\"}\\n\\r\\t\\b\\f\\u0001 ação ✓ </script>\"";
    char hand[1024], id_hex[65], want_hex[65];
    uint8_t want[32], id[32], sig[64], pk[32];
    char* ev_text;
    char* ser;
    nj_value *ev, *e;
    secp256k1_xonly_pubkey xpk;
    const secp256k1_context* vctx = secp256k1_context_static;
    int64_t created = 1764500000;

    if (atyha_crypto_init()) return 2;
    CHECK(nj_nostr_key_new(&key) == 0, "key");

    /* escaping */
    {
        nj_buf b = {0};
        nj_buf_json_str(&b, content, strlen(content));
        CHECK(!strcmp(b.p, escaped), "escape\n  got  %s\n  want %s", b.p, escaped);
        nj_buf_free(&b);
    }

    /* the serialization, by hand */
    snprintf(hand, sizeof hand, "[0,\"%s\",%lld,21490,[[\"x\",\"%s\"]],%s]", key.pubkey_hex, (long long)created, topic,
             escaped);
    ser = nj_nostr_serialize(key.pubkey_hex, created, ATYHA_KIND, topic, content);
    CHECK(!strcmp(ser, hand), "serialization\n  got  %s\n  want %s", ser, hand);
    free(ser);
    crypto_hash_sha256(want, (const uint8_t*)hand, strlen(hand));
    nj_hex(want, 32, want_hex);

    ev_text = nj_nostr_event(&key, topic, content, created, id_hex);
    CHECK(ev_text != NULL, "event");
    CHECK(!strcmp(id_hex, want_hex), "id %s, want %s", id_hex, want_hex);
    printf("event: %s\n", ev_text);

    ev = nj_parse(ev_text, strlen(ev_text));
    CHECK(ev && ev->type == NJ_ARRAY && !strcmp(nj_at(ev, 0)->str, "EVENT"), "parses as [\"EVENT\", {...}]");
    e = nj_at(ev, 1);
    CHECK(!strcmp(nj_get_str(e, "id"), want_hex), "event id field");
    CHECK(!strcmp(nj_get_str(e, "content"), content), "content round trip");
    CHECK(!strcmp(nj_get_str(e, "pubkey"), key.pubkey_hex), "pubkey");
    CHECK(nj_get(e, "kind")->num == ATYHA_KIND && nj_get(e, "created_at")->num == (double)created, "kind, time");

    /* the signature, checked by libsecp256k1 */
    nj_unhex(nj_get_str(e, "sig"), 128, sig);
    nj_unhex(nj_get_str(e, "id"), 64, id);
    nj_unhex(key.pubkey_hex, 64, pk);
    CHECK(secp256k1_xonly_pubkey_parse(vctx, &xpk, pk), "pubkey parses");
    CHECK(secp256k1_schnorrsig_verify(vctx, sig, id, 32, &xpk), "signature verifies");
    id[0] ^= 1;
    CHECK(!secp256k1_schnorrsig_verify(vctx, sig, id, 32, &xpk), "a changed id does not verify");

    /* two keys differ */
    {
        nj_nostr_key k2;
        nj_nostr_key_new(&k2);
        CHECK(strcmp(k2.pubkey_hex, key.pubkey_hex), "fresh keys");
        nj_nostr_key_free(&k2);
    }

    nj_free(ev);
    free(ev_text);
    nj_nostr_key_free(&key);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
