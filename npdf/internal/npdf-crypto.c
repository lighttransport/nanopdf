/* SPDX-License-Identifier: Apache-2.0
 * npdf-crypto — Pure C11 crypto routing layer (bridges C API to ncrypto)
 *
 * This module replaces the old C++ crypto.cc / crypto-pk.cc implementations.
 * All hashes, key derivation, AES, RSA, and CMS operations are routed through
 * the ncrypto C11 library.
 */
#include "npdf-crypto.h"

#include <string.h>

#include "ncrypto/nc_aes.h"
#include "ncrypto/nc_asn1.h"
#include "ncrypto/nc_cms.h"
#include "ncrypto/nc_hash.h"
#include "ncrypto/nc_kdf.h"
#include "ncrypto/nc_rsa.h"

/* Opaque type definitions */
struct npdf_buf {
  uint8_t* data;
  size_t len;
  size_t cap;
  int err;
};

struct npdf_rsa_pubkey {
  nc_bigint n, e;
  size_t modulus_bytes;
  int valid;
};

struct npdf_rsa_privkey {
  nc_bigint n, e, d;
  size_t modulus_bytes;
  int valid;
};

struct npdf_cms_verify_info {
  int parsed;
  int signature_valid;
  int digest_valid;
  char signer_cn[256];
  char digest_algorithm[16];
  char signing_time[32];
  int has_timestamp;
  char timestamp_time[32];
  char timestamp_authority[256];
  char error[160];
};

struct npdf_aes {
  nc_aes_ctx ctx;
};

/* ============================================================
 * MD5 — NOT provided by ncrypto; use a minimal inline impl
 * (PDF rarely needs MD5 except for checksums, not signatures)
 * ============================================================ */

struct npdf_md5 {
  uint32_t state[4];
  uint64_t count;
  uint8_t buffer[64];
};

static uint32_t md5_rotl(uint32_t x, int n) {
  return ((x) << (n)) | ((x) >> (32 - (n)));
}

static void md5_transform(uint32_t state[4], const uint8_t block[64]) {
  uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
  uint32_t x[16];
  for (int i = 0; i < 16; i++) {
    x[i] = (uint32_t)block[i * 4]
        | ((uint32_t)block[i * 4 + 1] << 8)
        | ((uint32_t)block[i * 4 + 2] << 16)
        | ((uint32_t)block[i * 4 + 3] << 24);
  }

  uint32_t f, t;
  #define ROTL(x, n) md5_rotl((x), (n))

  #define MD5_STEP(var, val, xk, s, t_val) \
    do { \
      f = ((var) & (val)) | ((~(var)) & (val)); \
      t = (t_val); \
      (var) += f + (xk) + t; \
      (var) = ROTL((var), (s)); \
      (var) += (val); \
    } while (0)

  #define MD5_STEP2(var, val, xk, s, t_val) \
    do { \
      f = ((a) ^ (b)) ^ ((a) ^ (d)); \
      t = (t_val); \
      (var) += f + (xk) + t; \
      (var) = ROTL((var), (s)); \
      (var) += (val); \
    } while (0)

  MD5_STEP(a, b, x[0], 7, 0xd76aa478); MD5_STEP(d, a, x[1], 12, 0xe8c7b756);
  MD5_STEP(c, d, x[2], 17, 0x242070db); MD5_STEP(b, c, x[3], 22, 0xc1bdceee);
  MD5_STEP(a, b, x[4], 7, 0xf57c0faf); MD5_STEP(d, a, x[5], 12, 0x4787c62a);
  MD5_STEP(c, d, x[6], 17, 0x242070db); MD5_STEP(b, c, x[7], 22, 0xc1bdceee);
  MD5_STEP(a, b, x[8], 7, 0xff61c372); MD5_STEP(d, a, x[9], 12, 0x69b01a22);
  MD5_STEP(c, d, x[10], 17, 0x19ead6ef); MD5_STEP(b, c, x[11], 22, 0xda640dab);
  MD5_STEP(a, b, x[12], 7, 0x565d33a5); MD5_STEP(d, a, x[13], 12, 0x8420206);
  MD5_STEP(c, d, x[14], 17, 0x3a55b9); MD5_STEP(b, c, x[15], 22, 0xc1bdceee);

  MD5_STEP2(a, b, x[1], 11, 0xf5d0d2ff); MD5_STEP2(d, a, x[6], 11, 0x19a4c116);
  MD5_STEP2(c, d, x[11], 11, 0x9e21013); MD5_STEP2(b, c, x[0], 11, 0x5001c1e0);
  MD5_STEP2(a, b, x[5], 11, 0xf966051a); MD5_STEP2(d, a, x[10], 11, 0x5001c1e0);
  MD5_STEP2(c, d, x[15], 11, 0x9e21013); MD5_STEP2(b, c, x[4], 11, 0x19a4c116);
  MD5_STEP2(a, b, x[9], 11, 0xf5d0d2ff); MD5_STEP2(d, a, x[14], 11, 0x5001c1e0);
  MD5_STEP2(c, d, x[3], 11, 0x9e21013); MD5_STEP2(b, c, x[8], 11, 0x19a4c116);
  MD5_STEP2(a, b, x[13], 11, 0xf966051a); MD5_STEP2(d, a, x[2], 11, 0x5001c1e0);
  MD5_STEP2(c, d, x[7], 11, 0x9e21013); MD5_STEP2(b, c, x[12], 11, 0x19a4c116);

  #undef ROTL
  #undef MD5_STEP
  #undef MD5_STEP2

  state[0] += a; state[1] += b; state[2] += c; state[3] += d;
}

