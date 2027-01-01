/* SPDX-License-Identifier: Apache-2.0
 * npdf-security — Pure C11 standard security handler (ported from pdf-security.cc)
 *
 * Implements the PDF Standard security handler: /Encrypt dictionary parsing,
 * file encryption key derivation (Algorithms 2, 2.A, 2.B of ISO 32000),
 * password authentication, per-object key derivation and stream
 * decryption (RC4-40/128, AES-128-CBC, AES-256-CBC).
 *
 * MD5 and RC4 are provided inline (the Phase-1 npdf-crypto scaffold is not
 * wired into the core target yet); AES-CBC and SHA-2 come from ncrypto.
 */
#include "npdf-security.h"
#include "npdf-worklist.h"
#include "npdf-document-impl.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "ncrypto/nc_aes.h"
#include "ncrypto/nc_hash.h"
#include "npdf-text-util.h"

static void npdf_sha256(
    const uint8_t *_Nullable __counted_by_or_null(len) data, size_t len,
    uint8_t out[NC_SHA256_LEN]) {
  nc_sha256(data, len, out);
}
static void npdf_sha384(
    const uint8_t *_Nullable __counted_by_or_null(len) data, size_t len,
    uint8_t out[NC_SHA384_LEN]) {
  nc_sha384(data, len, out);
}
static void npdf_sha512(
    const uint8_t *_Nullable __counted_by_or_null(len) data, size_t len,
    uint8_t out[NC_SHA512_LEN]) {
  nc_sha512(data, len, out);
}
static int npdf_aes_cbc_encrypt(
    const uint8_t *_Nullable __counted_by_or_null(keylen) key, size_t keylen,
    const uint8_t iv[16],
    const uint8_t *_Nullable __counted_by_or_null(inlen) in, size_t inlen,
    uint8_t *__counted_by(inlen) out) {
  return nc_aes_cbc_encrypt(key, keylen, iv, in, inlen, out);
}
static int npdf_aes_cbc_decrypt(
    const uint8_t *_Nullable __counted_by_or_null(keylen) key, size_t keylen,
    const uint8_t iv[16],
    const uint8_t *_Nullable __counted_by_or_null(inlen) in, size_t inlen,
    uint8_t *__counted_by(inlen) out) {
  return nc_aes_cbc_decrypt(key, keylen, iv, in, inlen, out);
}

#include "npdf-document.h"
#include "npdf-object.h"
#include "npdf-safemath.h"

/* ---------------------------------------------------------------- */
/* MD5 (RFC 1321)                                                    */
/* ---------------------------------------------------------------- */

typedef struct {
  uint32_t state[4];
  uint64_t count;
  uint8_t buffer[64];
} npdf_sec_md5;

static uint32_t npdf_md5_rotl(uint32_t x, int n) {
  return ((x) << (n)) | ((x) >> (32 - (n)));
}

#define MD5_F(x, y, z) (((x) & (y)) | (~(x) & (z)))
#define MD5_G(x, y, z) (((x) & (z)) | ((y) & ~(z)))
#define MD5_H(x, y, z) ((x) ^ (y) ^ (z))
#define MD5_I(x, y, z) ((y) ^ ((x) | ~(z)))

#define MD5_STEP(fn, a, b, c, d, xk, s, ac) \
  do { \
    (a) += fn((b), (c), (d)) + (xk) + (uint32_t)(ac); \
    (a) = npdf_md5_rotl((a), (s)); \
    (a) += (b); \
  } while (0)

static void npdf_md5_transform(uint32_t state[4], const uint8_t block[64]) {
  uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
  uint32_t x[16];
  for (int i = 0; i < 16; i++) {
    x[i] = (uint32_t)block[i * 4] | ((uint32_t)block[i * 4 + 1] << 8) |
           ((uint32_t)block[i * 4 + 2] << 16) |
           ((uint32_t)block[i * 4 + 3] << 24);
  }

  /* Round 1 */
  MD5_STEP(MD5_F, a, b, c, d, x[0], 7, 0xd76aa478);
  MD5_STEP(MD5_F, d, a, b, c, x[1], 12, 0xe8c7b756);
  MD5_STEP(MD5_F, c, d, a, b, x[2], 17, 0x242070db);
  MD5_STEP(MD5_F, b, c, d, a, x[3], 22, 0xc1bdceee);
  MD5_STEP(MD5_F, a, b, c, d, x[4], 7, 0xf57c0faf);
  MD5_STEP(MD5_F, d, a, b, c, x[5], 12, 0x4787c62a);
  MD5_STEP(MD5_F, c, d, a, b, x[6], 17, 0xa8304613);
  MD5_STEP(MD5_F, b, c, d, a, x[7], 22, 0xfd469501);
  MD5_STEP(MD5_F, a, b, c, d, x[8], 7, 0x698098d8);
  MD5_STEP(MD5_F, d, a, b, c, x[9], 12, 0x8b44f7af);
  MD5_STEP(MD5_F, c, d, a, b, x[10], 17, 0xffff5bb1);
  MD5_STEP(MD5_F, b, c, d, a, x[11], 22, 0x895cd7be);
  MD5_STEP(MD5_F, a, b, c, d, x[12], 7, 0x6b901122);
  MD5_STEP(MD5_F, d, a, b, c, x[13], 12, 0xfd987193);
  MD5_STEP(MD5_F, c, d, a, b, x[14], 17, 0xa679438e);
  MD5_STEP(MD5_F, b, c, d, a, x[15], 22, 0x49b40821);

  /* Round 2 */
  MD5_STEP(MD5_G, a, b, c, d, x[1], 5, 0xf61e2562);
  MD5_STEP(MD5_G, d, a, b, c, x[6], 9, 0xc040b340);
  MD5_STEP(MD5_G, c, d, a, b, x[11], 14, 0x265e5a51);
  MD5_STEP(MD5_G, b, c, d, a, x[0], 20, 0xe9b6c7aa);
  MD5_STEP(MD5_G, a, b, c, d, x[5], 5, 0xd62f105d);
  MD5_STEP(MD5_G, d, a, b, c, x[10], 9, 0x02441453);
  MD5_STEP(MD5_G, c, d, a, b, x[15], 14, 0xd8a1e681);
  MD5_STEP(MD5_G, b, c, d, a, x[4], 20, 0xe7d3fbc8);
  MD5_STEP(MD5_G, a, b, c, d, x[9], 5, 0x21e1cde6);
  MD5_STEP(MD5_G, d, a, b, c, x[14], 9, 0xc33707d6);
  MD5_STEP(MD5_G, c, d, a, b, x[3], 14, 0xf4d50d87);
  MD5_STEP(MD5_G, b, c, d, a, x[8], 20, 0x455a14ed);
  MD5_STEP(MD5_G, a, b, c, d, x[13], 5, 0xa9e3e905);
  MD5_STEP(MD5_G, d, a, b, c, x[2], 9, 0xfcefa3f8);
  MD5_STEP(MD5_G, c, d, a, b, x[7], 14, 0x676f02d9);
  MD5_STEP(MD5_G, b, c, d, a, x[12], 20, 0x8d2a4c8a);

  /* Round 3 */
  MD5_STEP(MD5_H, a, b, c, d, x[5], 4, 0xfffa3942);
  MD5_STEP(MD5_H, d, a, b, c, x[8], 11, 0x8771f681);
  MD5_STEP(MD5_H, c, d, a, b, x[11], 16, 0x6d9d6122);
  MD5_STEP(MD5_H, b, c, d, a, x[14], 23, 0xfde5380c);
  MD5_STEP(MD5_H, a, b, c, d, x[1], 4, 0xa4beea44);
  MD5_STEP(MD5_H, d, a, b, c, x[4], 11, 0x4bdecfa9);
  MD5_STEP(MD5_H, c, d, a, b, x[7], 16, 0xf6bb4b60);
  MD5_STEP(MD5_H, b, c, d, a, x[10], 23, 0xbebfbc70);
  MD5_STEP(MD5_H, a, b, c, d, x[13], 4, 0x289b7ec6);
  MD5_STEP(MD5_H, d, a, b, c, x[0], 11, 0xeaa127fa);
  MD5_STEP(MD5_H, c, d, a, b, x[3], 16, 0xd4ef3085);
  MD5_STEP(MD5_H, b, c, d, a, x[6], 23, 0x04881d05);
  MD5_STEP(MD5_H, a, b, c, d, x[9], 4, 0xd9d4d039);
  MD5_STEP(MD5_H, d, a, b, c, x[12], 11, 0xe6db99e5);
  MD5_STEP(MD5_H, c, d, a, b, x[15], 16, 0x1fa27cf8);
  MD5_STEP(MD5_H, b, c, d, a, x[2], 23, 0xc4ac5665);

  /* Round 4 */
  MD5_STEP(MD5_I, a, b, c, d, x[0], 6, 0xf4292244);
  MD5_STEP(MD5_I, d, a, b, c, x[7], 10, 0x432aff97);
  MD5_STEP(MD5_I, c, d, a, b, x[14], 15, 0xab9423a7);
  MD5_STEP(MD5_I, b, c, d, a, x[5], 21, 0xfc93a039);
  MD5_STEP(MD5_I, a, b, c, d, x[12], 6, 0x655b59c3);
  MD5_STEP(MD5_I, d, a, b, c, x[3], 10, 0x8f0ccc92);
  MD5_STEP(MD5_I, c, d, a, b, x[10], 15, 0xffeff47d);
  MD5_STEP(MD5_I, b, c, d, a, x[1], 21, 0x85845dd1);
  MD5_STEP(MD5_I, a, b, c, d, x[8], 6, 0x6fa87e4f);
  MD5_STEP(MD5_I, d, a, b, c, x[15], 10, 0xfe2ce6e0);
  MD5_STEP(MD5_I, c, d, a, b, x[6], 15, 0xa3014314);
  MD5_STEP(MD5_I, b, c, d, a, x[13], 21, 0x4e0811a1);
  MD5_STEP(MD5_I, a, b, c, d, x[4], 6, 0xf7537e82);
  MD5_STEP(MD5_I, d, a, b, c, x[11], 10, 0xbd3af235);
  MD5_STEP(MD5_I, c, d, a, b, x[2], 15, 0x2ad7d2bb);
  MD5_STEP(MD5_I, b, c, d, a, x[9], 21, 0xeb86d391);

#undef MD5_F
#undef MD5_G
#undef MD5_H
#undef MD5_I
#undef MD5_STEP

  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
}

