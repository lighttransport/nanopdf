/* SPDX-License-Identifier: Apache-2.0
 * PKCS#12 (PFX) parser: extract the private key + certificates from a .p12,
 * decrypting its SafeBags. Ported from the C++ nanopdf::pkcs12 reader. The MAC is
 * not verified. */

#include "ncrypto/nc_pkcs12.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ncrypto/nc_asn1.h"
#include "ncrypto/nc_bigint.h"
#include "ncrypto/nc_pbe.h"
#include "ncrypto/nc_rsa.h"
#include "ncrypto/nc_x509.h"

/* Context-specific constructed [0] EXPLICIT and [0] IMPLICIT primitive tags. */
#define TAG_CTX0_C 0xA0
#define TAG_CTX0_P 0x80

static const uint8_t OID_DATA[] = {0x2A, 0x86, 0x48, 0x86, 0xF7,
                                   0x0D, 0x01, 0x07, 0x01};
static const uint8_t OID_ENCRYPTED[] = {0x2A, 0x86, 0x48, 0x86, 0xF7,
                                        0x0D, 0x01, 0x07, 0x06};
static const uint8_t OID_KEYBAG[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D,
                                     0x01, 0x0C, 0x0A, 0x01, 0x01};
static const uint8_t OID_SHROUDED[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D,
                                       0x01, 0x0C, 0x0A, 0x01, 0x02};
static const uint8_t OID_CERTBAG[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D,
                                      0x01, 0x0C, 0x0A, 0x01, 0x03};

/* memset that is not optimized away. */
static void wipe(void* p, size_t n) {
  volatile uint8_t* b = (volatile uint8_t*)p;
  while (n--) *b++ = 0;
}

static int oid_is(const uint8_t* b, const uint8_t* e, const uint8_t* want,
                  size_t n) {
  return (size_t)(e - b) == n && memcmp(b, want, n) == 0;
}

static void reader_sub(nc_der_reader* r, const uint8_t* b, const uint8_t* e) {
  r->p = b;
  r->end = e;
  r->ok = 1;
}

/* Whether the certificate is for the private key. */
static int is_cert_of_key(const nc_pkcs12_bundle* bundle, const uint8_t* der, size_t len) {
  nc_x509_cert cert;
  uint8_t point[97];
  size_t n;
  if (nc_x509_parse(&cert, der, len) != 0) return 0;
  if (bundle->key.valid)
    return cert.key_type == NC_KEY_RSA && nc_bi_cmp(&cert.rsa_pub.n, &bundle->key.n) == 0;
  n = nc_ec_public_point(&bundle->ec, point);
  return cert.key_type == NC_KEY_EC && n && cert.ec_point_len == n &&
         memcmp(cert.ec_point, point, n) == 0;
}

/* Keep the first key that can be read from a PrivateKeyInfo. */
static void add_key(nc_pkcs12_bundle* out, const uint8_t* der, size_t len) {
  if (nc_rsa_parse_privkey_der(&out->key, der, len) != 0) {
    memset(&out->key, 0, sizeof(out->key));
    if (nc_ec_parse_privkey_der(&out->ec, der, len) != 0)
      memset(&out->ec, 0, sizeof(out->ec));
  }
}

static int has_key(const nc_pkcs12_bundle* b) { return b->key.valid || b->ec.valid; }

static int add_cert(nc_pkcs12_bundle* out, const uint8_t* b, const uint8_t* e) {
  size_t n;
  uint8_t* copy;
  if (out->cert_count >= NC_PKCS12_MAX_CERTS) return 0;
  if (e <= b) return 0;
  n = (size_t)(e - b);
  copy = (uint8_t*)malloc(n);
  if (!copy) return 0;
  memcpy(copy, b, n);
  out->certs[out->cert_count] = copy;
  out->cert_lens[out->cert_count] = n;
  out->cert_count++;
  return 1;
}