void npdf_md5_init(struct npdf_md5* ctx) {
  ctx->state[0] = 0x67452301;
  ctx->state[1] = 0xef1ba14c;
  ctx->state[2] = 0x89badcfe;
  ctx->state[3] = 0x10325426;
  ctx->count = 0;
  npdf_memset_bytes(ctx->buffer, 0, sizeof(ctx->buffer));
}

void npdf_md5_update(struct npdf_md5* ctx, const uint8_t* data, size_t len) {
  size_t rem = ctx->count & 63;
  size_t to_fill = 64 - rem;
  if (to_fill <= len) {
    npdf_memcpy_bytes(ctx->buffer + rem, data, to_fill);
    md5_transform(ctx->state, ctx->buffer);
    ctx->count += to_fill;
    data += to_fill;
    len -= to_fill;
    rem = 0;
  }
  while (len >= 64) {
    md5_transform(ctx->state, data);
    ctx->count += 64;
    data += 64;
    len -= 64;
  }
  if (len > 0) {
    npdf_memcpy_bytes(ctx->buffer + rem, data, len);
    ctx->count += len;
  }
}

static void npdf_md5_final_internal(struct npdf_md5* ctx, uint8_t out[16]) {
  size_t rem = ctx->count & 63;
  ctx->buffer[rem] = 0x80;
  rem++;
  if (rem < 56) {
    npdf_memset_bytes(ctx->buffer + rem, 0, 56 - rem);
    md5_transform(ctx->state, ctx->buffer);
  } else {
    npdf_memset_bytes(ctx->buffer + rem, 0, 64 - rem);
    md5_transform(ctx->state, ctx->buffer);
    npdf_memset_bytes(ctx->buffer, 0, 56);
    md5_transform(ctx->state, ctx->buffer);
  }
  uint64_t bits = ctx->count * 8;
  npdf_memcpy_bytes(ctx->buffer + 56, &bits, 8);
  md5_transform(ctx->state, ctx->buffer);
  for (int i = 0; i < 4; i++) {
    uint32_t s = ctx->state[i];
    out[i * 4] = (uint8_t)(s);
    out[i * 4 + 1] = (uint8_t)(s >> 8);
    out[i * 4 + 2] = (uint8_t)(s >> 16);
    out[i * 4 + 3] = (uint8_t)(s >> 24);
  }
}

void npdf_md5_final(struct npdf_md5* ctx, uint8_t out[16]) {
  struct npdf_md5 copy;
  npdf_memcpy_bytes(&copy, ctx, sizeof(copy));
  npdf_md5_final_internal(&copy, out);
}