static void npdf_md5_init(npdf_sec_md5 *ctx) {
  ctx->state[0] = 0x67452301;
  ctx->state[1] = 0xefcdab89;
  ctx->state[2] = 0x98badcfe;
  ctx->state[3] = 0x10325476;
  ctx->count = 0;
  npdf_memset_bytes(ctx->buffer, 0, sizeof(ctx->buffer));
}

static void npdf_md5_update(npdf_sec_md5 *ctx, const uint8_t *__counted_by(len) data, size_t len) {
  size_t rem = ctx->count & 63;
  size_t to_fill = 64 - rem;
  if (to_fill <= len) {
    npdf_memcpy_bytes(ctx->buffer + rem, data, to_fill);
    npdf_md5_transform(ctx->state, ctx->buffer);
    ctx->count += to_fill;
    data += to_fill;
    len -= to_fill;
    rem = 0;
  }
  while (len >= 64) {
    npdf_md5_transform(ctx->state, data);
    ctx->count += 64;
    data += 64;
    len -= 64;
  }
  if (len > 0) {
    npdf_memcpy_bytes(ctx->buffer + rem, data, len);
    ctx->count += len;
  }
}

static void npdf_md5_final(npdf_sec_md5 *ctx, uint8_t out[16]) {
  size_t rem = ctx->count & 63;
  ctx->buffer[rem] = 0x80;
  rem++;
  uint64_t bits = ctx->count * 8;
  if (rem <= 56) {
    npdf_memset_bytes(ctx->buffer + rem, 0, 56 - rem);
  } else {
    npdf_memset_bytes(ctx->buffer + rem, 0, 64 - rem);
    npdf_md5_transform(ctx->state, ctx->buffer);
    npdf_memset_bytes(ctx->buffer, 0, 56);
  }
  npdf_memcpy_bytes(ctx->buffer + 56, &bits, 8);
  npdf_md5_transform(ctx->state, ctx->buffer);
  for (int i = 0; i < 4; i++) {
    uint32_t s = ctx->state[i];
    out[i * 4] = (uint8_t)(s);
    out[i * 4 + 1] = (uint8_t)(s >> 8);
    out[i * 4 + 2] = (uint8_t)(s >> 16);
    out[i * 4 + 3] = (uint8_t)(s >> 24);
  }
}

static void npdf_md5_hash(const uint8_t *__counted_by(len) data, size_t len, uint8_t out[16]) {
  npdf_sec_md5 ctx;
  npdf_md5_init(&ctx);
  npdf_md5_update(&ctx, data, len);
  npdf_md5_final(&ctx, out);
}

/* ---------------------------------------------------------------- */
/* RC4                                                                 */
/* ---------------------------------------------------------------- */

typedef struct {
  uint8_t s[256];
  uint8_t i, j;
} npdf_sec_rc4;

static void npdf_rc4_init(npdf_sec_rc4 *ctx, const uint8_t *__counted_by(keylen) key, size_t keylen) {
  for (int i = 0; i < 256; i++) ctx->s[i] = (uint8_t)i;
  int j = 0;
  for (int i = 0; i < 256; i++) {
    j = (j + ctx->s[i] + (keylen ? key[i % keylen] : 0)) & 255;
    uint8_t tmp = ctx->s[i];
    ctx->s[i] = ctx->s[j];
    ctx->s[j] = tmp;
  }
  ctx->i = 0;
  ctx->j = 0;
}

static void npdf_rc4_crypt(npdf_sec_rc4 *ctx, uint8_t *__counted_by(len) data, size_t len) {
  for (size_t i = 0; i < len; i++) {
    ctx->i = (uint8_t)(ctx->i + 1);
    ctx->j = (uint8_t)(ctx->j + ctx->s[ctx->i]);
    uint8_t tmp = ctx->s[ctx->i];
    ctx->s[ctx->i] = ctx->s[ctx->j];
    ctx->s[ctx->j] = tmp;
    int t = (ctx->s[ctx->i] + ctx->s[ctx->j]) & 255;
    data[i] ^= ctx->s[t];
  }
}

/* ---------------------------------------------------------------- */
/* Standard security handler                                         */
/* ---------------------------------------------------------------- */

static const uint8_t PDF_PADDING[32] = {
    0x28, 0xBF, 0x4E, 0x5E, 0x4E, 0x75, 0x8A, 0x41,
    0x64, 0x00, 0x4E, 0x56, 0xFF, 0xFA, 0x01, 0x08,
    0x2E, 0x2E, 0x00, 0xB6, 0xD0, 0x68, 0x3E, 0x80,
    0x2F, 0x0C, 0xA9, 0xFE, 0x64, 0x53, 0x69, 0x7A};

