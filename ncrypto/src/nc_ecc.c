/* SPDX-License-Identifier: Apache-2.0
 * ECDSA over NIST P-256 / P-384, after the C++
 * implementation in src/ecc.cc. Prime-field short-Weierstrass curves with
 * Jacobian projective point arithmetic in Montgomery form and Fermat-based modular
 * inversion. Verification does not take constant time. */

#include "ncrypto/nc_ecc.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ncrypto/nc_asn1.h"
#include "ncrypto/nc_kdf.h"

#include "ncrypto/nc_bigint.h"

/* ----------------------------------------------------------------------------
 * Small helpers
 * ------------------------------------------------------------------------- */

/* Parse a (space-free) hex string into a big-endian magnitude. */
static void big_hex(nc_bigint* out, const char* h) {
  uint8_t bytes[128];
  size_t nhex = 0, nbytes = 0, i;
  char buf[256];
  /* Strip spaces. */
  for (i = 0; h[i]; ++i) {
    if (h[i] != ' ') buf[nhex++] = h[i];
  }
  buf[nhex] = 0;
  /* Decode (assumes even length, which all curve constants have). */
  for (i = 0; i + 1 < nhex + 1 && buf[i] && buf[i + 1]; i += 2) {
    int hi = buf[i] <= '9' ? buf[i] - '0' : (buf[i] | 32) - 'a' + 10;
    int lo = buf[i + 1] <= '9' ? buf[i + 1] - '0' : (buf[i + 1] | 32) - 'a' + 10;
    bytes[nbytes++] = (uint8_t)(hi * 16 + lo);
  }
  nc_bi_from_bytes(out, bytes, nbytes);
}

/* a mod m */
static void mod_m(nc_bigint* r, const nc_bigint* a, const nc_bigint* m) {
  nc_bi_mod(r, a, m);
}

/* (a * b) mod m */
static void mmul(nc_bigint* r, const nc_bigint* a, const nc_bigint* b,
                 const nc_bigint* m) {
  nc_bigint t;
  nc_bi_mul(&t, a, b);
  nc_bi_mod(r, &t, m);
}

/* (a + b) mod m */
static void madd(nc_bigint* r, const nc_bigint* a, const nc_bigint* b,
                 const nc_bigint* m) {
  nc_bigint t;
  nc_bi_add(&t, a, b);
  nc_bi_mod(r, &t, m);
}

/* Modular inverse via Fermat: a^(m-2) mod m (m prime). */
static void minv(nc_bigint* r, const nc_bigint* a, const nc_bigint* m) {
  nc_bigint two, e, am;
  nc_bi_set_u32(&two, 2);
  nc_bi_sub(&e, m, &two);
  nc_bi_mod(&am, a, m);
  nc_bi_modexp(r, &am, &e, m);
}

/* ----------------------------------------------------------------------------
 * Field elements: values below p times 2^(32 n) (Montgomery form)
 * ------------------------------------------------------------------------- */

#define MAX_LIMBS 12 /* P-384 */

typedef struct {
  uint32_t v[MAX_LIMBS];
} fe;

typedef struct {
  uint32_t p[MAX_LIMBS];
  int n;
  uint32_t inv; /* -1/p mod 2^32 */
  fe one, a;
} field;

/* r = t - p if t >= p; @carry is a bit above t. */
static void reduce_once(fe* r, const uint32_t* t, uint32_t carry, const field* f) {
  uint32_t d[MAX_LIMBS];
  uint64_t borrow = 0;
  int i;
  for (i = 0; i < f->n; ++i) {
    uint64_t x = (uint64_t)t[i] - f->p[i] - borrow;
    d[i] = (uint32_t)x;
    borrow = (x >> 32) & 1;
  }
  for (i = 0; i < f->n; ++i) r->v[i] = borrow > carry ? t[i] : d[i];
}