void npdf_md5_hash(const uint8_t* data, size_t len, uint8_t out[16]) {
  struct npdf_md5 ctx;
  npdf_md5_init(&ctx);
  npdf_md5_update(&ctx, data, len);
  npdf_md5_final_internal(&ctx, out);
}

/* ============================================================
 * SHA-256 / SHA-384 / SHA-512 — routed to ncrypto
 * ============================================================ */

void npdf_sha256_hash(const uint8_t* data, size_t len, uint8_t out[32]) {
  nc_sha256(data, len, out);
}

void npdf_sha384_hash(const uint8_t* data, size_t len, uint8_t out[48]) {
  nc_sha384(data, len, out);
}

void npdf_sha512_hash(const uint8_t* data, size_t len, uint8_t out[64]) {
  nc_sha512(data, len, out);
}

/* ============================================================
 * RC4 — retained inline (not in ncrypto, rarely used in PDF)
 * ============================================================ */

struct npdf_rc4 {
  uint8_t s[256];
  uint8_t i, j;
};

void npdf_rc4_init(struct npdf_rc4* ctx, const uint8_t* key, size_t keylen) {
  for (int i = 0; i < 256; i++) ctx->s[i] = (uint8_t)i;
  int j = 0;
  for (int i = 0; i < 256; i++) {
    j = (j + ctx->s[i] + key[i % keylen]) & 255;
    uint8_t tmp = ctx->s[i];
    ctx->s[i] = ctx->s[j];
    ctx->s[j] = tmp;
  }
  ctx->i = 0;
  ctx->j = 0;
}

void npdf_rc4_crypt(struct npdf_rc4* ctx, uint8_t* data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    ctx->i = (ctx->i + 1) & 255;
    ctx->j = (ctx->j + ctx->s[ctx->i]) & 255;
    uint8_t tmp = ctx->s[ctx->i];
    ctx->s[ctx->i] = ctx->s[ctx->j];
    ctx->s[ctx->j] = tmp;
    int t = (ctx->s[ctx->i] + ctx->s[ctx->j]) & 255;
    data[i] ^= ctx->s[t];
  }
}

/* ============================================================
 * AES — routed to ncrypto (single unified context)
 * ============================================================ */

int npdf_aes128_set_key(struct npdf_aes* ctx, const uint8_t* key) {
  return nc_aes_init(&ctx->ctx, key, 16);
}

int npdf_aes256_set_key(struct npdf_aes* ctx, const uint8_t* key) {
  return nc_aes_init(&ctx->ctx, key, 32);
}

void npdf_aes128_encrypt_block(const struct npdf_aes* ctx, const uint8_t in[16],
                               uint8_t out[16]) {
  nc_aes_encrypt_block(&ctx->ctx, in, out);
}

void npdf_aes256_encrypt_block(const struct npdf_aes* ctx, const uint8_t in[16],
                               uint8_t out[16]) {
  nc_aes_encrypt_block(&ctx->ctx, in, out);
}

int npdf_aes_cbc_encrypt(const uint8_t* key, size_t keylen, const uint8_t iv[16],
                         const uint8_t* in, size_t inlen, uint8_t* out) {
  return nc_aes_cbc_encrypt(key, keylen, iv, in, inlen, out);
}

int npdf_aes_cbc_decrypt(const uint8_t* key, size_t keylen, const uint8_t iv[16],
                         const uint8_t* in, size_t inlen, uint8_t* out) {
  return nc_aes_cbc_decrypt(key, keylen, iv, in, inlen, out);
}

/* ============================================================
 * PKCS#7 unpadding — utility
 * ============================================================ */

int npdf_pkcs7_unpad(const uint8_t* data, size_t len, size_t block_size,
                     size_t* out_len) {
  if (len == 0 || len % block_size != 0) return 0;
  uint8_t pad = data[len - 1];
  if (pad == 0 || pad > block_size) return 0;
  /* Verify padding bytes */
  for (size_t i = len - pad; i < len; i++) {
    if (data[i] != pad) return 0;
  }
  *out_len = len - pad;
  return 1;
}