/* Pad a password to 32 bytes with PDF_PADDING. */
static void npdf_memcpy_str(void *__sized_by(n) dst,
                            const uint8_t *_Nullable __bidi_indexable src,
                            size_t n) {
  if (!src || n == 0) return;
  memcpy(dst, src, n);
}

static const npdf_dict_entry *__bidi_indexable npdf_dict_entries_bidi(
    const npdf_value *v) {
  const npdf_dict_entry *_Nullable __bidi_indexable e = npdf_value_dict_entries(v);
  if (!e) abort();
  return e;
}

/* Copy the first n bytes of a terminated string (n <= strlen(src)). */
static void npdf_copy_nt(void *__sized_by(n) dst, const char *__null_terminated src,
                         size_t n) {
  if (n == 0) return; /* empty password: nothing to copy (no 0-length view) */
  const char *__bidi_indexable s = __null_terminated_to_indexable(src);
  npdf_memcpy_bytes(dst, s, n);
}

/* The bytes up to revision 4 take for a password: PDFDocEncoding, or the UTF-8
 * ones as they are. Returns 0 if a character is not in PDFDocEncoding. */
static int pad_password(const char *__null_terminated password, int as_is, uint8_t out[32]) {
  uint8_t s[128] = {0}; /* enough for the 32 characters that count */
  size_t size = strlen(password), len = 0;
  if (size > sizeof(s)) size = sizeof(s);
  npdf_copy_nt(s, password, size);
  for (size_t pos = 0; pos < size && len < 32;) {
    int c = 0;
    if (as_is)
      c = s[pos++];
    else
      c = npdf_pdfdoc_byte(npdf_utf8_next(s, size, &pos));
    if (c < 0) return 0;
    out[len++] = (uint8_t)c;
  }
  for (size_t i = len; i < 32; ++i) out[i] = PDF_PADDING[i - len];
  return 1;
}

/* Algorithm 6/7: compute the user key for a given password. */
static void compute_user_key(const uint8_t padded[32],
                             const uint8_t *__counted_by(32) owner_key,
                             uint32_t permissions,
                             const uint8_t *__counted_by(file_id_len) file_id,
                             size_t file_id_len, int key_bits, int revision,
                             int encrypt_metadata, uint8_t out_user_key[32]) {
  /* hash_data = padded password + owner key + P (LE) [+ file id + 0xFFFFFFFF
   * for R>=4]. */
  uint8_t hash_data[32 + 48 + 4 + 64 + 4];
  size_t hlen = 0;
  for (size_t _i = 0; _i < 32; ++_i) hash_data[hlen + _i] = padded[_i];
  hlen += 32;
  npdf_memcpy_bytes(hash_data + hlen, owner_key, 32);
  hlen += 32;
  hash_data[hlen++] = (uint8_t)(permissions & 0xFF);
  hash_data[hlen++] = (uint8_t)((permissions >> 8) & 0xFF);
  hash_data[hlen++] = (uint8_t)((permissions >> 16) & 0xFF);
  hash_data[hlen++] = (uint8_t)((permissions >> 24) & 0xFF);
  if (file_id_len > 0 && file_id_len <= 64) {
    npdf_memcpy_bytes(hash_data + hlen, file_id, file_id_len);
    hlen += file_id_len;
  }
  if (revision >= 4 && !encrypt_metadata) {
    uint32_t metadata_val = 0xFFFFFFFF;
    hash_data[hlen++] = (uint8_t)(metadata_val & 0xFF);
    hash_data[hlen++] = (uint8_t)((metadata_val >> 8) & 0xFF);
    hash_data[hlen++] = (uint8_t)((metadata_val >> 16) & 0xFF);
    hash_data[hlen++] = (uint8_t)((metadata_val >> 24) & 0xFF);
  }

  uint8_t digest[16];
  npdf_md5_hash(hash_data, hlen, digest);

  int key_len_bytes = key_bits / 8;
  if (key_len_bytes > 16) key_len_bytes = 16;
  if (revision >= 3) {
    for (int i = 0; i < 50; i++) {
      npdf_md5_hash(digest, (size_t)key_len_bytes, digest);
    }
  }

  if (revision == 2) {
    npdf_memcpy_bytes(out_user_key, PDF_PADDING, 32);
    npdf_sec_rc4 rc4;
    npdf_rc4_init(&rc4, digest, (size_t)key_len_bytes);
    npdf_rc4_crypt(&rc4, out_user_key, 32);
  } else {
    uint8_t hash_input[32 + 64];
    npdf_memcpy_bytes(hash_input, PDF_PADDING, 32);
    size_t h2len = 32;
    if (file_id_len > 0 && file_id_len <= 64) {
      npdf_memcpy_bytes(hash_input + h2len, file_id, file_id_len);
      h2len += file_id_len;
    }
    uint8_t hash[16];
    npdf_md5_hash(hash_input, h2len, hash);

    npdf_memset_bytes(out_user_key, 0, 32);
    npdf_memcpy_bytes(out_user_key, hash, 16);
    npdf_sec_rc4 rc4;
    npdf_rc4_init(&rc4, digest, (size_t)key_len_bytes);
    npdf_rc4_crypt(&rc4, out_user_key, 16);
    for (int i = 1; i <= 19; i++) {
      uint8_t iter_key[16];
      for (int j = 0; j < key_len_bytes; j++) {
        iter_key[j] = (uint8_t)(digest[j] ^ i);
      }
      npdf_rc4_init(&rc4, iter_key, (size_t)key_len_bytes);
      npdf_rc4_crypt(&rc4, out_user_key, 16);
    }
  }
}

static int verify_user_password(const npdf_security *sec, const uint8_t padded[32]) {
  uint8_t computed[32];
  compute_user_key(padded, sec->dict.o, sec->dict.permissions, sec->file_id,
                   sec->file_id_len, sec->dict.key_bits, sec->dict.revision,
                   sec->dict.encrypt_metadata, computed);
  if (sec->dict.u_len < 16) {
    return 0;
  }
  if (sec->dict.revision == 2) {
    return sec->dict.u_len >= 32 && npdf_memcmp_bytes(computed, sec->dict.u, 32) == 0;
  }
  return npdf_memcmp_bytes(computed, sec->dict.u, 16) == 0;
}

/* Algorithm 2: file encryption key from the user password. */
static void compute_encryption_key(npdf_security *sec, const uint8_t padded[32]) {
  uint8_t hash_data[32 + 48 + 4 + 64 + 4];
  size_t hlen = 0;
  for (size_t _i = 0; _i < 32; ++_i) hash_data[hlen + _i] = padded[_i];
  hlen += 32;
  size_t o_len = sec->dict.o_len > 32 ? 32 : sec->dict.o_len;
  npdf_memcpy_bytes(hash_data + hlen, sec->dict.o, o_len);
  hlen += o_len;
  hash_data[hlen++] = (uint8_t)(sec->dict.permissions & 0xFF);
  hash_data[hlen++] = (uint8_t)((sec->dict.permissions >> 8) & 0xFF);
  hash_data[hlen++] = (uint8_t)((sec->dict.permissions >> 16) & 0xFF);
  hash_data[hlen++] = (uint8_t)((sec->dict.permissions >> 24) & 0xFF);
  if (sec->file_id_len > 0 && sec->file_id_len <= 64) {
    npdf_memcpy_bytes(hash_data + hlen, sec->file_id, sec->file_id_len);
    hlen += sec->file_id_len;
  }
  if (sec->dict.revision >= 4 && !sec->dict.encrypt_metadata) {
    hash_data[hlen++] = 0xFF;
    hash_data[hlen++] = 0xFF;
    hash_data[hlen++] = 0xFF;
    hash_data[hlen++] = 0xFF;
  }

  uint8_t digest[16];
  npdf_md5_hash(hash_data, hlen, digest);

  int key_len_bytes = sec->dict.key_bits / 8;
  if (key_len_bytes > 16) key_len_bytes = 16;
  if (key_len_bytes <= 0) key_len_bytes = 5; /* V=1 default 40-bit */
  if (sec->dict.revision >= 3) {
    for (int i = 0; i < 50; i++) {
      npdf_md5_hash(digest, (size_t)key_len_bytes, digest);
    }
  }

  npdf_memcpy_bytes(sec->file_key, digest, (size_t)key_len_bytes);
  sec->file_key_len = (size_t)key_len_bytes;
}