static void fmul(fe* r, const fe* a, const fe* b, const field* f) {
  uint32_t t[MAX_LIMBS + 2] = {0};
  const int n = f->n;
  int i, j;
  for (i = 0; i < n; ++i) {
    uint64_t c = 0;
    uint32_t m;
    for (j = 0; j < n; ++j) {
      c += (uint64_t)a->v[j] * b->v[i] + t[j];
      t[j] = (uint32_t)c;
      c >>= 32;
    }
    c += t[n];
    t[n] = (uint32_t)c;
    t[n + 1] = (uint32_t)(c >> 32);
    m = t[0] * f->inv;
    c = ((uint64_t)m * f->p[0] + t[0]) >> 32;
    for (j = 1; j < n; ++j) {
      c += (uint64_t)m * f->p[j] + t[j];
      t[j - 1] = (uint32_t)c;
      c >>= 32;
    }
    c += t[n];
    t[n - 1] = (uint32_t)c;
    t[n] = t[n + 1] + (uint32_t)(c >> 32);
  }
  reduce_once(r, t, t[n], f);
}

static void fadd(fe* r, const fe* a, const fe* b, const field* f) {
  uint32_t t[MAX_LIMBS];
  uint64_t c = 0;
  int i;
  for (i = 0; i < f->n; ++i) {
    c += (uint64_t)a->v[i] + b->v[i];
    t[i] = (uint32_t)c;
    c >>= 32;
  }
  reduce_once(r, t, (uint32_t)c, f);
}

static void fsub(fe* r, const fe* a, const fe* b, const field* f) {
  uint64_t borrow = 0, c = 0;
  uint32_t mask;
  int i;
  for (i = 0; i < f->n; ++i) {
    uint64_t x = (uint64_t)a->v[i] - b->v[i] - borrow;
    r->v[i] = (uint32_t)x;
    borrow = (x >> 32) & 1;
  }
  mask = (uint32_t)0 - (uint32_t)borrow;
  for (i = 0; i < f->n; ++i) {
    c += (uint64_t)r->v[i] + (f->p[i] & mask);
    r->v[i] = (uint32_t)c;
    c >>= 32;
  }
}

static int fis_zero(const fe* a, const field* f) {
  uint32_t any = 0;
  int i;
  for (i = 0; i < f->n; ++i) any |= a->v[i];
  return any == 0;
}

static int feq(const fe* a, const fe* b, const field* f) {
  return memcmp(a->v, b->v, (size_t)f->n * sizeof(a->v[0])) == 0;
}

static void trim(nc_bigint* a) {
  while (a->len > 0 && a->limb[a->len - 1] == 0) a->len--;
}

/* @x must be below p. */
static void to_fe(fe* r, const nc_bigint* x, const field* f) {
  nc_bigint t, p;
  int i;
  nc_bi_zero(&t);
  for (i = 0; i < f->n; ++i) {
    t.limb[i] = 0;
    t.limb[i + f->n] = i < x->len ? x->limb[i] : 0;
    p.limb[i] = f->p[i];
  }
  t.len = 2 * f->n;
  p.len = f->n;
  trim(&t);
  nc_bi_mod(&t, &t, &p);
  for (i = 0; i < f->n; ++i) r->v[i] = i < t.len ? t.limb[i] : 0;
}

static void from_fe(nc_bigint* r, const fe* a, const field* f) {
  fe one = {{1}}, t;
  int i;
  fmul(&t, a, &one, f);
  nc_bi_zero(r);
  for (i = 0; i < f->n; ++i) r->limb[i] = t.v[i];
  r->len = f->n;
  trim(r);
}

static void field_init(field* f, const nc_ec_curve* c) {
  nc_bigint one;
  int i;
  f->n = c->p.len;
  f->inv = 1;
  for (i = 0; i < f->n; ++i) f->p[i] = c->p.limb[i];
  for (i = 0; i < 5; ++i) f->inv *= 2u - f->p[0] * f->inv;
  f->inv = (uint32_t)0 - f->inv;
  nc_bi_set_u32(&one, 1);
  to_fe(&f->one, &one, f);
  to_fe(&f->a, &c->a, f);
}

/* ----------------------------------------------------------------------------
 * Jacobian point arithmetic
 * ------------------------------------------------------------------------- */

typedef struct {
  fe X, Y, Z; /* Z = 0: point at infinity */
} Jac;

