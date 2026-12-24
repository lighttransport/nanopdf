/* SPDX-License-Identifier: Apache-2.0 */
#include "ncrypto/nc_pbe.h"

#include <string.h>

#include "ncrypto/nc_asn1.h"
#include "ncrypto/nc_hash.h"
#include "ncrypto/nc_rsa.h"

/* memset that is not optimized away. */
static void wipe(void* p, size_t n) {
  volatile uint8_t* b = (volatile uint8_t*)p;
  while (n--) *b++ = 0;
}

/* ---- DES (FIPS 46-3): bits are numbered from 1, the most significant ------ */

static const uint8_t kIP[64] = {
    58, 50, 42, 34, 26, 18, 10, 2, 60, 52, 44, 36, 28, 20, 12, 4,
    62, 54, 46, 38, 30, 22, 14, 6, 64, 56, 48, 40, 32, 24, 16, 8,
    57, 49, 41, 33, 25, 17, 9,  1, 59, 51, 43, 35, 27, 19, 11, 3,
    61, 53, 45, 37, 29, 21, 13, 5, 63, 55, 47, 39, 31, 23, 15, 7};
static const uint8_t kFP[64] = {
    40, 8, 48, 16, 56, 24, 64, 32, 39, 7, 47, 15, 55, 23, 63, 31,
    38, 6, 46, 14, 54, 22, 62, 30, 37, 5, 45, 13, 53, 21, 61, 29,
    36, 4, 44, 12, 52, 20, 60, 28, 35, 3, 43, 11, 51, 19, 59, 27,
    34, 2, 42, 10, 50, 18, 58, 26, 33, 1, 41, 9,  49, 17, 57, 25};
static const uint8_t kP[32] = {16, 7, 20, 21, 29, 12, 28, 17, 1,  15, 23,
                               26, 5, 18, 31, 10, 2,  8,  24, 14, 32, 27,
                               3,  9, 19, 13, 30, 6,  22, 11, 4,  25};
static const uint8_t kPC1[56] = {
    57, 49, 41, 33, 25, 17, 9,  1,  58, 50, 42, 34, 26, 18, 10, 2,  59, 51, 43,
    35, 27, 19, 11, 3,  60, 52, 44, 36, 63, 55, 47, 39, 31, 23, 15, 7,  62, 54,
    46, 38, 30, 22, 14, 6,  61, 53, 45, 37, 29, 21, 13, 5,  28, 20, 12, 4};
static const uint8_t kPC2[48] = {
    14, 17, 11, 24, 1,  5,  3,  28, 15, 6,  21, 10, 23, 19, 12, 4,
    26, 8,  16, 7,  27, 20, 13, 2,  41, 52, 31, 37, 47, 55, 30, 40,
    51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32};