/* Algorithm 7: the padded user password, which the owner password `padded`
 * encrypts in /O. */
static void user_from_owner(const npdf_security *sec, const uint8_t padded[32],
                            uint8_t out[32]) {
  uint8_t digest[16], key[16];
  size_t n = (size_t)(sec->dict.key_bits / 8);
  if (n > 16) n = 16;
  npdf_md5_hash(padded, 32, digest);
  if (sec->dict.revision >= 3)
    for (int i = 0; i < 50; ++i) npdf_md5_hash(digest, 16, digest);
  npdf_memcpy_bytes(out, sec->dict.o, 32);
  for (int round = sec->dict.revision >= 3 ? 19 : 0; round >= 0; --round) {
    npdf_sec_rc4 rc4;
    for (size_t k = 0; k < n; ++k) key[k] = (uint8_t)(digest[k] ^ round);
    npdf_rc4_init(&rc4, key, n);
    npdf_rc4_crypt(&rc4, out, 32);
  }
}

/* Up to revision 4: check a password and find the file key. */
static int authenticate_v4(npdf_security *sec, const uint8_t padded[32]) {
  uint8_t user[32];
  sec->owner = 0;
  if (sec->dict.o_len >= 32) {
    user_from_owner(sec, padded, user);
    sec->owner = verify_user_password(sec, user);
  }
  if (!sec->owner) {
    npdf_memcpy_bytes(user, padded, 32);
    if (!verify_user_password(sec, user)) return 0;
  }
  compute_encryption_key(sec, user);
  return 1;
}

static int authenticate_v5(npdf_security *sec, const char *__null_terminated password,
                           int owner);

static int authenticate(npdf_security *sec, const char *__null_terminated password) {
  if (sec->dict.version >= 5) {
    /* The hashes are slow by design: begin with the likely one. */
    sec->owner = 0;
    if (!password[0] && authenticate_v5(sec, password, 0)) return 1;
    sec->owner = authenticate_v5(sec, password, 1);
    if (!password[0]) return sec->owner;
    return sec->owner || authenticate_v5(sec, password, 0);
  }
  uint8_t padded[32];
  for (int as_is = 0; as_is < 2; ++as_is)
    if (pad_password(password, as_is, padded) && authenticate_v4(sec, padded)) return 1;
  return 0;
}

/* Hash used for validation and key derivation: Algorithm 2.B of ISO 32000-2
 * for R=6; the earlier R=5 stops after the first SHA-256. Returns 0 when out of
 * memory. */
static int compute_hash_v5(int revision, const char *password,
                           const uint8_t *salt,
                            size_t salt_len, const uint8_t *u_data,
                            size_t u_data_len, uint8_t out[32]) {
  size_t pwd_len = password ? strlen(password) : 0;
  if (pwd_len > 127) pwd_len = 127;

  size_t input_len;
  if (!npdf_size_add(pwd_len, salt_len, &input_len) ||
      !npdf_size_add(input_len, u_data_len, &input_len)) {
    return 0;
  }
  uint8_t *input = (uint8_t *)malloc(input_len > 0 ? input_len : 1);
  uint8_t K[64];
  size_t K_len = 32;
  if (!input) {
    return 0;
  }
  size_t pos = 0;
  npdf_copy_nt(input + pos, password, pwd_len);
  pos += pwd_len;
  if (salt && salt_len > 0) {
    npdf_memcpy_bytes(input + pos, salt, salt_len);
    pos += salt_len;
  }
  if (u_data && u_data_len > 0) {
    npdf_memcpy_bytes(input + pos, u_data, u_data_len);
    pos += u_data_len;
  }
  npdf_sha256(input, pos, K);
  if (revision < 6) {
    npdf_memcpy_bytes(out, K, 32);
    free(input);
    return 1;
  }

  int round = 0;
  for (;;) {
    size_t k1_single_len;
    if (!npdf_size_add(pwd_len, K_len, &k1_single_len) ||
        !npdf_size_add(k1_single_len, u_data_len, &k1_single_len)) {
      free(input);
      return 0;
    }
    size_t k1_bytes;
    if (!npdf_size_mul(k1_single_len, 64, &k1_bytes)) {
      free(input);
      return 0;
    }
    uint8_t *k1 = (uint8_t *)malloc(k1_bytes);
    if (!k1) {
      free(input);
      return 0;
    }
    for (int i = 0; i < 64; i++) {
      size_t base = (size_t)i * k1_single_len;
      npdf_copy_nt(k1 + base, password, pwd_len);
      npdf_memcpy_bytes(k1 + base + pwd_len, K, K_len);
      if (u_data && u_data_len > 0) {
        npdf_memcpy_bytes(k1 + base + pwd_len + K_len, u_data, u_data_len);
      }
    }
    /* E = AES-128-CBC-encrypt(key=K[0:16], iv=K[16:32], data=K1) */
    uint8_t *E = (uint8_t *)malloc(k1_bytes);
    if (!E) {
      free(k1);
      free(input);
      return 0;
    }
    npdf_aes_cbc_encrypt(K, 16, K + 16, k1, k1_bytes, E);

    unsigned int sum = 0;
    for (int i = 0; i < 16; i++) {
      sum += E[i];
    }
    int mod = (int)(sum % 3);

    if (mod == 0) {
      npdf_sha256(E, k1_bytes, K);
      K_len = 32;
    } else if (mod == 1) {
      npdf_sha384(E, k1_bytes, K);
      K_len = 48;
    } else {
      npdf_sha512(E, k1_bytes, K);
      K_len = 64;
    }

    uint8_t e_back = E[k1_bytes - 1];
    free(E);
    free(k1);

    round++;
    if (round >= 64 && (unsigned)e_back <= (unsigned)(round - 32)) {
      break;
    }
  }

  npdf_memcpy_bytes(out, K, 32);
  free(input);
  return 1;
}

/* Algorithm 2.A (R>=5): check the password as the user or owner password and
 * recover the file key. U and O hold a 32-byte hash, an 8-byte validation salt
 * and an 8-byte key salt; the owner hashes also cover U. */
static int authenticate_v5(npdf_security *sec, const char *password, int owner) {
  const npdf_encrypt_dict *d = &sec->dict;
  if (d->u_len < 48) return 0;
  if (owner ? d->o_len < 48 || d->oe_len < 32 : d->ue_len < 32) return 0;
  const uint8_t *__bidi_indexable entry = owner ? d->o : d->u;
  const uint8_t *__bidi_indexable wrapped = owner ? d->oe : d->ue;
  const uint8_t *u = owner ? d->u : NULL;
  size_t u_len = owner ? 48 : 0;
  uint8_t hash[32];
  if (!compute_hash_v5(d->revision, password, entry + 32, 8, u, u_len, hash) ||
      npdf_memcmp_bytes(hash, entry, 32) != 0)
    return 0;
  if (!compute_hash_v5(d->revision, password, entry + 40, 8, u, u_len, hash))
    return 0;
  uint8_t zero_iv[16] = {0};
  uint8_t key[32];
  if (npdf_aes_cbc_decrypt(hash, 32, zero_iv, wrapped, 32, key) != 0) return 0;
  npdf_memcpy_bytes(sec->file_key, key, 32);
  sec->file_key_len = 32;
  return 1;
}

