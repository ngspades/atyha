/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   Every value of vectors/atyha-v1.json, byte for byte. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "atyha.h"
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

static void check_hex(const char* what, const uint8_t* got, size_t len, const char* want)
{
    char* h = (char*)malloc(2 * len + 1);
    nj_hex(got, len, h);
    CHECK(!strcmp(h, want), "%s\n  got  %s\n  want %s", what, h, want);
    free(h);
}

static char* read_file(const char* path, size_t* len)
{
    FILE* f = fopen(path, "rb");
    char* s;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    s = (char*)malloc((size_t)n + 1);
    if (fread(s, 1, (size_t)n, f) != (size_t)n) n = 0;
    s[n] = 0;
    fclose(f);
    *len = (size_t)n;
    return s;
}

static const char* str(const nj_value* o, const char* k)
{
    const char* s = nj_get_str(o, k);
    if (!s) {
        printf("vectors: no string %s\n", k);
        exit(2);
    }
    return s;
}

static void unhex(const char* hex, uint8_t* out) { nj_unhex(hex, strlen(hex), out); }

static void run_case(const nj_value* c)
{
    const char* app = str(c, "app");
    const char* code = str(c, "code");
    const char* password = str(c, "password");
    char topic[65], sid_b64[32], label[64];
    uint8_t prs[256], ci[128], gs[512], sid[16], g[32], ya[32], yb[32], Ya[32], Yb[32], Ka[32], Kb[32], isk[64];
    uint8_t k_hj[32], k_jh[32];
    size_t prs_len, ci_len, gs_len;
    const nj_value *sealed, *s;

    printf("case app=%s code=%s password=\"%s\"\n", app, code, password);
    atyha_topic(app, code, topic);
    CHECK(!strcmp(topic, str(c, "topic")), "topic %s", topic);
    prs_len = atyha_prs(code, password, prs, sizeof prs);
    check_hex("prs", prs, prs_len, str(c, "prs"));
    ci_len = atyha_ci(app, ci, sizeof ci);
    check_hex("ci", ci, ci_len, str(c, "ci"));
    unhex(str(c, "sid"), sid);
    atyha_b64u_encode(sid, 16, sid_b64, sizeof sid_b64);
    CHECK(!strcmp(sid_b64, str(c, "sid_b64u")), "sid_b64u %s", sid_b64);
    gs_len = atyha_cpace_generator_string(prs, prs_len, ci, ci_len, sid, 16, gs, sizeof gs);
    check_hex("generator_string", gs, gs_len, str(c, "generator_string"));
    CHECK(!atyha_cpace_generator(prs, prs_len, ci, ci_len, sid, 16, g), "generator");
    check_hex("g", g, 32, str(c, "g"));
    unhex(str(c, "ya"), ya);
    unhex(str(c, "yb"), yb);
    CHECK(!atyha_cpace_share(g, ya, Ya), "Ya");
    CHECK(!atyha_cpace_share(g, yb, Yb), "Yb");
    check_hex("Ya", Ya, 32, str(c, "Ya"));
    check_hex("Yb", Yb, 32, str(c, "Yb"));
    CHECK(!atyha_cpace_scalar_mult_vfy(ya, Yb, Ka), "K (joiner)");
    CHECK(!atyha_cpace_scalar_mult_vfy(yb, Ya, Kb), "K (host)");
    check_hex("K (joiner)", Ka, 32, str(c, "K"));
    check_hex("K (host)", Kb, 32, str(c, "K"));
    atyha_cpace_isk(sid, 16, Ka, Ya, Yb, isk);
    check_hex("ISK", isk, 64, str(c, "ISK"));
    atyha_keys(isk, sid, 16, k_hj, k_jh);
    check_hex("k_hj", k_hj, 32, str(c, "k_hj"));
    check_hex("k_jh", k_jh, 32, str(c, "k_jh"));

    sealed = nj_get(c, "sealed");
    for (s = sealed ? sealed->child : NULL; s; s = s->next) {
        const char* key = str(s, "key");
        const uint8_t* k = !strcmp(key, "k_hj") ? k_hj : k_jh;
        int n = (int)nj_get(s, "n")->num;
        const char* t = str(s, "t");
        const char* plain = str(s, "plaintext");
        char out[1024];
        uint8_t back[1024];
        long got;
        size_t need = atyha_seal(k, n, t, sid, (const uint8_t*)plain, strlen(plain), out, sizeof out);
        snprintf(label, sizeof label, "sealed %s n=%d", t, n);
        CHECK(need < sizeof out && !strcmp(out, str(s, "c_b64u")), "%s\n  got  %s\n  want %s", label, out,
              str(s, "c_b64u"));
        got = atyha_open(k, n, t, sid, str(s, "c_b64u"), back, sizeof back);
        CHECK(got == (long)strlen(plain) && !memcmp(back, plain, (size_t)got), "open %s", label);
        /* the wrong number, type or key does not open */
        CHECK(atyha_open(k, n ^ 1, t, sid, out, back, sizeof back) < 0, "open with another number");
        CHECK(atyha_open(k, n, "hello", sid, out, back, sizeof back) < 0, "open with another type");
        CHECK(atyha_open(k == k_hj ? k_jh : k_hj, n, t, sid, out, back, sizeof back) < 0, "open with another key");
    }
    /* the identity, and a share that does not decode, abort */
    {
        uint8_t zero[32] = {0}, bad[32], K[32];
        memset(bad, 0xff, sizeof bad);
        CHECK(atyha_cpace_scalar_mult_vfy(ya, zero, K) < 0, "identity refused");
        CHECK(atyha_cpace_scalar_mult_vfy(ya, bad, K) < 0, "non-canonical share refused");
    }
}