static void jac_double(Jac* r, const Jac* P, const field* f) {
  fe YY, S, M, t, u, X3, Y3, Z3;
  fmul(&YY, &P->Y, &P->Y, f);
  fmul(&S, &P->X, &YY, f);
  fadd(&S, &S, &S, f);
  fadd(&S, &S, &S, f); /* S = 4*X*Y^2 */
  fmul(&t, &P->Z, &P->Z, f);
  fmul(&t, &t, &t, f);
  fmul(&t, &t, &f->a, f);
  fmul(&u, &P->X, &P->X, f);
  fadd(&M, &u, &u, f);
  fadd(&M, &M, &u, f);
  fadd(&M, &M, &t, f); /* M = 3*X^2 + a*Z^4 */
  fmul(&X3, &M, &M, f);
  fsub(&X3, &X3, &S, f);
  fsub(&X3, &X3, &S, f); /* X3 = M^2 - 2*S */
  fmul(&Z3, &P->Y, &P->Z, f);
  fadd(&Z3, &Z3, &Z3, f); /* Z3 = 2*Y*Z */
  fmul(&t, &YY, &YY, f);
  fadd(&t, &t, &t, f);
  fadd(&t, &t, &t, f);
  fadd(&t, &t, &t, f); /* 8*Y^4 */
  fsub(&u, &S, &X3, f);
  fmul(&Y3, &M, &u, f);
  fsub(&Y3, &Y3, &t, f); /* Y3 = M*(S - X3) - 8*Y^4 */
  r->X = X3;
  r->Y = Y3;
  r->Z = Z3;
}

static void jac_add(Jac* r, const Jac* P, const Jac* Q, const field* f) {
  fe Z1Z1, Z2Z2, U1, U2, S1, S2, H, R, HH, HHH, t, X3, Y3, Z3;
  if (fis_zero(&P->Z, f)) {
    *r = *Q;
    return;
  }
  if (fis_zero(&Q->Z, f)) {
    *r = *P;
    return;
  }
  fmul(&Z1Z1, &P->Z, &P->Z, f);
  fmul(&Z2Z2, &Q->Z, &Q->Z, f);
  fmul(&U1, &P->X, &Z2Z2, f); /* U1 = X1*Z2^2 */
  fmul(&U2, &Q->X, &Z1Z1, f); /* U2 = X2*Z1^2 */
  fmul(&t, &Z2Z2, &Q->Z, f);
  fmul(&S1, &P->Y, &t, f); /* S1 = Y1*Z2^3 */
  fmul(&t, &Z1Z1, &P->Z, f);
  fmul(&S2, &Q->Y, &t, f); /* S2 = Y2*Z1^3 */
  if (feq(&U1, &U2, f)) {
    if (feq(&S1, &S2, f))
      jac_double(r, P, f);
    else
      memset(r, 0, sizeof(*r)); /* P + (-P) */
    return;
  }
  fsub(&H, &U2, &U1, f);
  fsub(&R, &S2, &S1, f);
  fmul(&HH, &H, &H, f);
  fmul(&HHH, &HH, &H, f);
  fmul(&U1, &U1, &HH, f);
  fmul(&X3, &R, &R, f);
  fsub(&X3, &X3, &HHH, f);
  fsub(&X3, &X3, &U1, f);
  fsub(&X3, &X3, &U1, f); /* X3 = R^2 - H^3 - 2*U1*H^2 */
  fsub(&t, &U1, &X3, f);
  fmul(&Y3, &R, &t, f);
  fmul(&t, &S1, &HHH, f);
  fsub(&Y3, &Y3, &t, f); /* Y3 = R*(U1*H^2 - X3) - S1*H^3 */
  fmul(&t, &P->Z, &Q->Z, f);
  fmul(&Z3, &H, &t, f); /* Z3 = H*Z1*Z2 */
  r->X = X3;
  r->Y = Y3;
  r->Z = Z3;
}

static int bit(const nc_bigint* k, int i) {
  return i / 32 < k->len ? (int)(k->limb[i / 32] >> (i % 32)) & 1 : 0;
}

/* u*G + v*Q, both in one pass over the bits. */
static void jac_mul2(Jac* r, const nc_bigint* u, const Jac* G, const nc_bigint* v,
                     const Jac* Q, const field* f) {
  Jac sum;
  int i;
  jac_add(&sum, G, Q, f);
  memset(r, 0, sizeof(*r));
  for (i = 32 * f->n; i-- > 0;) {
    const int take = bit(u, i) | bit(v, i) << 1;
    jac_double(r, r, f);
    if (take) jac_add(r, r, take == 1 ? G : take == 2 ? Q : &sum, f);
  }
}