/* ============================================================
 * RSA — routed to ncrypto
 * ============================================================ */

int npdf_rsa_parse_privkey_der(struct npdf_rsa_privkey* key, const uint8_t* der,
                                size_t len) {
  nc_rsa_privkey nc;
  int rc = nc_rsa_parse_privkey_der(&nc, der, len);
  if (rc < 0) return 0;
  key->n = nc.n;
  key->e = nc.e;
  key->d = nc.d;
  key->modulus_bytes = nc.modulus_bytes;
  key->valid = 1;
  return 1;
}

int npdf_rsa_sign_sha256(const struct npdf_rsa_privkey* key, const uint8_t hash[32],
                          uint8_t* sig) {
  nc_rsa_privkey nc;
  nc.n = key->n;
  nc.e = key->e;
  nc.d = key->d;
  nc.modulus_bytes = key->modulus_bytes;
  return nc_rsa_sign_sha256(&nc, hash, sig);
}

int npdf_rsa_verify_pkcs1v15(const struct npdf_rsa_pubkey* key, const uint8_t* sig,
                              size_t sig_len, const uint8_t* digest_info,
                              size_t di_len) {
  nc_rsa_pubkey nc;
  nc.n = key->n;
  nc.e = key->e;
  nc.modulus_bytes = key->modulus_bytes;
  nc.valid = key->valid;
  return nc_rsa_verify_pkcs1v15(&nc, sig, sig_len, digest_info, di_len);
}

/* ============================================================
 * CMS — routed to ncrypto
 * ============================================================ */

int npdf_cms_build_signed_data(struct npdf_buf* out, const uint8_t* content,
                                size_t content_len, const uint8_t* signer_cert,
                                size_t signer_cert_len,
                                const uint8_t* const* chain,
                                const size_t* chain_lens, int chain_n,
                                const struct npdf_rsa_privkey* key,
                                const char* signing_time_utc,
                                npdf_tsa_cb tsa, void* tsa_user) {
  nc_rsa_privkey nc_key;
  nc_key.n = key->n;
  nc_key.e = key->e;
  nc_key.d = key->d;
  nc_key.modulus_bytes = key->modulus_bytes;
  return nc_cms_build_signed_data((nc_buf*)out, content, content_len, signer_cert,
      signer_cert_len, chain, chain_lens, chain_n, &nc_key, signing_time_utc,
      (nc_tsa_cb)tsa, tsa_user);
}

int npdf_cms_verify_signed_data(struct npdf_cms_verify_info* info, const uint8_t* cms_der,
                                size_t cms_len, const uint8_t* content,
                                size_t content_len) {
  nc_cms_verify_info nc;
  int rc = nc_cms_verify_signed_data(&nc, cms_der, cms_len, content, content_len);
  if (rc > 0) {
    info->parsed = 1;
    info->signature_valid = nc.signature_valid;
    info->digest_valid = nc.digest_valid;
    strncpy(info->signer_cn, nc.signer_cn, sizeof(info->signer_cn) - 1);
    info->signer_cn[sizeof(info->signer_cn) - 1] = '\0';
    strncpy(info->digest_algorithm, nc.digest_algorithm, sizeof(info->digest_algorithm) - 1);
    info->digest_algorithm[sizeof(info->digest_algorithm) - 1] = '\0';
    strncpy(info->signing_time, nc.signing_time, sizeof(info->signing_time) - 1);
    info->signing_time[sizeof(info->signing_time) - 1] = '\0';
    info->has_timestamp = nc.has_timestamp;
    strncpy(info->timestamp_time, nc.timestamp_time, sizeof(info->timestamp_time) - 1);
    info->timestamp_time[sizeof(info->timestamp_time) - 1] = '\0';
    strncpy(info->timestamp_authority, nc.timestamp_authority, sizeof(info->timestamp_authority) - 1);
    info->timestamp_authority[sizeof(info->timestamp_authority) - 1] = '\0';
    strncpy(info->error, nc.error, sizeof(info->error) - 1);
    info->error[sizeof(info->error) - 1] = '\0';
    return 1;
  }
  return 0;
}