int main(int argc, char** argv)
{
    size_t len;
    char* text;
    nj_value *root, *v, *c;
    if (argc < 2) {
        printf("usage: test_vectors vectors/atyha-v1.json\n");
        return 2;
    }
    if (atyha_crypto_init()) return 2;
    text = read_file(argv[1], &len);
    if (!text) {
        printf("cannot read %s\n", argv[1]);
        return 2;
    }
    root = nj_parse(text, len);
    if (!root) {
        printf("cannot parse %s\n", argv[1]);
        return 2;
    }
    CHECK(!strcmp(str(root, "protocol"), ATYHA_PROTOCOL), "protocol");

    /* lv_cat */
    v = nj_get(root, "lv_cat");
    {
        const uint8_t* parts[8];
        size_t lens[8];
        uint8_t out[64];
        int n = 0;
        const nj_value* a;
        for (a = nj_get(v, "args")->child; a && n < 8; a = a->next, n++) {
            parts[n] = (const uint8_t*)a->str;
            lens[n] = a->len;
        }
        len = atyha_lv_cat(out, sizeof out, n, parts, lens);
        check_hex("lv_cat", out, len, str(v, "hex"));
    }

    /* parsing */
    for (c = nj_get(root, "parse")->child; c; c = c->next) {
        const char* t = str(c, "text");
        const nj_value* want = nj_get(c, "canonical");
        char out[ATYHA_CODE_LEN + 1];
        int ok = atyha_code_parse(t, out);
        if (want->type == NJ_NULL) {
            CHECK(!ok, "parse \"%s\" should fail, got %s", t, out);
        } else {
            CHECK(ok && !strcmp(out, want->str), "parse \"%s\" -> \"%s\", want %s", t, out, want->str);
            if (ok) {
                char shown[ATYHA_CODE_LEN + 2], again[ATYHA_CODE_LEN + 1];
                atyha_code_display(out, shown);
                CHECK(atyha_code_parse(shown, again) && !strcmp(again, out), "display round trip %s", shown);
            }
        }
    }

    /* generated codes */
    {
        int i, k;
        for (i = 0; i < 500; i++) {
            char code[ATYHA_CODE_LEN + 1], shown[ATYHA_CODE_LEN + 2], back[ATYHA_CODE_LEN + 1];
            atyha_code_generate(code);
            for (k = 0; k < ATYHA_CODE_LEN; k++)
                if (!strchr(ATYHA_ALPHABET, code[k])) break;
            atyha_code_display(code, shown);
            if (k != ATYHA_CODE_LEN || strlen(code) != ATYHA_CODE_LEN || !atyha_code_parse(shown, back) ||
                strcmp(back, code)) {
                CHECK(0, "generated code %s", code);
                break;
            }
        }
    }

    /* step 0 trims Unicode white space too */
    {
        char out[ATYHA_CODE_LEN + 1];
        CHECK(atyha_code_parse("\xc2\xa0 hk4m-7trw\n" "\xe3\x80\x80", out) && !strcmp(out, "HK4M7TRW"), "unicode trim");
        CHECK(!atyha_code_parse("HK4M\xc2\xa0" "7TRW", out), "white space inside is not a separator");
    }

    /* base64url strictness */
    {
        uint8_t b[8];
        CHECK(atyha_b64u_decode("AQ", 2, b, sizeof b) == 1 && b[0] == 1, "b64u AQ");
        CHECK(atyha_b64u_decode("AR", 2, b, sizeof b) < 0, "b64u non-zero trailing bits");
        CHECK(atyha_b64u_decode("AQ==", 4, b, sizeof b) < 0, "b64u padding");
        CHECK(atyha_b64u_decode("A+", 2, b, sizeof b) < 0, "b64u +");
        CHECK(atyha_b64u_decode("A", 1, b, sizeof b) < 0, "b64u length 1 mod 4");
    }

    for (c = nj_get(root, "cases")->child; c; c = c->next) run_case(c);

    nj_free(root);
    free(text);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