/* Affine x-coordinate; returns 0 for the point at infinity. */
static int jac_affine_x(const Jac* P, const nc_ec_curve* c, const field* f, nc_bigint* x) {
  nc_bigint z, zi;
  fe i, t;
  if (fis_zero(&P->Z, f)) return 0;
  from_fe(&z, &P->Z, f);
  minv(&zi, &z, &c->p);
  to_fe(&i, &zi, f);
  fmul(&t, &i, &i, f);
  fmul(&t, &t, &P->X, f);
  from_fe(x, &t, f);
  return 1;
}

/* ----------------------------------------------------------------------------
 * Curve constants
 * ------------------------------------------------------------------------- */

static nc_ec_curve g_p256;
static nc_ec_curve g_p384;
static int g_p256_done = 0;
static int g_p384_done = 0;

const nc_ec_curve* nc_curve_p256(void) {
  if (!g_p256_done) {
    nc_ec_curve* c = &g_p256;
    big_hex(&c->p,
            "FFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF");
    big_hex(&c->a,
            "FFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFC");
    big_hex(&c->b,
            "5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B");
    big_hex(&c->gx,
            "6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296");
    big_hex(&c->gy,
            "4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5");
    big_hex(&c->n,
            "FFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551");
    c->field_bytes = 32;
    c->valid = 1;
    g_p256_done = 1;
  }
  return &g_p256;
}

const nc_ec_curve* nc_curve_p384(void) {
  if (!g_p384_done) {
    nc_ec_curve* c = &g_p384;
    big_hex(&c->p,
            "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFE"
            "FFFFFFFF0000000000000000FFFFFFFF");
    big_hex(&c->a,
            "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFE"
            "FFFFFFFF0000000000000000FFFFFFFC");
    big_hex(&c->b,
            "B3312FA7E23EE7E4988E056BE3F82D19181D9C6EFE8141120314088F5013875A"
            "C656398D8A2ED19D2A85C8EDD3EC2AEF");
    big_hex(&c->gx,
            "AA87CA22BE8B05378EB1C71EF320AD746E1D3B628BA79B9859F741E082542A38"
            "5502F25DBF55296C3A545E3872760AB7");
    big_hex(&c->gy,
            "3617DE4A96262C6F5D9E98BF9292DC29F8F41DBD289A147CE9DA3113B5F0B8C0"
            "0A60B1CE1D7E819D7A431D7C90EA0E5F");
    big_hex(&c->n,
            "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFC7634D81F4372DDF"
            "581A0DB248B0A77AECEC196ACCC52973");
    c->field_bytes = 48;
    c->valid = 1;
    g_p384_done = 1;
  }
  return &g_p384;
}

/* The leftmost bits of the hash, as many as n has. */
static void leftmost_bits(nc_bigint* z, const uint8_t* hash, size_t hash_len,
                          const nc_bigint* n) {
  const size_t nbits = nc_bi_bitlen(n);
  /* The bit length of both curves is a multiple of 8. */
  if (hash_len * 8 > nbits) hash_len = nbits / 8;
  nc_bi_from_bytes(z, hash, hash_len);
}

/* ----------------------------------------------------------------------------
 * ECDSA verification
 * ------------------------------------------------------------------------- */