/* Parse a SafeContents (SEQUENCE OF SafeBag), collecting certs/key into @out. */
static void parse_safe_contents(const uint8_t* b, const uint8_t* e,
                                const char* pw, nc_pkcs12_bundle* out) {
  nc_der_reader sc, bags;
  const uint8_t *vb, *ve;

  nc_der_reader_init(&sc, b, (size_t)(e - b));
  if (nc_der_read(&sc, &vb, &ve) != NC_ASN1_SEQUENCE) return; /* SafeContents */
  reader_sub(&bags, vb, ve);

  while (bags.p < bags.end && bags.ok) {
    nc_der_reader bag, val;
    const uint8_t *bb, *be, *ob, *oe, *cb, *ce;
    if (nc_der_read(&bags, &bb, &be) != NC_ASN1_SEQUENCE) break; /* SafeBag */
    reader_sub(&bag, bb, be);
    if (nc_der_read(&bag, &ob, &oe) != NC_ASN1_OID) continue;    /* bagId */
    if (nc_der_read(&bag, &cb, &ce) != TAG_CTX0_C) continue;     /* [0] value */
    reader_sub(&val, cb, ce);

    if (oid_is(ob, oe, OID_CERTBAG, sizeof(OID_CERTBAG))) {
      /* CertBag ::= SEQUENCE { certId OID, certValue [0] OCTET STRING } */
      nc_der_reader cbag, cv;
      const uint8_t *xb, *xe;
      if (nc_der_read(&val, &xb, &xe) != NC_ASN1_SEQUENCE) continue;
      reader_sub(&cbag, xb, xe);
      nc_der_read(&cbag, &xb, &xe);                          /* certId OID */
      if (nc_der_read(&cbag, &xb, &xe) != TAG_CTX0_C) continue; /* [0] */
      reader_sub(&cv, xb, xe);
      if (nc_der_read(&cv, &xb, &xe) != NC_ASN1_OCTET_STRING) continue;
      add_cert(out, xb, xe);
    } else if (oid_is(ob, oe, OID_KEYBAG, sizeof(OID_KEYBAG))) {
      /* bagValue = PrivateKeyInfo (PKCS#8, plaintext) */
      if (!has_key(out)) add_key(out, cb, (size_t)(ce - cb));
    } else if (oid_is(ob, oe, OID_SHROUDED, sizeof(OID_SHROUDED))) {
      /* bagValue = EncryptedPrivateKeyInfo */
      if (!has_key(out) && out->decryptions++ < NC_PKCS12_MAX_DECRYPTIONS) {
        size_t enclen = (size_t)(ce - cb);
        uint8_t* p8 = (uint8_t*)malloc(enclen ? enclen : 1);
        if (p8) {
          const int n = nc_pbe_decrypt_pkcs8(cb, enclen, pw, p8, enclen);
          if (n > 0) add_key(out, p8, (size_t)n);
          wipe(p8, enclen);
          free(p8);
        }
      }
    }
  }
}

/* Parse one AuthenticatedSafe ContentInfo (data or encryptedData). */
static void parse_content_info(const uint8_t* b, const uint8_t* e,
                               const char* pw, nc_pkcs12_bundle* out) {
  nc_der_reader ci, c;
  const uint8_t *vb, *ve, *ob, *oe;

  nc_der_reader_init(&ci, b, (size_t)(e - b));
  if (nc_der_read(&ci, &vb, &ve) != NC_ASN1_SEQUENCE) return; /* ContentInfo */
  reader_sub(&c, vb, ve);
  if (nc_der_read(&c, &ob, &oe) != NC_ASN1_OID) return;       /* contentType */

  if (oid_is(ob, oe, OID_DATA, sizeof(OID_DATA))) {
    nc_der_reader c0;
    if (nc_der_read(&c, &vb, &ve) != TAG_CTX0_C) return;        /* [0] */
    reader_sub(&c0, vb, ve);
    if (nc_der_read(&c0, &vb, &ve) != NC_ASN1_OCTET_STRING) return;
    parse_safe_contents(vb, ve, pw, out);
  } else if (oid_is(ob, oe, OID_ENCRYPTED, sizeof(OID_ENCRYPTED))) {
    nc_der_reader c0, ed, eci;
    const uint8_t *xb, *xe, *ab, *ae;
    uint8_t* plain;
    int n;
    if (nc_der_read(&c, &vb, &ve) != TAG_CTX0_C) return;        /* [0] */
    reader_sub(&c0, vb, ve);
    if (nc_der_read(&c0, &vb, &ve) != NC_ASN1_SEQUENCE) return; /* EncryptedData */
    reader_sub(&ed, vb, ve);
    nc_der_read(&ed, &vb, &ve);                                 /* version */
    if (nc_der_read(&ed, &vb, &ve) != NC_ASN1_SEQUENCE) return; /* EncryptedContentInfo */
    reader_sub(&eci, vb, ve);
    nc_der_read(&eci, &xb, &xe);                                /* contentType */
    if (nc_der_read(&eci, &ab, &ae) != NC_ASN1_SEQUENCE) return; /* contentEncAlg */
    if (nc_der_read(&eci, &xb, &xe) != TAG_CTX0_P) return;      /* [0] encryptedContent */
    {
      size_t enclen = (size_t)(xe - xb);
      if (out->decryptions++ >= NC_PKCS12_MAX_DECRYPTIONS) return;
      plain = (uint8_t*)malloc(enclen ? enclen : 1);
      if (!plain) return;
      n = nc_pbe_decrypt(ab, (size_t)(ae - ab), xb, enclen, pw, plain, enclen);
      if (n > 0)
        parse_safe_contents(plain, plain + n, pw, out);
      free(plain);
    }
  }
}