static const uint8_t kSBox[8][64] = {
    {14, 4,  13, 1, 2,  15, 11, 8,  3,  10, 6,  12, 5,  9,  0, 7,
     0,  15, 7,  4, 14, 2,  13, 1,  10, 6,  12, 11, 9,  5,  3, 8,
     4,  1,  14, 8, 13, 6,  2,  11, 15, 12, 9,  7,  3,  10, 5, 0,
     15, 12, 8,  2, 4,  9,  1,  7,  5,  11, 3,  14, 10, 0,  6, 13},
    {15, 1,  8,  14, 6,  11, 3,  4,  9,  7, 2,  13, 12, 0, 5,  10,
     3,  13, 4,  7,  15, 2,  8,  14, 12, 0, 1,  10, 6,  9, 11, 5,
     0,  14, 7,  11, 10, 4,  13, 1,  5,  8, 12, 6,  9,  3, 2,  15,
     13, 8,  10, 1,  3,  15, 4,  2,  11, 6, 7,  12, 0,  5, 14, 9},
    {10, 0,  9,  14, 6, 3,  15, 5,  1,  13, 12, 7,  11, 4,  2,  8,
     13, 7,  0,  9,  3, 4,  6,  10, 2,  8,  5,  14, 12, 11, 15, 1,
     13, 6,  4,  9,  8, 15, 3,  0,  11, 1,  2,  12, 5,  10, 14, 7,
     1,  10, 13, 0,  6, 9,  8,  7,  4,  15, 14, 3,  11, 5,  2,  12},
    {7,  13, 14, 3, 0,  6,  9,  10, 1,  2, 8, 5,  11, 12, 4,  15,
     13, 8,  11, 5, 6,  15, 0,  3,  4,  7, 2, 12, 1,  10, 14, 9,
     10, 6,  9,  0, 12, 11, 7,  13, 15, 1, 3, 14, 5,  2,  8,  4,
     3,  15, 0,  6, 10, 1,  13, 8,  9,  4, 5, 11, 12, 7,  2,  14},
    {2,  12, 4,  1,  7,  10, 11, 6,  8,  5,  3,  15, 13, 0, 14, 9,
     14, 11, 2,  12, 4,  7,  13, 1,  5,  0,  15, 10, 3,  9, 8,  6,
     4,  2,  1,  11, 10, 13, 7,  8,  15, 9,  12, 5,  6,  3, 0,  14,
     11, 8,  12, 7,  1,  14, 2,  13, 6,  15, 0,  9,  10, 4, 5,  3},
    {12, 1,  10, 15, 9, 2,  6,  8,  0,  13, 3,  4,  14, 7,  5,  11,
     10, 15, 4,  2,  7, 12, 9,  5,  6,  1,  13, 14, 0,  11, 3,  8,
     9,  14, 15, 5,  2, 8,  12, 3,  7,  0,  4,  10, 1,  13, 11, 6,
     4,  3,  2,  12, 9, 5,  15, 10, 11, 14, 1,  7,  6,  0,  8,  13},
    {4,  11, 2,  14, 15, 0, 8,  13, 3,  12, 9, 7,  5,  10, 6, 1,
     13, 0,  11, 7,  4,  9, 1,  10, 14, 3,  5, 12, 2,  15, 8, 6,
     1,  4,  11, 13, 12, 3, 7,  14, 10, 15, 6, 8,  0,  5,  9, 2,
     6,  11, 13, 8,  1,  4, 10, 7,  9,  5,  0, 15, 14, 2,  3, 12},
    {13, 2,  8,  4, 6,  15, 11, 1,  10, 9,  3,  14, 5,  0,  12, 7,
     1,  15, 13, 8, 10, 3,  7,  4,  12, 5,  6,  11, 0,  14, 9,  2,
     7,  11, 4,  1, 9,  12, 14, 2,  0,  6,  10, 13, 15, 3,  5,  8,
     2,  1,  14, 7, 4,  10, 8,  13, 15, 12, 9,  0,  3,  5,  6,  11}};

/* Bits of the @width-bit @v in the order of @table. */
static uint64_t permute(uint64_t v, int width, const uint8_t* table, int n) {
  uint64_t r = 0;
  int i;
  for (i = 0; i < n; ++i) r = r << 1 | ((v >> (width - table[i])) & 1);
  return r;
}

static uint64_t load64(const uint8_t* p) {
  uint64_t v = 0;
  int i;
  for (i = 0; i < 8; ++i) v = v << 8 | p[i];
  return v;
}

typedef struct {
  uint64_t round[16];
} des_key;

static void des_init(des_key* k, const uint8_t key[8]) {
  const uint64_t cd = permute(load64(key), 64, kPC1, 56);
  uint32_t c = (uint32_t)(cd >> 28), d = (uint32_t)cd & 0xFFFFFFFu;
  int i;
  for (i = 0; i < 16; ++i) {
    const int by = i == 0 || i == 1 || i == 8 || i == 15 ? 1 : 2;
    c = (c << by | c >> (28 - by)) & 0xFFFFFFFu;
    d = (d << by | d >> (28 - by)) & 0xFFFFFFFu;
    k->round[i] = permute((uint64_t)c << 28 | d, 56, kPC2, 48);
  }
}

static uint32_t des_f(uint32_t r, uint64_t key) {
  uint32_t out = 0;
  int i;
  for (i = 0; i < 8; ++i) {
    /* Six bits, of which the outer two are shared with the neighbours. */
    const int at = 27 - 4 * i;
    const uint32_t e = at >= 27  ? (r >> 27 | r << 5)
                       : at < 0 ? (r << 1 | r >> 31)
                                : r >> at;
    const uint32_t x = (e ^ (uint32_t)(key >> (42 - 6 * i))) & 0x3F;
    out = out << 4 | kSBox[i][(x & 0x20) | (x & 1) << 4 | ((x >> 1) & 0xF)];
  }
  return (uint32_t)permute(out, 32, kP, 32);
}

static uint64_t des_block(const des_key* k, uint64_t v, int decrypt) {
  uint32_t l, r;
  int i;
  v = permute(v, 64, kIP, 64);
  l = (uint32_t)(v >> 32);
  r = (uint32_t)v;
  for (i = 0; i < 16; ++i) {
    const uint32_t next = l ^ des_f(r, k->round[decrypt ? 15 - i : i]);
    l = r;
    r = next;
  }
  return permute((uint64_t)r << 32 | l, 64, kFP, 64);
}