/* Algorithms 8 and 9: an /O or /U entry, and the file key wrapped with the password. */
static int make_entry(npdf_security *sec, const char *__null_terminated password, int owner,
                      const uint8_t salts[16]) {
  npdf_encrypt_dict *d = &sec->dict;
  uint8_t *__bidi_indexable entry = owner ? d->o : d->u;
  uint8_t *__bidi_indexable wrapped = owner ? d->oe : d->ue;
  const uint8_t *u = owner ? d->u : NULL;
  const size_t u_len = owner ? 48 : 0;
  uint8_t hash[32], key[32];
  const uint8_t zero_iv[16] = {0};
  if (!compute_hash_v5(6, password, salts, 8, u, u_len, hash) ||
      !compute_hash_v5(6, password, salts + 8, 8, u, u_len, key))
    return 0;
  npdf_memcpy_bytes(entry, hash, 32);
  npdf_memcpy_bytes(entry + 32, salts, 16);
  return npdf_aes_cbc_encrypt(key, 32, zero_iv, sec->file_key, 32, wrapped) == 0;
}

/* Bytes that nobody can guess who does not know the random ones. */
static void derive(const uint8_t random[32], uint8_t what, uint8_t out[32]) {
  uint8_t seed[33];
  npdf_memcpy_bytes(seed, random, 32);
  seed[32] = what;
  npdf_sha256(seed, sizeof(seed), out);
}

int npdf_security_create(npdf_security *sec, const npdf_new_passwords *p) {
  npdf_memset_bytes(sec, 0, sizeof(*sec));
  const char *__null_terminated user = "";
  const char *__null_terminated owner = "";
  __unsafe {
    if (p->user_password) user = p->user_password;
    if (p->owner_password) owner = p->owner_password;
  }
  if (!owner[0]) owner = user;
  uint8_t any = 0;
  for (int i = 0; i < 32; ++i) any |= p->random[i];
  if (!owner[0] || !any) return 0;
  npdf_encrypt_dict *d = &sec->dict;
  d->version = 5;
  d->revision = 6;
  d->key_bits = 256;
  d->permissions = p->permissions | 0xFFFFF0C0u; /* reserved bits, which are 1 */
  d->permissions &= ~3u;
  d->encrypt_metadata = 1;
  d->o_len = d->u_len = 48;
  d->oe_len = d->ue_len = 32;
  d->perms_len = 16;
  snprintf(d->stm_f, sizeof(d->stm_f), "StdCF");
  snprintf(d->str_f, sizeof(d->str_f), "StdCF");
  snprintf(d->cf[0].name, sizeof(d->cf[0].name), "StdCF");
  snprintf(d->cf[0].cfm, sizeof(d->cf[0].cfm), "AESV3");
  d->cf[0].length = 32;
  d->cf_count = 1;
  sec->algorithm = NPDF_ENC_AES_256;
  sec->authenticated = sec->owner = 1;
  derive(p->random, 0, sec->file_key);
  sec->file_key_len = 32;
  uint8_t salts[32], rest[32], id[32];
  derive(p->random, 3, id);
  npdf_memcpy_bytes(sec->file_id, id, 16);
  sec->file_id_len = 16;
  derive(p->random, 1, salts);
  derive(p->random, 2, rest);
  if (!make_entry(sec, user, 0, salts) || !make_entry(sec, owner, 1, salts + 16)) return 0;
  /* Algorithm 10: the permissions, so that a change of /P can be noticed. One block in CBC
   * mode without a vector is the same as in ECB mode. */
  uint8_t block[16] = {0};
  const uint8_t zero_iv[16] = {0};
  for (int i = 0; i < 4; ++i) block[i] = (uint8_t)(d->permissions >> (8 * i));
  for (int i = 4; i < 8; ++i) block[i] = 0xFF;
  block[8] = 'T';
  block[9] = 'a';
  block[10] = 'd';
  block[11] = 'b';
  npdf_memcpy_bytes(block + 12, rest, 4);
  return npdf_aes_cbc_encrypt(sec->file_key, 32, zero_iv, block, 16, d->perms) == 0;
}

static void put_hex(npdf_buffer *b, const char *__null_terminated _Noescape key,
                    const uint8_t *__counted_by(n) data, size_t n) {
  npdf_buffer_puts(b, key);
  npdf_buffer_puts(b, "<");
  for (size_t i = 0; i < n; ++i) {
    char hex[3];
    snprintf(hex, sizeof(hex), "%02X", data[i]);
    npdf_buffer_puts(b, hex);
  }
  npdf_buffer_puts(b, ">");
}

int npdf_security_put_dict(const npdf_security *sec, npdf_buffer *b) {
  const npdf_encrypt_dict *d = &sec->dict;
  char p[16];
  snprintf(p, sizeof(p), "%d", (int)(int32_t)d->permissions);
  npdf_buffer_puts(b, "<</Filter/Standard/V 5/R 6/Length 256/P ");
  npdf_buffer_puts(b, p);
  put_hex(b, "/O", d->o, 48);
  put_hex(b, "/U", d->u, 48);
  put_hex(b, "/OE", d->oe, 32);
  put_hex(b, "/UE", d->ue, 32);
  put_hex(b, "/Perms", d->perms, 16);
  npdf_buffer_puts(b, "/CF<</StdCF<</Type/CryptFilter/CFM/AESV3/AuthEvent/DocOpen/Length 32>>>>"
                      "/StmF/StdCF/StrF/StdCF>>");
  return !b->failed;
}

/* ---------------------------------------------------------------- */
/* /Encrypt dictionary parsing                                        */
/* ---------------------------------------------------------------- */

static void copy_string_field(const npdf_value *dict, const char *key,
                              uint8_t *__counted_by(out_cap) out, size_t out_cap, size_t *out_len) {
  *out_len = 0;
  const npdf_value *v = npdf_value_dict_get_const(dict, key);
  if (v && v->kind == NPDF_VALUE_STRING) {
    size_t n = npdf_value_string_size(v);
    if (n > out_cap) n = out_cap;
    npdf_memcpy_str(out, npdf_bytes_view(npdf_value_string_data(v), n), n);
    *out_len = n;
  }
}

