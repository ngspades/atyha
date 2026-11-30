/* SPDX-License-Identifier: MIT
   Copyright (c) 2026 ngspades contributors

   The protocol's building blocks (spec sections 1, 4, 5), exposed for tests
   and for other implementations to check against. No I/O. The sessions of
   atyha.h use them; most programs never need this header.

   Functions that produce bytes of variable length write at most cap bytes
   and return the length the result needs (call with cap 0 to learn it). */
#ifndef ATYHA_CRYPTO_H
#define ATYHA_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* libsodium's initialisation (idempotent; every create of atyha.h calls it).
   0 ok, -1 libsodium could not start. */
int atyha_crypto_init(void);

/* lv_cat (spec 1): n parts, each preceded by its LEB128 length */
size_t atyha_lv_cat(uint8_t* out, size_t cap, int n, const uint8_t* const* parts, const size_t* lens);

/* PRS = lv_cat(code, password), CI = lv_cat("atyha/1", app) */
size_t atyha_prs(const char* code, const char* password, uint8_t* out, size_t cap);
size_t atyha_ci(const char* app, uint8_t* out, size_t cap);

/* CPace (draft-irtf-cfrg-cpace-21, CPACE-RISTR255-SHA512) */
size_t atyha_cpace_generator_string(const uint8_t* prs, size_t prs_len, const uint8_t* ci, size_t ci_len,
                                     const uint8_t* sid, size_t sid_len, uint8_t* out, size_t cap);
/* g = element_derivation(SHA-512(generator_string)); 0 ok */
int atyha_cpace_generator(const uint8_t* prs, size_t prs_len, const uint8_t* ci, size_t ci_len,
                           const uint8_t* sid, size_t sid_len, uint8_t g[32]);
/* a secret scalar: 32 random bytes, bits above 252 cleared, never 0 */
void atyha_cpace_sample_scalar(uint8_t y[32]);
/* Y = y * g; 0 ok, -1 when the result is the identity */
int atyha_cpace_share(const uint8_t g[32], const uint8_t y[32], uint8_t Y[32]);
/* K = y * X; -1 when X does not decode or K is the identity (abort) */
int atyha_cpace_scalar_mult_vfy(const uint8_t y[32], const uint8_t X[32], uint8_t K[32]);
/* ISK = SHA-512(lv_cat("CPaceRistretto255_ISK", sid, K) || lv_cat(Ya, "") || lv_cat(Yb, "")) */
void atyha_cpace_isk(const uint8_t* sid, size_t sid_len, const uint8_t K[32], const uint8_t Ya[32],
                      const uint8_t Yb[32], uint8_t isk[64]);

/* k_hj, k_jh = HKDF-SHA-256(ISK, salt sid, "atyha/1 host to joiner" / "... joiner to host", 32) */
void atyha_keys(const uint8_t isk[64], const uint8_t* sid, size_t sid_len, uint8_t k_hj[32], uint8_t k_jh[32]);

/* sealing (spec 5): ChaCha20-Poly1305, nonce 11 zero bytes || n,
   AD = lv_cat("atyha/1", t, sid). seal returns the length of b64u(c || tag)
   (out gets it NUL-terminated when cap > that). open returns the plaintext
   length, or -1 when c does not decode or does not open; plain gets at most
   cap bytes (plus a NUL when room is left). */
size_t atyha_seal(const uint8_t key[32], int n, const char* t, const uint8_t sid[16], const uint8_t* plain,
                   size_t plain_len, char* out, size_t cap);
long atyha_open(const uint8_t key[32], int n, const char* t, const uint8_t sid[16], const char* c, uint8_t* plain,
                 size_t cap);

/* base64url without padding (spec 1); decode refuses padding, characters
   outside the alphabet and non-zero trailing bits: -1 */
size_t atyha_b64u_encode(const uint8_t* in, size_t len, char* out, size_t cap);
long atyha_b64u_decode(const char* in, size_t in_len, uint8_t* out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