static void store64(uint8_t* p, uint64_t v) {
  int i;
  for (i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (56 - 8 * i));
}

int nc_des3_cbc_decrypt(const uint8_t key[24], const uint8_t iv[8], const uint8_t* in,
                        size_t len, uint8_t* out) {
  des_key k[3];
  uint64_t before = load64(iv);
  size_t i;
  if (len % 8) return -1;
  for (i = 0; i < 3; ++i) des_init(&k[i], key + 8 * i);
  for (i = 0; i < len; i += 8) {
    const uint64_t c = load64(in + i);
    const uint64_t v =
        des_block(&k[0], des_block(&k[1], des_block(&k[2], c, 1), 0), 1);
    store64(out + i, v ^ before);
    before = c;
  }
  wipe(k, sizeof(k));
  return 0;
}

/* ---- RC2 (RFC 2268) -------------------------------------------------------- */

static const uint8_t kPi[256] = {
    0xd9, 0x78, 0xf9, 0xc4, 0x19, 0xdd, 0xb5, 0xed, 0x28, 0xe9, 0xfd, 0x79, 0x4a, 0xa0,
    0xd8, 0x9d, 0xc6, 0x7e, 0x37, 0x83, 0x2b, 0x76, 0x53, 0x8e, 0x62, 0x4c, 0x64, 0x88,
    0x44, 0x8b, 0xfb, 0xa2, 0x17, 0x9a, 0x59, 0xf5, 0x87, 0xb3, 0x4f, 0x13, 0x61, 0x45,
    0x6d, 0x8d, 0x09, 0x81, 0x7d, 0x32, 0xbd, 0x8f, 0x40, 0xeb, 0x86, 0xb7, 0x7b, 0x0b,
    0xf0, 0x95, 0x21, 0x22, 0x5c, 0x6b, 0x4e, 0x82, 0x54, 0xd6, 0x65, 0x93, 0xce, 0x60,
    0xb2, 0x1c, 0x73, 0x56, 0xc0, 0x14, 0xa7, 0x8c, 0xf1, 0xdc, 0x12, 0x75, 0xca, 0x1f,
    0x3b, 0xbe, 0xe4, 0xd1, 0x42, 0x3d, 0xd4, 0x30, 0xa3, 0x3c, 0xb6, 0x26, 0x6f, 0xbf,
    0x0e, 0xda, 0x46, 0x69, 0x07, 0x57, 0x27, 0xf2, 0x1d, 0x9b, 0xbc, 0x94, 0x43, 0x03,
    0xf8, 0x11, 0xc7, 0xf6, 0x90, 0xef, 0x3e, 0xe7, 0x06, 0xc3, 0xd5, 0x2f, 0xc8, 0x66,
    0x1e, 0xd7, 0x08, 0xe8, 0xea, 0xde, 0x80, 0x52, 0xee, 0xf7, 0x84, 0xaa, 0x72, 0xac,
    0x35, 0x4d, 0x6a, 0x2a, 0x96, 0x1a, 0xd2, 0x71, 0x5a, 0x15, 0x49, 0x74, 0x4b, 0x9f,
    0xd0, 0x5e, 0x04, 0x18, 0xa4, 0xec, 0xc2, 0xe0, 0x41, 0x6e, 0x0f, 0x51, 0xcb, 0xcc,
    0x24, 0x91, 0xaf, 0x50, 0xa1, 0xf4, 0x70, 0x39, 0x99, 0x7c, 0x3a, 0x85, 0x23, 0xb8,
    0xb4, 0x7a, 0xfc, 0x02, 0x36, 0x5b, 0x25, 0x55, 0x97, 0x31, 0x2d, 0x5d, 0xfa, 0x98,
    0xe3, 0x8a, 0x92, 0xae, 0x05, 0xdf, 0x29, 0x10, 0x67, 0x6c, 0xba, 0xc9, 0xd3, 0x00,
    0xe6, 0xcf, 0xe1, 0x9e, 0xa8, 0x2c, 0x63, 0x16, 0x01, 0x3f, 0x58, 0xe2, 0x89, 0xa9,
    0x0d, 0x38, 0x34, 0x1b, 0xab, 0x33, 0xff, 0xb0, 0xbb, 0x48, 0x0c, 0x5f, 0xb9, 0xb1,
    0xcd, 0x2e, 0xc5, 0xf3, 0xdb, 0x47, 0xe5, 0xa5, 0x9c, 0x77, 0x0a, 0xa6, 0x20, 0x68,
    0xfe, 0x7f, 0xc1, 0xad};

static uint16_t ror16(uint16_t v, int by) { return (uint16_t)(v >> by | v << (16 - by)); }