int nc_pkcs12_parse(nc_pkcs12_bundle* bundle, const uint8_t* data, size_t len,
                    const char* password) {
  nc_der_reader top, pfx, as, a0, authsafe, cis;
  const uint8_t *vb, *ve, *ob, *oe;
  int i;

  if (!bundle) return -1;
  memset(bundle, 0, sizeof(*bundle));
  if (!data || len == 0) {
    snprintf(bundle->error, sizeof(bundle->error), "empty input");
    return -1;
  }

  nc_der_reader_init(&top, data, len);
  if (nc_der_read(&top, &vb, &ve) != NC_ASN1_SEQUENCE) {
    snprintf(bundle->error, sizeof(bundle->error), "not a PFX SEQUENCE");
    return -1;
  }
  reader_sub(&pfx, vb, ve);
  nc_der_read(&pfx, &vb, &ve); /* version INTEGER */

  /* authSafe ContentInfo: SEQUENCE { OID(data), [0] OCTET STRING(AuthSafe) } */
  if (nc_der_read(&pfx, &vb, &ve) != NC_ASN1_SEQUENCE) {
    snprintf(bundle->error, sizeof(bundle->error), "no authSafe");
    return -1;
  }
  reader_sub(&as, vb, ve);
  if (nc_der_read(&as, &ob, &oe) != NC_ASN1_OID) {
    snprintf(bundle->error, sizeof(bundle->error), "bad authSafe");
    return -1;
  }
  if (nc_der_read(&as, &vb, &ve) != TAG_CTX0_C) {
    snprintf(bundle->error, sizeof(bundle->error), "no authSafe content");
    return -1;
  }
  reader_sub(&a0, vb, ve);
  if (nc_der_read(&a0, &vb, &ve) != NC_ASN1_OCTET_STRING) {
    snprintf(bundle->error, sizeof(bundle->error), "authSafe not OCTET STRING");
    return -1;
  }

  /* AuthenticatedSafe ::= SEQUENCE OF ContentInfo */
  nc_der_reader_init(&authsafe, vb, (size_t)(ve - vb));
  if (nc_der_read(&authsafe, &vb, &ve) != NC_ASN1_SEQUENCE) {
    snprintf(bundle->error, sizeof(bundle->error), "bad AuthenticatedSafe");
    return -1;
  }
  reader_sub(&cis, vb, ve);
  while (cis.p < cis.end && cis.ok) {
    const uint8_t* start = cis.p;
    const uint8_t *cb, *ce;
    if (nc_der_read(&cis, &cb, &ce) != NC_ASN1_SEQUENCE) break; /* ContentInfo */
    parse_content_info(start, cis.p, password, bundle);
  }

  if (!has_key(bundle)) {
    snprintf(bundle->error, sizeof(bundle->error),
             "no decryptable private key (wrong password or unsupported PBE)");
    nc_pkcs12_bundle_free(bundle);
    return -1;
  }

  /* Put the cert whose public key matches the private key first. */
  for (i = 0; i < bundle->cert_count; ++i) {
    if (is_cert_of_key(bundle, bundle->certs[i], bundle->cert_lens[i])) {
      if (i != 0) {
        uint8_t* tc = bundle->certs[0];
        size_t tl = bundle->cert_lens[0];
        bundle->certs[0] = bundle->certs[i];
        bundle->cert_lens[0] = bundle->cert_lens[i];
        bundle->certs[i] = tc;
        bundle->cert_lens[i] = tl;
      }
      break;
    }
  }

  bundle->ok = 1;
  return 0;
}

void nc_pkcs12_bundle_free(nc_pkcs12_bundle* bundle) {
  int i;
  if (!bundle) return;
  for (i = 0; i < bundle->cert_count; ++i) {
    free(bundle->certs[i]);
    bundle->certs[i] = NULL;
    bundle->cert_lens[i] = 0;
  }
  bundle->cert_count = 0;
}