int nc_ecdsa_verify(const nc_ec_curve* curve, const uint8_t* pub,
                    size_t pub_len, const uint8_t* hash, size_t hash_len,
                    const uint8_t* r_be, size_t r_len, const uint8_t* s_be,
                    size_t s_len) {
  size_t fb;
  nc_bigint Qx, Qy, r, s, z, w, u1, u2, zn, rn, x, v;
  field f;
  Jac G, Q, R;

  if (!curve || !curve->valid) return 0;
  fb = curve->field_bytes;

  /* Parse the public point (uncompressed SEC1, optional 0x04 prefix). */
  if (pub_len == 2 * fb + 1) {
    if (pub[0] != 0x04) return 0;
    ++pub;
    pub_len -= 1;
  }
  if (pub_len != 2 * fb) return 0;
  nc_bi_from_bytes(&Qx, pub, fb);
  nc_bi_from_bytes(&Qy, pub + fb, fb);

  /* Validate the public key: coordinates in [0,p), not the identity, and on the
     curve (y^2 == x^3 + a*x + b mod p). Rejects invalid-curve points. */
  if (nc_bi_cmp(&Qx, &curve->p) >= 0 || nc_bi_cmp(&Qy, &curve->p) >= 0) return 0;
  if (nc_bi_is_zero(&Qx) && nc_bi_is_zero(&Qy)) return 0;
  {
    nc_bigint lhs, rhs, t;
    mmul(&lhs, &Qy, &Qy, &curve->p);            /* y^2 */
    mmul(&t, &Qx, &Qx, &curve->p);
    mmul(&rhs, &t, &Qx, &curve->p);             /* x^3 */
    mmul(&t, &curve->a, &Qx, &curve->p);        /* a*x */
    madd(&rhs, &rhs, &t, &curve->p);
    madd(&rhs, &rhs, &curve->b, &curve->p);     /* + b */
    if (nc_bi_cmp(&lhs, &rhs) != 0) return 0;
  }

  nc_bi_from_bytes(&r, r_be, r_len);
  nc_bi_from_bytes(&s, s_be, s_len);

  /* 1 <= r,s < n */
  if (nc_bi_is_zero(&r) || nc_bi_is_zero(&s)) return 0;
  if (nc_bi_cmp(&r, &curve->n) >= 0 || nc_bi_cmp(&s, &curve->n) >= 0) return 0;

  leftmost_bits(&z, hash, hash_len, &curve->n);

  minv(&w, &s, &curve->n);
  mod_m(&zn, &z, &curve->n);
  mod_m(&rn, &r, &curve->n);
  mmul(&u1, &zn, &w, &curve->n);
  mmul(&u2, &rn, &w, &curve->n);

  field_init(&f, curve);
  to_fe(&G.X, &curve->gx, &f);
  to_fe(&G.Y, &curve->gy, &f);
  G.Z = f.one;
  to_fe(&Q.X, &Qx, &f);
  to_fe(&Q.Y, &Qy, &f);
  Q.Z = f.one;
  jac_mul2(&R, &u1, &G, &u2, &Q, &f);

  if (!jac_affine_x(&R, curve, &f, &x)) return 0;
  mod_m(&v, &x, &curve->n);
  return nc_bi_cmp(&v, &r) == 0 ? 1 : 0;
}

/* ----------------------------------------------------------------------------
 * Private keys and signing
 * ------------------------------------------------------------------------- */

static void wipe(void* p, size_t n) {
  volatile uint8_t* b = (volatile uint8_t*)p;
  while (n--) *b++ = 0;
}

/* k*G for 0 < k < n, with the same steps for every k. */
static void jac_mul_base(Jac* r, const nc_bigint* k, const nc_ec_curve* curve,
                         const field* f) {
  const int nbits = (int)nc_bi_bitlen(&curve->n);
  nc_bigint sum;
  Jac G;
  int i;
  size_t j;
  /* Add n once or twice, so that the highest bit is always the same. */
  nc_bi_add(&sum, k, &curve->n);
  if ((int)nc_bi_bitlen(&sum) == nbits) nc_bi_add(&sum, &sum, &curve->n);
  to_fe(&G.X, &curve->gx, f);
  to_fe(&G.Y, &curve->gy, f);
  G.Z = f->one;
  *r = G;
  for (i = nbits; i-- > 0;) {
    Jac with;
    const uint8_t mask = (uint8_t)(0 - bit(&sum, i));
    uint8_t* to = (uint8_t*)r;
    const uint8_t* from = (const uint8_t*)&with;
    jac_double(r, r, f);
    memset(&with, 0, sizeof(with));
    jac_add(&with, r, &G, f);
    for (j = 0; j < sizeof(with); ++j) to[j] = (uint8_t)((to[j] & ~mask) | (from[j] & mask));
  }
  wipe(&sum, sizeof(sum));
}

static int in_range(const nc_bigint* a, const nc_bigint* n) {
  return !nc_bi_is_zero(a) && nc_bi_cmp(a, n) < 0;
}

static const uint8_t kOidP256[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07};
static const uint8_t kOidP384[] = {0x2B, 0x81, 0x04, 0x00, 0x22};
static const uint8_t kOidEcKey[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01};