static void parse_encrypt_dict(npdf_security *sec, const npdf_value *encrypt_dict) {
  npdf_encrypt_dict *d = &sec->dict;
  npdf_memset_bytes(d, 0, sizeof(*d));
  d->encrypt_metadata = 1;
  d->key_bits = 40;
  d->stm_f[0] = '\0';
  d->str_f[0] = '\0';

  const npdf_value *v;
  v = npdf_value_dict_get_const(encrypt_dict, "V");
  if (v && v->kind == NPDF_VALUE_NUMBER) d->version = (int)npdf_value_as_integer(v);
  v = npdf_value_dict_get_const(encrypt_dict, "R");
  if (v && v->kind == NPDF_VALUE_NUMBER) d->revision = (int)npdf_value_as_integer(v);
  v = npdf_value_dict_get_const(encrypt_dict, "Length");
  if (v && v->kind == NPDF_VALUE_NUMBER) d->key_bits = (int)npdf_value_as_integer(v);
  v = npdf_value_dict_get_const(encrypt_dict, "P");
  if (v && v->kind == NPDF_VALUE_NUMBER) d->permissions = (uint32_t)(int32_t)npdf_value_as_integer(v);
  v = npdf_value_dict_get_const(encrypt_dict, "EncryptMetadata");
  if (v && v->kind == NPDF_VALUE_BOOL) d->encrypt_metadata = v->boolean;

  copy_string_field(encrypt_dict, "O", d->o, sizeof(d->o), &d->o_len);
  copy_string_field(encrypt_dict, "U", d->u, sizeof(d->u), &d->u_len);
  copy_string_field(encrypt_dict, "OE", d->oe, sizeof(d->oe), &d->oe_len);
  copy_string_field(encrypt_dict, "UE", d->ue, sizeof(d->ue), &d->ue_len);
  copy_string_field(encrypt_dict, "Perms", d->perms, sizeof(d->perms), &d->perms_len);

  if (d->version >= 4) {
    const npdf_value *stmf = npdf_value_dict_get_const(encrypt_dict, "StmF");
    if (stmf && stmf->kind == NPDF_VALUE_NAME) {
      const char *nm = npdf_value_name(stmf);
      snprintf(d->stm_f, sizeof(d->stm_f), "%s", nm ? nm : "");
    }
    const npdf_value *strf = npdf_value_dict_get_const(encrypt_dict, "StrF");
    if (strf && strf->kind == NPDF_VALUE_NAME) {
      const char *nm = npdf_value_name(strf);
      snprintf(d->str_f, sizeof(d->str_f), "%s", nm ? nm : "");
    }
    const npdf_value *cf = npdf_value_dict_get_const(encrypt_dict, "CF");
    if (cf && cf->kind == NPDF_VALUE_DICT) {
      size_t count = npdf_value_dict_length(cf);
      const npdf_dict_entry *__bidi_indexable entries =
          npdf_dict_entries_bidi(cf);
      for (size_t i = 0; i < count && sec->dict.cf_count < NPDF_SECURITY_MAX_CF;
           ++i) {
        const npdf_value *entry = &entries[i].value;
        if (entry->kind != NPDF_VALUE_DICT) continue;
        npdf_crypt_filter *cf_out = &sec->dict.cf[sec->dict.cf_count];
        const char *__null_terminated key = "";
        key = entries[i].key ? entries[i].key : "";
        snprintf(cf_out->name, sizeof(cf_out->name), "%s", key);
        const npdf_value *cfm = npdf_value_dict_get_const(entry, "CFM");
        if (cfm && cfm->kind == NPDF_VALUE_NAME) {
          const char *nm = npdf_value_name(cfm);
          snprintf(cf_out->cfm, sizeof(cf_out->cfm), "%s", nm ? nm : "");
        }
        const npdf_value *len = npdf_value_dict_get_const(entry, "Length");
        if (len && len->kind == NPDF_VALUE_NUMBER) {
          cf_out->length = (int)npdf_value_as_integer(len);
        }
        sec->dict.cf_count++;
      }
    }
  }

  /* Only RC4 keys vary in length; crypt filters (V4) use 128 bits unless the
   * dictionary says otherwise. */
  if (d->version == 4 && !npdf_value_dict_get_const(encrypt_dict, "Length"))
    d->key_bits = 128;
  if (d->key_bits < 40 || d->key_bits > 256)
    d->key_bits = d->version >= 4 ? 128 : 40;
}

static npdf_enc_algorithm algorithm_for_v(const npdf_encrypt_dict *d) {
  if (d->version == 1) {
    return d->key_bits <= 40 ? NPDF_ENC_RC4_40 : NPDF_ENC_RC4_128;
  }
  if (d->version == 2) return NPDF_ENC_RC4_128;
  if (d->version == 4) return NPDF_ENC_AES_128;
  if (d->version == 5) return NPDF_ENC_AES_256;
  return NPDF_ENC_NONE;
}

int npdf_security_init(npdf_security *sec, npdf_document *doc,
                       const char *__null_terminated password) {
  npdf_memset_bytes(sec, 0, sizeof(*sec));
  sec->authenticated = 1; /* no encryption */
  sec->algorithm = NPDF_ENC_NONE;

  if (!npdf_document_has_encryption(doc)) {
    return 1;
  }

  /* File ID = trailer /ID[0]. */
  const npdf_value *trailer = npdf_document_trailer(doc);
  if (trailer) {
    const npdf_value *id = npdf_value_dict_get_const(trailer, "ID");
    if (id && id->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(id) > 0) {
      const npdf_value *id0 = npdf_value_array_get_const(id, 0);
      if (id0 && id0->kind == NPDF_VALUE_STRING) {
        size_t n = npdf_value_string_size(id0);
        if (n > NPDF_SECURITY_MAX_ID) n = NPDF_SECURITY_MAX_ID;
        npdf_memcpy_str(sec->file_id, npdf_bytes_view(npdf_value_string_data(id0), n), n);
        sec->file_id_len = n;
      }
    }
  }

  npdf_resolved_object enc_obj = {0};
  uint32_t enc_num = npdf_document_encrypt_object(doc);
  if (enc_num) {
    npdf_document_load_object(doc, enc_num, 0, &enc_obj);
  } else { /* a direct dictionary in the trailer */
    npdf_value_init(&enc_obj.value);
    const npdf_value *direct =
        trailer ? npdf_value_dict_get_const(trailer, "Encrypt") : NULL;
    enc_obj.success = direct && npdf_value_copy(&enc_obj.value, direct);
  }
  if (!enc_obj.success || enc_obj.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&enc_obj);
    sec->authenticated = 0;
    return 0;
  }

  parse_encrypt_dict(sec, &enc_obj.value);
  npdf_resolved_object_destroy(&enc_obj);

  sec->algorithm = algorithm_for_v(&sec->dict);
  if (sec->algorithm == NPDF_ENC_NONE || sec->dict.version == 0) {
    sec->authenticated = 0;
    return 0;
  }

  sec->authenticated =
      authenticate(sec, password) || (password[0] && authenticate(sec, ""));
  if (!sec->authenticated && sec->dict.version == 4 && sec->dict.key_bits != 128) {
    sec->dict.key_bits = 128; /* some files state a length that is not used */
    sec->authenticated =
        authenticate(sec, password) || (password[0] && authenticate(sec, ""));
  }
  return sec->authenticated;
}

static const npdf_crypt_filter *_Nullable find_filter(const npdf_security *sec,
                                            const char *__null_terminated name) {
  if (!name || !name[0]) {
    return NULL;
  }
  for (size_t i = 0; i < sec->dict.cf_count; ++i) {
    if (strcmp(sec->dict.cf[i].name, name) == 0) {
      return &sec->dict.cf[i];
    }
  }
  return NULL;
}

int npdf_security_filter_is_identity(const npdf_security *sec,
                                     const char *name) {
  const npdf_crypt_filter *cf = find_filter(sec, name);
  if (cf && strcmp(cf->cfm, "None") == 0) {
    return 1;
  }
  /* "Identity" filter name means no encryption. */
  if (name && strcmp(name, "Identity") == 0) {
    return 1;
  }
  return 0;
}

/* The algorithm of a named crypt filter. "" (and any filter before V4) means
 * the document's own algorithm; NPDF_ENC_NONE means not encrypted. */
static npdf_enc_algorithm filter_algorithm(const npdf_security *sec,
                                           const char *__null_terminated name) {
  if (sec->dict.version < 4 || !name[0]) return sec->algorithm;
  if (strcmp(name, "Identity") == 0) return NPDF_ENC_NONE;
  const npdf_crypt_filter *cf = find_filter(sec, name);
  if (!cf) return sec->algorithm;
  if (strcmp(cf->cfm, "None") == 0) return NPDF_ENC_NONE;
  if (strcmp(cf->cfm, "V2") == 0) return NPDF_ENC_RC4_128;
  if (strcmp(cf->cfm, "AESV2") == 0) return NPDF_ENC_AES_128;
  if (strcmp(cf->cfm, "AESV3") == 0) return NPDF_ENC_AES_256;
  return sec->algorithm;
}