int nc_rc2_cbc_decrypt(const uint8_t* key, size_t keylen, const uint8_t iv[8],
                       const uint8_t* in, size_t len, uint8_t* out) {
  static const int kShift[4] = {1, 2, 3, 5};
  uint8_t l[128], before[8];
  uint16_t k[64];
  size_t i;
  int j;
  if (len % 8 || keylen < 1 || keylen > 16) return -1;
  memcpy(l, key, keylen);
  for (i = keylen; i < 128; ++i) l[i] = kPi[(uint8_t)(l[i - 1] + l[i - keylen])];
  l[128 - keylen] = kPi[l[128 - keylen]];
  for (i = 128 - keylen; i-- > 0;) l[i] = kPi[l[i + 1] ^ l[i + keylen]];
  for (j = 0; j < 64; ++j) k[j] = (uint16_t)(l[2 * j] | l[2 * j + 1] << 8);
  memcpy(before, iv, 8);
  for (i = 0; i < len; i += 8) {
    uint16_t r[4];
    uint8_t c[8];
    int round, n = 63;
    memcpy(c, in + i, 8);
    for (j = 0; j < 4; ++j) r[j] = (uint16_t)(c[2 * j] | c[2 * j + 1] << 8);
    for (round = 15; round >= 0; --round) {
      for (j = 3; j >= 0; --j) {
        const uint16_t a = r[(j + 3) & 3], b = r[(j + 2) & 3], d = r[(j + 1) & 3];
        r[j] = ror16(r[j], kShift[j]);
        r[j] = (uint16_t)(r[j] - k[n--] - (a & b) - ((uint16_t)~a & d));
      }
      if (round == 11 || round == 5)
        for (j = 3; j >= 0; --j) r[j] = (uint16_t)(r[j] - k[r[(j + 3) & 3] & 63]);
    }
    for (j = 0; j < 4; ++j) {
      out[i + 2 * (size_t)j] = (uint8_t)(r[j] ^ before[2 * j]);
      out[i + 2 * (size_t)j + 1] = (uint8_t)(r[j] >> 8 ^ before[2 * j + 1]);
    }
    memcpy(before, c, 8);
  }
  wipe(l, sizeof(l));
  wipe(k, sizeof(k));
  return 0;
}

/* ---- PKCS#12 key derivation (RFC 7292 appendix B) with SHA-1 --------------- */

#define MAX_PASSWORD 256 /* UTF-16 units with the zero at the end */
#define MAX_SALT 256

/* UTF-16BE with a zero at the end; returns the number of bytes, 0 if @s is too long
 * or not UTF-8. */
static size_t utf16_password(const char* s, uint8_t out[2 * MAX_PASSWORD]) {
  const uint8_t* p = (const uint8_t*)s;
  size_t n = 0;
  while (*p) {
    uint32_t c = *p++;
    int more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2
               : c >= 0xF0 && c < 0xF5 ? 3 : -1;
    if (more < 0) return 0;
    if (more) c &= 0x3Fu >> more;
    for (; more; --more) {
      if ((*p & 0xC0) != 0x80) return 0;
      c = c << 6 | (*p++ & 0x3Fu);
    }
    if (n + 6 > 2 * MAX_PASSWORD) return 0;
    if (c >= 0x10000) {
      const uint32_t high = 0xD800 + ((c - 0x10000) >> 10);
      out[n++] = (uint8_t)(high >> 8);
      out[n++] = (uint8_t)high;
      c = 0xDC00 + (c & 0x3FF);
    }
    out[n++] = (uint8_t)(c >> 8);
    out[n++] = (uint8_t)c;
  }
  out[n++] = 0;
  out[n++] = 0;
  return n;
}

#define BLOCK 64 /* of SHA-1 */