static const nc_ec_curve* curve_of(const uint8_t* b, const uint8_t* e) {
  const size_t n = (size_t)(e - b);
  if (n == sizeof(kOidP256) && memcmp(b, kOidP256, n) == 0) return nc_curve_p256();
  if (n == sizeof(kOidP384) && memcmp(b, kOidP384, n) == 0) return nc_curve_p384();
  return NULL;
}

int nc_ec_parse_privkey_der(nc_ec_privkey* key, const uint8_t* der, size_t len) {
  nc_der_reader r, in;
  const uint8_t *b, *e, *d = NULL, *d_end = NULL;
  const nc_ec_curve* curve = NULL;
  nc_bigint v;
  uint8_t tag;
  int ok;
  memset(key, 0, sizeof(*key));
  nc_der_reader_init(&r, der, len);
  if (nc_der_read(&r, &b, &e) != NC_ASN1_SEQUENCE) return -1;
  nc_der_reader_init(&in, b, (size_t)(e - b));
  if (nc_der_read(&in, &b, &e) != NC_ASN1_INTEGER) return -1; /* version */
  tag = nc_der_read(&in, &b, &e);
  if (tag == NC_ASN1_SEQUENCE) { /* PKCS#8: the algorithm, then the key */
    nc_der_reader alg;
    nc_der_reader_init(&alg, b, (size_t)(e - b));
    if (nc_der_read(&alg, &b, &e) != NC_ASN1_OID || (size_t)(e - b) != sizeof(kOidEcKey) ||
        memcmp(b, kOidEcKey, sizeof(kOidEcKey)) != 0)
      return -1;
    if (nc_der_read(&alg, &b, &e) != NC_ASN1_OID || !(curve = curve_of(b, e))) return -1;
    if (nc_der_read(&in, &b, &e) != NC_ASN1_OCTET_STRING) return -1;
    nc_der_reader_init(&r, b, (size_t)(e - b));
    if (nc_der_read(&r, &b, &e) != NC_ASN1_SEQUENCE) return -1;
    nc_der_reader_init(&in, b, (size_t)(e - b));
    if (nc_der_read(&in, &b, &e) != NC_ASN1_INTEGER) return -1;
    tag = nc_der_read(&in, &b, &e);
  }
  if (tag != NC_ASN1_OCTET_STRING) return -1;
  d = b;
  d_end = e;
  if (!curve) { /* [0] parameters */
    if (nc_der_read(&in, &b, &e) != 0xA0) return -1;
    nc_der_reader_init(&r, b, (size_t)(e - b));
    if (nc_der_read(&r, &b, &e) != NC_ASN1_OID || !(curve = curve_of(b, e))) return -1;
  }
  while (d < d_end && *d == 0) ++d;
  if ((size_t)(d_end - d) > curve->field_bytes) return -1;
  nc_bi_from_bytes(&v, d, (size_t)(d_end - d));
  ok = in_range(&v, &curve->n) && nc_bi_to_bytes(&v, key->d, curve->field_bytes) > 0;
  wipe(&v, sizeof(v));
  if (!ok) {
    wipe(key, sizeof(*key));
    return -1;
  }
  key->curve = curve;
  key->valid = 1;
  return 0;
}

size_t nc_ec_public_point(const nc_ec_privkey* key, uint8_t out[97]) {
  nc_bigint d, z, zi, v;
  field f;
  fe i, t;
  Jac P;
  size_t fb;
  if (!key || !key->valid) return 0;
  fb = key->curve->field_bytes;
  field_init(&f, key->curve);
  nc_bi_from_bytes(&d, key->d, fb);
  jac_mul_base(&P, &d, key->curve, &f);
  wipe(&d, sizeof(d));
  from_fe(&z, &P.Z, &f);
  if (nc_bi_is_zero(&z)) return 0;
  minv(&zi, &z, &key->curve->p);
  to_fe(&i, &zi, &f);
  fmul(&t, &i, &i, &f);
  fmul(&P.X, &P.X, &t, &f);
  fmul(&t, &t, &i, &f);
  fmul(&P.Y, &P.Y, &t, &f);
  out[0] = 0x04;
  from_fe(&v, &P.X, &f);
  if (nc_bi_to_bytes(&v, out + 1, fb) < 0) return 0;
  from_fe(&v, &P.Y, &f);
  if (nc_bi_to_bytes(&v, out + 1 + fb, fb) < 0) return 0;
  return 2 * fb + 1;
}