/* Per-object key (Algorithm 3 / 3.1). */
static int compute_object_key(const npdf_security *sec,
                              npdf_enc_algorithm algorithm, uint32_t obj_num,
                              uint16_t gen_num, uint8_t out[32],
                              size_t *out_len) {
  if (algorithm == NPDF_ENC_AES_256) {
    npdf_memcpy_bytes(out, sec->file_key, 32);
    *out_len = 32;
    return 1;
  }
  uint8_t hash_data[32 + 3 + 2 + 4];
  size_t hlen = 0;
  npdf_memcpy_bytes(hash_data + hlen, sec->file_key, sec->file_key_len);
  hlen += sec->file_key_len;
  hash_data[hlen++] = (uint8_t)(obj_num & 0xFF);
  hash_data[hlen++] = (uint8_t)((obj_num >> 8) & 0xFF);
  hash_data[hlen++] = (uint8_t)((obj_num >> 16) & 0xFF);
  hash_data[hlen++] = (uint8_t)(gen_num & 0xFF);
  hash_data[hlen++] = (uint8_t)((gen_num >> 8) & 0xFF);
  if (algorithm == NPDF_ENC_AES_128) {
    hash_data[hlen++] = 's';
    hash_data[hlen++] = 'A';
    hash_data[hlen++] = 'l';
    hash_data[hlen++] = 'T';
  }
  uint8_t digest[16];
  npdf_md5_hash(hash_data, hlen, digest);
  int key_len = (int)(sec->file_key_len + 5);
  if (key_len > 16) key_len = 16;
  npdf_memcpy_bytes(out, digest, (size_t)key_len);
  *out_len = (size_t)key_len;
  return 1;
}

static int pkcs7_unpad_length(const uint8_t *__counted_by(len) data, size_t len) {
  if (len == 0 || len % 16 != 0) {
    return (int)len;
  }
  uint8_t pad = data[len - 1];
  if (pad == 0 || pad > 16) {
    return (int)len;
  }
  for (size_t i = len - pad; i < len; ++i) {
    if (data[i] != pad) {
      return (int)len;
    }
  }
  return (int)(len - pad);
}

/* The algorithm and key for an object. "" as `filter` uses /StmF. Returns 0 if
 * its data is not encrypted. */
static int object_cipher(const npdf_security *sec, uint32_t obj_num, uint16_t gen,
                         const char *__null_terminated filter, npdf_enc_algorithm *algorithm,
                         uint8_t key[32], size_t *key_len) {
  if (!sec->authenticated || sec->file_key_len == 0) return 0;
  char stm_f[sizeof(sec->dict.stm_f)];
  npdf_memcpy_bytes(stm_f, sec->dict.stm_f, sizeof(stm_f));
  *algorithm = filter[0] ? filter_algorithm(sec, filter) : filter_algorithm(sec, stm_f);
  /* A 256-bit key only goes with AESV3, and the other way round. */
  if ((*algorithm == NPDF_ENC_AES_256) != (sec->file_key_len == 32)) return 0;
  return *algorithm != NPDF_ENC_NONE &&
         compute_object_key(sec, *algorithm, obj_num, gen, key, key_len);
}

int npdf_security_decrypt_stream(const npdf_security *sec,
                                 const uint8_t *__counted_by(size) data,
                                 size_t size, uint32_t obj_num, uint16_t gen,
                                 const char *__null_terminated _Noescape crypt_filter_name,
                                 uint8_t *_Owned _Nullable *out,
                                 size_t *out_size) {
  { uint8_t *_Owned _Nullable _prev = _Take(*out); free(_prev); }
  *out_size = 0;

  uint8_t *_Owned _Nullable result = (uint8_t *)malloc(size > 0 ? size : 1);
  if (!result) {
    return 0;
  }
  if (size > 0) {
    npdf_memcpy_bytes(result, data, size);
  }

  npdf_enc_algorithm effective = NPDF_ENC_NONE;
  uint8_t obj_key[32];
  size_t obj_key_len = 0;
  if (!object_cipher(sec, obj_num, gen, crypt_filter_name, &effective, obj_key, &obj_key_len)) {
    *out = _Take(result);
    *out_size = size;
    return 1;
  }

  if (effective == NPDF_ENC_RC4_40 || effective == NPDF_ENC_RC4_128) {
    npdf_sec_rc4 rc4;
    npdf_rc4_init(&rc4, obj_key, obj_key_len);
    npdf_rc4_crypt(&rc4, result, size);
    *out = _Take(result);
    *out_size = size;
    return 1;
  }

  if (effective == NPDF_ENC_AES_128 || effective == NPDF_ENC_AES_256) {
    if (size < 32) {
      *out = _Take(result);
      *out_size = size;
      return 1; /* too short for IV+block; return as-is */
    }
    size_t encrypted_len = size - 16;
    if (encrypted_len % 16 != 0) {
      *out = _Take(result);
      *out_size = size;
      return 1; /* malformed; return as-is */
    }
    const uint8_t *iv = result;
    uint8_t *decrypted = (uint8_t *)malloc(encrypted_len);
    if (!decrypted) {
      { uint8_t *_Owned _Nullable _t = _Take(result); free(_t); }
      return 0;
    }
    int rc = npdf_aes_cbc_decrypt(obj_key, obj_key_len, iv, result + 16,
                                encrypted_len, decrypted);
    if (rc != 0) {
      free(decrypted);
      { uint8_t *_Owned _Nullable _t = _Take(result); free(_t); }
      return 0;
    }
    int unpadded = pkcs7_unpad_length(decrypted, encrypted_len);
    *out = decrypted;
    *out_size = (size_t)unpadded;
    { uint8_t *_Owned _Nullable _t = _Take(result); free(_t); }
    return 1;
  }

  *out = _Take(result);
  *out_size = size;
  return 1;
}

int npdf_security_encrypt(const npdf_security *sec, const uint8_t *__counted_by(size) data,
                          size_t size, uint32_t obj_num, uint16_t gen,
                          const char *__null_terminated _Noescape crypt_filter_name, uint64_t serial,
                          uint8_t *_Owned _Nullable *out, size_t *out_size) {
  { uint8_t *_Owned _Nullable _prev = _Take(*out); free(_prev); }
  *out_size = 0;
  npdf_enc_algorithm algorithm = NPDF_ENC_NONE;
  uint8_t key[32];
  size_t key_len = 0;
  int encrypted =
      object_cipher(sec, obj_num, gen, crypt_filter_name, &algorithm, key, &key_len);
  int aes = encrypted && (algorithm == NPDF_ENC_AES_128 || algorithm == NPDF_ENC_AES_256);
  /* AES: the initialization vector, then the data with 1 to 16 bytes added */
  size_t padded = 0;
  if (!npdf_size_add(size, 16 - size % 16, &padded) || padded > SIZE_MAX - 16) return 0;
  size_t total = aes ? padded + 16 : size;
  uint8_t *_Owned _Nullable result = (uint8_t *)malloc(total ? total : 1);
  if (!result) return 0;
  if (!aes) {
    if (size) npdf_memcpy_bytes(result, data, size);
    if (encrypted) {
      npdf_sec_rc4 rc4;
      npdf_rc4_init(&rc4, key, key_len);
      npdf_rc4_crypt(&rc4, result, size);
    }
    *out = _Take(result);
    *out_size = total;
    return 1;
  }
  uint8_t *plain = (uint8_t *)malloc(padded);
  if (!plain) {
    free(result);
    return 0;
  }
  if (size) npdf_memcpy_bytes(plain, data, size);
  npdf_memset_bytes(plain + size, (int)(padded - size), padded - size);
  /* The vector must differ between any two pieces of data and give nothing
   * away: a digest over the file key, the place and the data. */
  uint8_t seed[32 + 32 + 4 + 2 + 8] = {0};
  uint8_t digest[NC_SHA256_LEN];
  npdf_memcpy_bytes(seed, sec->file_key, sec->file_key_len);
  npdf_sha256(plain, padded, digest);
  npdf_memcpy_bytes(seed + 32, digest, 32);
  for (int i = 0; i < 4; ++i) seed[64 + i] = (uint8_t)(obj_num >> (8 * i));
  for (int i = 0; i < 2; ++i) seed[68 + i] = (uint8_t)(gen >> (8 * i));
  for (int i = 0; i < 8; ++i) seed[70 + i] = (uint8_t)(serial >> (8 * i));
  npdf_sha256(seed, sizeof(seed), digest);
  npdf_memcpy_bytes(result, digest, 16);
  int ok = npdf_aes_cbc_encrypt(key, key_len, digest, plain, padded, result + 16) == 0;
  free(plain);
  if (!ok) {
    free(result);
    return 0;
  }
  *out = _Take(result);
  *out_size = total;
  return 1;
}