/* @id is 1 for a key, 2 for an IV. */
static void derive(int id, const uint8_t* pass, size_t passlen, const uint8_t* salt,
                   size_t saltlen, uint32_t rounds, uint8_t* out, size_t outlen) {
  uint8_t in[BLOCK + (MAX_SALT + BLOCK) + (2 * MAX_PASSWORD + BLOCK)];
  const size_t s = saltlen ? (saltlen + BLOCK - 1) / BLOCK * BLOCK : 0;
  const size_t p = (passlen + BLOCK - 1) / BLOCK * BLOCK;
  size_t i, done = 0;
  memset(in, id, BLOCK);
  for (i = 0; i < s; ++i) in[BLOCK + i] = salt[i % saltlen];
  for (i = 0; i < p; ++i) in[BLOCK + s + i] = pass[i % passlen];
  while (done < outlen) {
    uint8_t a[NC_SHA1_LEN];
    uint32_t r;
    size_t k;
    nc_sha1(in, BLOCK + s + p, a);
    for (r = 1; r < rounds; ++r) nc_sha1(a, sizeof(a), a);
    for (i = 0; i < sizeof(a) && done < outlen; ++i) out[done++] = a[i];
    /* Add the digest, repeated, and 1 to each block. */
    for (k = BLOCK; k < BLOCK + s + p; k += BLOCK) {
      uint32_t carry = 1;
      for (i = BLOCK; i-- > 0;) {
        carry += (uint32_t)in[k + i] + a[i % sizeof(a)];
        in[k + i] = (uint8_t)carry;
        carry >>= 8;
      }
    }
    wipe(a, sizeof(a));
  }
  wipe(in, sizeof(in));
}

/* pkcs-12PbeIds: 1.2.840.113549.1.12.1.x */
static const uint8_t kPbeIds[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x0C, 0x01};

int nc_pbe_decrypt(const uint8_t* algid, size_t algidlen, const uint8_t* enc,
                   size_t enclen, const char* password, uint8_t* out, size_t outcap) {
  nc_der_reader r, params;
  const uint8_t *b, *e, *salt, *salt_end;
  uint8_t pass[2 * MAX_PASSWORD], key[24], iv[8];
  size_t passlen, saltlen, keylen, i;
  uint32_t rounds = 0;
  int scheme, bad;
  uint8_t pad;
  nc_der_reader_init(&r, algid, algidlen);
  if (nc_der_read(&r, &b, &e) != NC_ASN1_OID) return -1;
  if ((size_t)(e - b) != sizeof(kPbeIds) + 1 || memcmp(b, kPbeIds, sizeof(kPbeIds)) != 0)
    return nc_pbes2_decrypt(algid, algidlen, enc, enclen, password, out, outcap);
  scheme = b[sizeof(kPbeIds)];
  keylen = scheme == 3 ? 24 : scheme == 4 || scheme == 5 ? 16 : scheme == 6 ? 5 : 0;
  if (!keylen) return -1; /* RC4 */
  if (nc_der_read(&r, &b, &e) != NC_ASN1_SEQUENCE) return -1;
  nc_der_reader_init(&params, b, (size_t)(e - b));
  if (nc_der_read(&params, &salt, &salt_end) != NC_ASN1_OCTET_STRING) return -1;
  saltlen = (size_t)(salt_end - salt);
  if (nc_der_read(&params, &b, &e) != NC_ASN1_INTEGER || e - b > 4 || e == b) return -1;
  for (; b < e; ++b) rounds = rounds << 8 | *b;
  if (saltlen > MAX_SALT || rounds == 0 || rounds > NC_PBE_MAX_ITERATIONS) return -1;
  if (enclen == 0 || enclen % 8 || enclen > outcap || enclen > 0x7FFFFFFF) return -1;
  passlen = utf16_password(password, pass);
  if (!passlen) return -1;

  derive(1, pass, passlen, salt, saltlen, rounds, key, keylen);
  derive(2, pass, passlen, salt, saltlen, rounds, iv, sizeof(iv));
  if (scheme == 4) memcpy(key + 16, key, 8);
  bad = scheme <= 4 ? nc_des3_cbc_decrypt(key, iv, enc, enclen, out)
                    : nc_rc2_cbc_decrypt(key, keylen, iv, enc, enclen, out);
  wipe(pass, sizeof(pass));
  wipe(key, sizeof(key));
  if (bad) return -1;
  pad = out[enclen - 1];
  if (pad == 0 || pad > 8) return -1;
  for (i = 1; i <= pad; ++i)
    if (out[enclen - i] != pad) return -1;
  return (int)(enclen - pad);
}

int nc_pbe_decrypt_pkcs8(const uint8_t* der, size_t len, const char* password,
                         uint8_t* out, size_t outcap) {
  nc_der_reader r, in;
  const uint8_t *b, *e, *alg, *alg_end;
  nc_der_reader_init(&r, der, len);
  if (nc_der_read(&r, &b, &e) != NC_ASN1_SEQUENCE) return -1;
  nc_der_reader_init(&in, b, (size_t)(e - b));
  if (nc_der_read(&in, &alg, &alg_end) != NC_ASN1_SEQUENCE) return -1;
  if (nc_der_read(&in, &b, &e) != NC_ASN1_OCTET_STRING) return -1;
  return nc_pbe_decrypt(alg, (size_t)(alg_end - alg), b, (size_t)(e - b), password, out,
                        outcap);
}