/* The generator of RFC 6979: numbers from the key and the hash. */
typedef struct {
  nc_prf prf;
  size_t n;
  uint8_t k[64], v[64];
} drbg;

static void drbg_mix(drbg* g, uint8_t which, const uint8_t* seed, size_t len) {
  uint8_t in[64 + 1 + 96];
  memcpy(in, g->v, g->n);
  in[g->n] = which;
  if (len) memcpy(in + g->n + 1, seed, len);
  nc_hmac(g->prf, g->k, g->n, in, g->n + 1 + len, g->k);
  nc_hmac(g->prf, g->k, g->n, g->v, g->n, g->v);
  wipe(in, sizeof(in));
}

static void drbg_scalar(drbg* g, const nc_ec_curve* curve, nc_bigint* out) {
  uint8_t t[128];
  for (;;) {
    size_t n = 0;
    while (n < curve->field_bytes) {
      nc_hmac(g->prf, g->k, g->n, g->v, g->n, g->v);
      memcpy(t + n, g->v, g->n);
      n += g->n;
    }
    nc_bi_from_bytes(out, t, curve->field_bytes);
    if (in_range(out, &curve->n)) break;
    drbg_mix(g, 0, NULL, 0);
  }
  wipe(t, sizeof(t));
}

int nc_ecdsa_sign(const nc_ec_privkey* key, const uint8_t* hash, size_t hash_len,
                  uint8_t r_out[48], uint8_t s_out[48]) {
  const nc_ec_curve* c;
  nc_bigint d, z, k, b, r, s, t;
  uint8_t seed[96];
  drbg g;
  field f;
  size_t fb;
  int ok = 0, tries;
  if (!key || !key->valid) return 0;
  c = key->curve;
  fb = c->field_bytes;
  g.prf = hash_len == 32 ? NC_PRF_SHA256 : hash_len == 48 ? NC_PRF_SHA384 : NC_PRF_SHA512;
  if (hash_len != 32 && hash_len != 48 && hash_len != 64) return 0;
  g.n = hash_len;
  leftmost_bits(&z, hash, hash_len, &c->n);
  mod_m(&z, &z, &c->n);
  memcpy(seed, key->d, fb);
  if (nc_bi_to_bytes(&z, seed + fb, fb) < 0) return 0;
  memset(g.v, 1, sizeof(g.v));
  memset(g.k, 0, sizeof(g.k));
  drbg_mix(&g, 0, seed, 2 * fb);
  drbg_mix(&g, 1, seed, 2 * fb);
  field_init(&f, c);
  nc_bi_from_bytes(&d, key->d, fb);
  for (tries = 0; tries < 8 && !ok; ++tries) {
    Jac R;
    drbg aside;
    drbg_scalar(&g, c, &k);
    /* A number to mask k and d with; it does not change the signature. */
    aside = g;
    drbg_mix(&aside, 2, seed, 2 * fb);
    drbg_scalar(&aside, c, &b);
    wipe(&aside, sizeof(aside));

    jac_mul_base(&R, &k, c, &f);
    wipe(&s, sizeof(s));
    if (jac_affine_x(&R, c, &f, &r)) {
      mod_m(&r, &r, &c->n);
      /* s = (z + r d) / k = (b z + r (b d)) / (b k) */
      mmul(&s, &b, &d, &c->n);
      mmul(&s, &s, &r, &c->n);
      mmul(&t, &b, &z, &c->n);
      madd(&s, &s, &t, &c->n);
      mmul(&t, &b, &k, &c->n);
      minv(&t, &t, &c->n);
      mmul(&s, &s, &t, &c->n);
      ok = !nc_bi_is_zero(&r) && !nc_bi_is_zero(&s) && nc_bi_to_bytes(&r, r_out, fb) > 0 &&
           nc_bi_to_bytes(&s, s_out, fb) > 0;
    }
    wipe(&R, sizeof(R));
    if (!ok) drbg_mix(&g, 0, NULL, 0);
  }
  wipe(seed, sizeof(seed));
  wipe(&g, sizeof(g));
  wipe(&d, sizeof(d));
  wipe(&k, sizeof(k));
  wipe(&b, sizeof(b));
  wipe(&t, sizeof(t));
  return ok;
}