int npdf_security_stream_filter(const npdf_security *sec, const npdf_value *dict,
                                char name[32]) {
  name[0] = '\0';
  if (!sec->authenticated || sec->file_key_len == 0) return 0;
  const npdf_value *type = npdf_value_dict_get_const(dict, "Type");
  const char *__null_terminated type_name = "";
  if (type && type->kind == NPDF_VALUE_NAME) {
    const char *_Nullable __null_terminated t = npdf_value_name(type);
    if (t) type_name = t;
  }
  if (strcmp(type_name, "XRef") == 0) return 0;
  /* /EncryptMetadata false leaves the XMP stream readable. */
  if (!sec->dict.encrypt_metadata && strcmp(type_name, "Metadata") == 0) return 0;

  const npdf_value *filter = npdf_value_dict_get_const(dict, "Filter");
  const npdf_value *parms = npdf_value_dict_get_const(dict, "DecodeParms");
  if (!filter) return 1;
  int array = filter->kind == NPDF_VALUE_ARRAY;
  size_t n = array ? npdf_value_array_length(filter) : 1;
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *f = array ? npdf_value_array_get_const(filter, i) : filter;
    const char *_Nullable __null_terminated fn =
        f && f->kind == NPDF_VALUE_NAME ? npdf_value_name(f) : NULL;
    if (!fn || strcmp(fn, "Crypt") != 0) continue;
    const npdf_value *p = parms;
    if (p && p->kind == NPDF_VALUE_ARRAY)
      p = i < npdf_value_array_length(p) ? npdf_value_array_get_const(p, i) : NULL;
    const npdf_value *v =
        p && p->kind == NPDF_VALUE_DICT ? npdf_value_dict_get_const(p, "Name") : NULL;
    const char *_Nullable __null_terminated cf =
        v && v->kind == NPDF_VALUE_NAME ? npdf_value_name(v) : NULL;
    snprintf(name, 32, "%s", cf ? cf : "Identity");
    return cf && !npdf_security_filter_is_identity(sec, cf);
  }
  return 1;
}

static int crypt_string(const npdf_security *sec, npdf_value *v,
                          uint32_t obj_num, uint16_t gen,
                          const char *__null_terminated _Noescape filter,
                          uint64_t *_Nullable serial) {
  size_t size = npdf_value_string_size(v);
  const uint8_t *data = npdf_value_string_data(v);
  /* An empty string may stay one. */
  if (!data || !size || filter_algorithm(sec, filter) == NPDF_ENC_NONE)
    return 1;
  uint8_t *__single _Owned _Nullable plain = NULL;
  size_t plain_size = 0;
  int ok = serial ? npdf_security_encrypt(sec, npdf_bytes_view(data, size), size, obj_num, gen,
                                          filter, ++*serial, &plain, &plain_size)
                  : npdf_security_decrypt_stream(sec, npdf_bytes_view(data, size), size,
                                                 obj_num, gen, filter, &plain, &plain_size);
  if (plain) {
    ok = ok && npdf_value_set_string(v, npdf_bytes_view(plain, plain_size),
                                     plain_size);
  } else {
    ok = 0;
  }
  free(_Take(plain));
  return ok;
}

/* Decrypts, or encrypts if `serial` is given. Iterative over value trees. */
__unsafe static int crypt_strings(const npdf_security *sec, npdf_value *v, uint32_t obj_num,
                         uint16_t gen, int depth, uint64_t *_Nullable serial) {
  if (!v || !sec->authenticated || sec->file_key_len == 0 || depth > 128) return 1;
  npdf_worklist work;
  npdf_worklist_init(&work, (size_t)1 << 20);
  if (!npdf_worklist_push(&work, (uintptr_t)v)) {
    npdf_worklist_destroy(&work);
    return 0;
  }
  int ok = 1;
  while (work.count && ok) {
    npdf_value *cur = __unsafe_forge_single(npdf_value *, (void *)npdf_worklist_pop(&work));
    if (cur->kind == NPDF_VALUE_STRING) {
      if (sec->dict.version < 4) {
        ok = crypt_string(sec, cur, obj_num, gen, "", serial);
      } else if (sec->dict.str_f[0]) {
        char str_f[sizeof(sec->dict.str_f)];
        npdf_memcpy_bytes(str_f, sec->dict.str_f, sizeof(str_f));
        ok = crypt_string(sec, cur, obj_num, gen, str_f, serial);
      }
      continue;
    }
    if (cur->kind == NPDF_VALUE_ARRAY) {
      npdf_value *_Nullable _Unchecked items = cur->array.items;
      if (!items) continue;
      for (size_t i = cur->array.count; i > 0; --i) {
        if (!npdf_worklist_push(&work, (uintptr_t)&items[i - 1])) {
          ok = 0;
          break;
        }
      }
      continue;
    }
    if (cur->kind == NPDF_VALUE_STREAM) {
      npdf_value *_Nullable dict = npdf_value_stream_dict(cur);
      if (dict && !npdf_worklist_push(&work, (uintptr_t)dict)) ok = 0;
      continue;
    }
    if (cur->kind != NPDF_VALUE_DICT) continue;
    int signature = npdf_value_dict_get_const(cur, "ByteRange") != NULL;
    npdf_dict_entry *_Nullable _Unchecked entries = cur->dict.entries;
    if (!entries) continue;
    for (size_t i = cur->dict.count; i > 0; --i) {
      if (signature && entries[i - 1].key &&
          strcmp(entries[i - 1].key, "Contents") == 0) {
        continue;
      }
      if (!npdf_worklist_push(&work, (uintptr_t)&entries[i - 1].value)) {
        ok = 0;
        break;
      }
    }
  }
  npdf_worklist_destroy(&work);
  return ok;
}

int npdf_security_decrypt_strings(const npdf_security *sec, npdf_value *v,
                                  uint32_t obj_num, uint16_t gen, int depth) {
  return crypt_strings(sec, v, obj_num, gen, depth, NULL);
}

int npdf_security_encrypt_strings(const npdf_security *sec, npdf_value *v,
                                  uint32_t obj_num, uint16_t gen) {
  uint64_t serial = 0;
  return crypt_strings(sec, v, obj_num, gen, 0, &serial);
}
