/* SPDX-License-Identifier: Apache-2.0
 * CMS / PKCS#7 SignedData (detached, signed attributes, optional RFC 3161
 * timestamp): sign with RSA or ECDSA, verify what is common. */
#include "ncrypto/nc_cms.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ncrypto/nc_hash.h"
#include "ncrypto/nc_revocation.h"
#include "ncrypto/nc_x509.h"

/* ---- OIDs ----------------------------------------------------------------- */
#define OID_SIGNED_DATA "1.2.840.113549.1.7.2"
#define OID_DATA "1.2.840.113549.1.7.1"
#define OID_SHA256 "2.16.840.1.101.3.4.2.1"
#define OID_SHA384 "2.16.840.1.101.3.4.2.2"
#define OID_RSA_ENCRYPTION "1.2.840.113549.1.1.1"
#define OID_ECDSA_SHA256 "1.2.840.10045.4.3.2"
#define OID_ECDSA_SHA384 "1.2.840.10045.4.3.3"
#define OID_CONTENT_TYPE "1.2.840.113549.1.9.3"
#define OID_MESSAGE_DIGEST "1.2.840.113549.1.9.4"
#define OID_SIGNING_TIME "1.2.840.113549.1.9.5"
#define OID_TIMESTAMP_TOKEN "1.2.840.113549.1.9.16.2.14"

/* DER tags not in the public header. */
#define TAG_CONTEXT0_C 0xA0
#define TAG_CONTEXT1_C 0xA1

/* ---- small DER walk helpers ----------------------------------------------- */

/* Append SEQUENCE wrapping @content. */
static void wrap_seq(nc_buf* out, const nc_buf* content) {
  nc_der_tlv(out, NC_ASN1_SEQUENCE, content->data, content->len);
}

/* AlgorithmIdentifier ::= SEQUENCE { OID, NULL }. */
static void algorithm_id(nc_buf* out, const char* oid) {
  nc_buf c;
  nc_buf_init(&c);
  nc_der_oid(&c, oid);
  nc_der_null(&c);
  wrap_seq(out, &c);
  if (c.err) out->err = 1;
  nc_buf_free(&c);
}

/* The same without parameters, as for ECDSA. */
static void algorithm_id_only(nc_buf* out, const char* oid) {
  nc_buf c;
  nc_buf_init(&c);
  nc_der_oid(&c, oid);
  wrap_seq(out, &c);
  if (c.err) out->err = 1;
  nc_buf_free(&c);
}

/* Attribute ::= SEQUENCE { attrType OID, attrValues SET OF value }. @value is a
 * full TLV. */
static void attribute(nc_buf* out, const char* oid, const uint8_t* value,
                      size_t value_len) {
  nc_buf set, seq;
  nc_buf_init(&set);
  nc_der_tlv(&set, NC_ASN1_SET, value, value_len);
  nc_buf_init(&seq);
  nc_der_oid(&seq, oid);
  nc_buf_put(&seq, set.data, set.len);
  wrap_seq(out, &seq);
  if (set.err || seq.err) out->err = 1;
  nc_buf_free(&set);
  nc_buf_free(&seq);
}

/* Lexicographic comparison matching std::vector<uint8_t> ordering: compare up
 * to min length, then shorter < longer. */
static int lex_less(const uint8_t* a, size_t an, const uint8_t* b, size_t bn) {
  size_t n = an < bn ? an : bn;
  int c = memcmp(a, b, n);
  if (c != 0) return c < 0;
  return an < bn;
}

/* ---- minimal cert walk: issuer Name DER + serialNumber INTEGER body ------- */
typedef struct {
  const uint8_t* issuer;
  size_t issuer_len; /* full DER of issuer Name (tag..value) */
  const uint8_t* serial;
  size_t serial_len; /* serialNumber INTEGER body (no tag/len) */
  int valid;
} cert_info;

static cert_info parse_cert_info(const uint8_t* der, size_t len) {
  cert_info info;
  nc_der_reader top, c, tbs;
  const uint8_t *vb, *ve, *tvb, *tve;
  uint8_t t;
  memset(&info, 0, sizeof(info));

  nc_der_reader_init(&top, der, len);
  if (nc_der_read(&top, &vb, &ve) != NC_ASN1_SEQUENCE) return info; /* Cert */
  nc_der_reader_init(&c, vb, (size_t)(ve - vb));
  if (nc_der_read(&c, &vb, &ve) != NC_ASN1_SEQUENCE) return info; /* TBS */
  nc_der_reader_init(&tbs, vb, (size_t)(ve - vb));

  t = nc_der_read(&tbs, &tvb, &tve);
  if (t == TAG_CONTEXT0_C) t = nc_der_read(&tbs, &tvb, &tve); /* [0] version */
  if (!tbs.ok || t != NC_ASN1_INTEGER) return info;
  info.serial = tvb;
  info.serial_len = (size_t)(tve - tvb);
  /* signature AlgorithmIdentifier -- skip */
  if (nc_der_read(&tbs, &tvb, &tve) != NC_ASN1_SEQUENCE) return info;
  /* issuer Name: capture full DER (tag..value) */
  {
    const uint8_t* issuer_start = tbs.p;
    if (nc_der_read(&tbs, &tvb, &tve) != NC_ASN1_SEQUENCE) return info;
    info.issuer = issuer_start;
    info.issuer_len = (size_t)(tve - issuer_start);
  }
  info.valid = tbs.ok;
  return info;
}

/* ---- build ---------------------------------------------------------------- */
/* Exactly one of @key and @ec is given. */
static int build_signed_data(nc_buf* out, const uint8_t* content,
                             size_t content_len, const uint8_t* signer_cert,
                             size_t signer_cert_len,
                             const uint8_t* const* chain,
                             const size_t* chain_lens, int chain_n,
                             const nc_rsa_privkey* key, const nc_ec_privkey* ec,
                             const char* signing_time_utc, nc_tsa_cb tsa,
                             void* tsa_user) {
  cert_info ci;
  /* SHA-384 is what fits P-384. */
  const int sha384 = ec && ec->valid && ec->curve->field_bytes == 48;
  const size_t md_len = sha384 ? NC_SHA384_LEN : NC_SHA256_LEN;
  const char* digest_oid = sha384 ? OID_SHA384 : OID_SHA256;
  uint8_t md[NC_SHA384_LEN];
  nc_buf a_ct, a_st, a_md;        /* the three signed attributes */
  uint8_t md_octet[2 + NC_SHA384_LEN];
  const uint8_t* attr_ptr[3];
  size_t attr_len[3];
  int order[3] = {0, 1, 2};
  nc_buf signed_attrs_set;        /* 0x31 ... sorted (to be signed) */
  uint8_t sa_hash[NC_SHA384_LEN];
  uint8_t signature[1024];
  int sig_len;
  nc_buf signer_info, signer_items, sid, signed_attrs_ctx;
  nc_buf certificates, encap, signed_data, digest_algs;
  int i, j, rc = 0;

  if (!out || (ec ? !ec->valid : !key || !key->valid)) return 1;
  ci = parse_cert_info(signer_cert, signer_cert_len);
  if (!ci.valid) return 1;

  /* messageDigest */
  if (sha384)
    nc_sha384(content, content_len, md);
  else
    nc_sha256(content, content_len, md);

  /* contentType: value is the id-data OID TLV */
  nc_buf_init(&a_ct);
  {
    nc_buf oidtlv;
    nc_buf_init(&oidtlv);
    nc_der_oid(&oidtlv, OID_DATA);
    attribute(&a_ct, OID_CONTENT_TYPE, oidtlv.data, oidtlv.len);
    if (oidtlv.err) a_ct.err = 1;
    nc_buf_free(&oidtlv);
  }

  /* signingTime: value is a UTCTime TLV */
  nc_buf_init(&a_st);
  {
    nc_buf utc;
    nc_buf_init(&utc);
    nc_der_utctime(&utc, signing_time_utc);
    attribute(&a_st, OID_SIGNING_TIME, utc.data, utc.len);
    if (utc.err) a_st.err = 1;
    nc_buf_free(&utc);
  }

  /* messageDigest: value is an OCTET STRING TLV of md */
  nc_buf_init(&a_md);
  md_octet[0] = NC_ASN1_OCTET_STRING;
  md_octet[1] = (uint8_t)md_len;
  memcpy(md_octet + 2, md, md_len);
  attribute(&a_md, OID_MESSAGE_DIGEST, md_octet, 2 + md_len);

  attr_ptr[0] = a_ct.data;
  attr_len[0] = a_ct.len;
  attr_ptr[1] = a_st.data;
  attr_len[1] = a_st.len;
  attr_ptr[2] = a_md.data;
  attr_len[2] = a_md.len;

  /* DER SET OF: sort members by encoding (lexicographic). */
  for (i = 0; i < 3; ++i) {
    for (j = i + 1; j < 3; ++j) {
      if (lex_less(attr_ptr[order[j]], attr_len[order[j]], attr_ptr[order[i]],
                   attr_len[order[i]])) {
        int tmp = order[i];
        order[i] = order[j];
        order[j] = tmp;
      }
    }
  }

  nc_buf_init(&signed_attrs_set);
  {
    nc_buf body;
    nc_buf_init(&body);
    for (i = 0; i < 3; ++i)
      nc_buf_put(&body, attr_ptr[order[i]], attr_len[order[i]]);
    nc_der_tlv(&signed_attrs_set, NC_ASN1_SET, body.data, body.len);
    if (body.err) signed_attrs_set.err = 1;
    nc_buf_free(&body);
  }

  /* Sign the digest of signed_attrs_set. */
  if (sha384)
    nc_sha384(signed_attrs_set.data, signed_attrs_set.len, sa_hash);
  else
    nc_sha256(signed_attrs_set.data, signed_attrs_set.len, sa_hash);
  if (ec) {
    uint8_t r[48], s[48];
    sig_len = 0;
    if (nc_ecdsa_sign(ec, sa_hash, md_len, r, s)) {
      nc_buf body, seq; /* ECDSA-Sig-Value ::= SEQUENCE { r, s } */
      nc_buf_init(&body);
      nc_buf_init(&seq);
      nc_der_integer(&body, r, ec->curve->field_bytes);
      nc_der_integer(&body, s, ec->curve->field_bytes);
      wrap_seq(&seq, &body);
      if (!body.err && !seq.err && seq.len <= sizeof(signature)) {
        memcpy(signature, seq.data, seq.len);
        sig_len = (int)seq.len;
      }
      nc_buf_free(&body);
      nc_buf_free(&seq);
    }
  } else {
    sig_len = nc_rsa_sign_sha256(key, sa_hash, signature);
  }
  if (sig_len <= 0) {
    rc = 1;
    goto cleanup;
  }

  /* [0] IMPLICIT signedAttrs: same sorted SET body, tag 0xA0. */
  nc_buf_init(&signed_attrs_ctx);
  nc_buf_put(&signed_attrs_ctx, signed_attrs_set.data, signed_attrs_set.len);
  if (signed_attrs_ctx.len > 0) signed_attrs_ctx.data[0] = TAG_CONTEXT0_C;

  /* sid = IssuerAndSerialNumber ::= SEQUENCE { issuer Name, serialNumber }. */
  nc_buf_init(&sid);
  {
    nc_buf body;
    nc_buf_init(&body);
    nc_buf_put(&body, ci.issuer, ci.issuer_len);
    nc_der_integer(&body, ci.serial, ci.serial_len);
    wrap_seq(&sid, &body);
    if (body.err) sid.err = 1;
    nc_buf_free(&body);
  }

  /* SignerInfo items. */
  nc_buf_init(&signer_items);
  nc_der_uint(&signer_items, 1);                         /* version */
  nc_buf_put(&signer_items, sid.data, sid.len);          /* sid */
  algorithm_id(&signer_items, digest_oid);               /* digestAlgorithm */
  nc_buf_put(&signer_items, signed_attrs_ctx.data,
             signed_attrs_ctx.len);                      /* [0] signedAttrs */
  if (ec)                                                /* signatureAlgorithm */
    algorithm_id_only(&signer_items, sha384 ? OID_ECDSA_SHA384 : OID_ECDSA_SHA256);
  else
    algorithm_id(&signer_items, OID_RSA_ENCRYPTION);
  nc_der_octet_string(&signer_items, signature, (size_t)sig_len); /* signature */

  if (tsa) {
    nc_buf token;
    nc_buf_init(&token);
    if (tsa(signature, (size_t)sig_len, &token, tsa_user) == 0 &&
        token.len > 0) {
      /* [1] unsignedAttrs: SET OF Attribute, but the C++ embeds a single
       * Attribute wrapped as a context [1] constructed value. */
      nc_buf set, attr;
      nc_buf_init(&set);
      nc_der_tlv(&set, NC_ASN1_SET, token.data, token.len);
      nc_buf_init(&attr);
      nc_der_oid(&attr, OID_TIMESTAMP_TOKEN);
      nc_buf_put(&attr, set.data, set.len);
      {
        nc_buf attr_seq;
        nc_buf_init(&attr_seq);
        wrap_seq(&attr_seq, &attr);
        nc_der_tlv(&signer_items, TAG_CONTEXT1_C, attr_seq.data, attr_seq.len);
        if (attr_seq.err) signer_items.err = 1;
        nc_buf_free(&attr_seq);
      }
      if (set.err || attr.err) signer_items.err = 1;
      nc_buf_free(&set);
      nc_buf_free(&attr);
    }
    nc_buf_free(&token);
  }

  nc_buf_init(&signer_info);
  wrap_seq(&signer_info, &signer_items);

  /* certificates [0] IMPLICIT: signer first, then chain. */
  nc_buf_init(&certificates);
  {
    nc_buf blob;
    nc_buf_init(&blob);
    nc_buf_put(&blob, signer_cert, signer_cert_len);
    for (i = 0; i < chain_n; ++i)
      nc_buf_put(&blob, chain[i], chain_lens[i]);
    nc_der_tlv(&certificates, TAG_CONTEXT0_C, blob.data, blob.len);
    if (blob.err) certificates.err = 1;
    nc_buf_free(&blob);
  }

  /* encapContentInfo: detached -> SEQUENCE { id-data }. */
  nc_buf_init(&encap);
  {
    nc_buf body;
    nc_buf_init(&body);
    nc_der_oid(&body, OID_DATA);
    wrap_seq(&encap, &body);
    if (body.err) encap.err = 1;
    nc_buf_free(&body);
  }

  /* digestAlgorithms SET OF AlgorithmIdentifier. */
  nc_buf_init(&digest_algs);
  {
    nc_buf body;
    nc_buf_init(&body);
    algorithm_id(&body, digest_oid);
    nc_der_tlv(&digest_algs, NC_ASN1_SET, body.data, body.len);
    if (body.err) digest_algs.err = 1;
    nc_buf_free(&body);
  }

  /* SignedData. */
  nc_buf_init(&signed_data);
  {
    nc_buf body, sis;
    nc_buf_init(&body);
    nc_der_uint(&body, 1);                              /* version */
    nc_buf_put(&body, digest_algs.data, digest_algs.len);
    nc_buf_put(&body, encap.data, encap.len);
    nc_buf_put(&body, certificates.data, certificates.len);
    nc_buf_init(&sis);                                  /* signerInfos SET */
    nc_der_tlv(&sis, NC_ASN1_SET, signer_info.data, signer_info.len);
    nc_buf_put(&body, sis.data, sis.len);
    wrap_seq(&signed_data, &body);
    if (body.err || sis.err) signed_data.err = 1;
    nc_buf_free(&body);
    nc_buf_free(&sis);
  }

  /* ContentInfo: SEQUENCE { signedData OID, [0] EXPLICIT SignedData }. */
  {
    nc_buf body, expl;
    nc_buf_init(&body);
    nc_der_oid(&body, OID_SIGNED_DATA);
    nc_buf_init(&expl);
    nc_der_tlv(&expl, TAG_CONTEXT0_C, signed_data.data, signed_data.len);
    nc_buf_put(&body, expl.data, expl.len);
    wrap_seq(out, &body);
    if (body.err || expl.err) out->err = 1;
    nc_buf_free(&body);
    nc_buf_free(&expl);
  }

  if (a_ct.err || a_st.err || a_md.err || signed_attrs_set.err ||
      signed_attrs_ctx.err || sid.err || signer_items.err || signer_info.err ||
      certificates.err || encap.err || digest_algs.err || signed_data.err ||
      out->err)
    rc = 1;

  nc_buf_free(&signed_attrs_ctx);
  nc_buf_free(&sid);
  nc_buf_free(&signer_items);
  nc_buf_free(&signer_info);
  nc_buf_free(&certificates);
  nc_buf_free(&encap);
  nc_buf_free(&digest_algs);
  nc_buf_free(&signed_data);

cleanup:
  nc_buf_free(&a_ct);
  nc_buf_free(&a_st);
  nc_buf_free(&a_md);
  nc_buf_free(&signed_attrs_set);
  return rc;
}

int nc_cms_build_signed_data(nc_buf* out, const uint8_t* content, size_t content_len,
                             const uint8_t* signer_cert, size_t signer_cert_len,
                             const uint8_t* const* chain, const size_t* chain_lens,
                             int chain_n, const nc_rsa_privkey* key,
                             const char* signing_time_utc, nc_tsa_cb tsa, void* tsa_user) {
  return build_signed_data(out, content, content_len, signer_cert, signer_cert_len, chain,
                           chain_lens, chain_n, key, NULL, signing_time_utc, tsa, tsa_user);
}

int nc_cms_build_signed_data_ec(nc_buf* out, const uint8_t* content, size_t content_len,
                                const uint8_t* signer_cert, size_t signer_cert_len,
                                const uint8_t* const* chain, const size_t* chain_lens,
                                int chain_n, const nc_ec_privkey* key,
                                const char* signing_time_utc, nc_tsa_cb tsa,
                                void* tsa_user) {
  if (!key) return 1;
  return build_signed_data(out, content, content_len, signer_cert, signer_cert_len, chain,
                           chain_lens, chain_n, NULL, key, signing_time_utc, tsa, tsa_user);
}

/* ---- verify --------------------------------------------------------------- */

static const uint8_t kOidSignedData[] = {0x2A, 0x86, 0x48, 0x86, 0xF7,
                                         0x0D, 0x01, 0x07, 0x02};
static const uint8_t kOidData[] = {0x2A, 0x86, 0x48, 0x86, 0xF7,
                                   0x0D, 0x01, 0x07, 0x01};
static const uint8_t kOidTstInfo[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D,
                                      0x01, 0x09, 0x10, 0x01, 0x04};
static const uint8_t kOidContentType[] = {0x2A, 0x86, 0x48, 0x86, 0xF7,
                                          0x0D, 0x01, 0x09, 0x03};
static const uint8_t kOidMessageDigest[] = {0x2A, 0x86, 0x48, 0x86, 0xF7,
                                            0x0D, 0x01, 0x09, 0x04};
static const uint8_t kOidSigningTime[] = {0x2A, 0x86, 0x48, 0x86, 0xF7,
                                          0x0D, 0x01, 0x09, 0x05};
static const uint8_t kOidTimestampToken[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D,
                                             0x01, 0x09, 0x10, 0x02, 0x0E};
static const uint8_t kOidAdobeRevocation[] = {0x2A, 0x86, 0x48, 0x86, 0xF7,
                                              0x2F, 0x01, 0x01, 0x08};
static const uint8_t kOidOcspResponse[] = {0x2B, 0x06, 0x01, 0x05, 0x05,
                                           0x07, 0x10, 0x02};
static const uint8_t kOidSha1[] = {0x2B, 0x0E, 0x03, 0x02, 0x1A};
static const uint8_t kOidSha2[] = {0x60, 0x86, 0x48, 0x01,
                                   0x65, 0x03, 0x04, 0x02}; /* then 1, 2, 3 */

/* A piece of the message. */
typedef struct {
  const uint8_t* p;
  size_t n;
} span;

static int span_is(span s, const uint8_t* q, size_t n) {
  return s.n == n && n > 0 && memcmp(s.p, q, n) == 0;
}
#define SPAN_IS(s, arr) span_is((s), (arr), sizeof(arr))

/* The value of the next element, which must have @tag. */
static int next_is(nc_der_reader* r, uint8_t tag, span* value) {
  const uint8_t *b, *e;
  if (r->p >= r->end || *r->p != tag || nc_der_read(r, &b, &e) != tag || !r->ok)
    return 0;
  value->p = b;
  value->n = (size_t)(e - b);
  return 1;
}

static nc_der_reader enter(span s) {
  nc_der_reader r;
  nc_der_reader_init(&r, s.p, s.n);
  return r;
}

/* Copy the element at *@p, giving indefinite lengths (BER) their real ones.
 * Elements without any are copied as they are. Returns 0 if it is malformed;
 * *@changed tells whether the copy differs. */
static int copy_definite(const uint8_t** p, const uint8_t* end, nc_buf* out,
                         int* changed, int depth) {
  const uint8_t* start = *p;
  const uint8_t* q = start;
  uint8_t tag;
  size_t len = 0;
  int indefinite = 0, inner = 0, ok = 1;
  nc_buf body;
  if (depth > 40 || end - q < 2) return 0;
  tag = *q++;
  if ((tag & 0x1f) == 0x1f) return 0;
  if (*q < 0x80) {
    len = *q++;
  } else if (*q == 0x80) {
    if (!(tag & 0x20)) return 0;
    indefinite = 1;
    ++q;
  } else {
    int n = *q++ & 0x7f;
    if (n > 4 || end - q < n) return 0;
    while (n-- > 0) len = len << 8 | *q++;
  }
  if (!indefinite) {
    if ((size_t)(end - q) < len) return 0;
    end = q + len;
  }
  if (!(tag & 0x20)) {
    nc_buf_put(out, start, (size_t)(end - start));
    *p = end;
    return !out->err;
  }
  nc_buf_init(&body);
  for (;;) {
    if (indefinite) {
      if (end - q < 2) {
        ok = 0;
        break;
      }
      if (q[0] == 0 && q[1] == 0) {
        q += 2;
        break;
      }
    } else if (q == end) {
      break;
    }
    if (!copy_definite(&q, end, &body, &inner, depth + 1)) {
      ok = 0;
      break;
    }
  }
  if (ok && (indefinite || inner)) {
    nc_der_tlv(out, tag, body.data, body.len);
    *changed = 1;
  } else if (ok) {
    nc_buf_put(out, start, (size_t)(q - start));
  }
  ok = ok && !body.err && !out->err;
  nc_buf_free(&body);
  *p = q;
  return ok;
}

/* Digest length for the AlgorithmIdentifier value @alg; 0 if not supported. */
static size_t digest_of(span alg, char* name) {
  nc_der_reader r = enter(alg);
  span oid;
  if (!next_is(&r, NC_ASN1_OID, &oid)) return 0;
  if (SPAN_IS(oid, kOidSha1)) {
    strcpy(name, "SHA-1");
    return NC_SHA1_LEN;
  }
  if (oid.n != sizeof(kOidSha2) + 1 || memcmp(oid.p, kOidSha2, sizeof(kOidSha2)) != 0)
    return 0;
  switch (oid.p[sizeof(kOidSha2)]) {
    case 1: strcpy(name, "SHA-256"); return NC_SHA256_LEN;
    case 2: strcpy(name, "SHA-384"); return NC_SHA384_LEN;
    case 3: strcpy(name, "SHA-512"); return NC_SHA512_LEN;
    default: return 0;
  }
}

/* Digest of length @len over @a and @b. */
static void digest_spans(size_t len, span a, span b, uint8_t out[NC_SHA512_LEN]) {
  if (len == NC_SHA1_LEN) {
    nc_sha1_ctx c;
    nc_sha1_init(&c);
    if (a.n) nc_sha1_update(&c, a.p, a.n);
    if (b.n) nc_sha1_update(&c, b.p, b.n);
    nc_sha1_final(&c, out);
  } else if (len == NC_SHA256_LEN) {
    nc_sha256_ctx c;
    nc_sha256_init(&c);
    if (a.n) nc_sha256_update(&c, a.p, a.n);
    if (b.n) nc_sha256_update(&c, b.p, b.n);
    nc_sha256_final(&c, out);
  } else {
    nc_sha512_ctx c;
    if (len == NC_SHA384_LEN) nc_sha384_init(&c);
    else nc_sha512_init(&c);
    if (a.n) nc_sha512_update(&c, a.p, a.n);
    if (b.n) nc_sha512_update(&c, b.p, b.n);
    if (len == NC_SHA384_LEN) nc_sha384_final(&c, out);
    else nc_sha512_final(&c, out);
  }
}

/* The only value of attribute @oid in [attributes]: 1 if found, 0 if missing,
 * -1 if it is there more than once or malformed. @value is a full element. */
static int attribute_value(span attributes, const uint8_t* oid, size_t oid_len,
                           span* value) {
  nc_der_reader r = enter(attributes);
  int found = 0;
  while (r.p < r.end) {
    span a, id, set;
    nc_der_reader ar, sr;
    if (!next_is(&r, NC_ASN1_SEQUENCE, &a)) return -1;
    ar = enter(a);
    if (!next_is(&ar, NC_ASN1_OID, &id)) return -1;
    if (!span_is(id, oid, oid_len)) continue;
    if (found || !next_is(&ar, NC_ASN1_SET, &set)) return -1;
    sr = enter(set);
    nc_der_read(&sr, NULL, NULL);
    if (!sr.ok || sr.p != sr.end) return -1;
    *value = set;
    found = 1;
  }
  return found;
}

static void copy_text(char* out, size_t cap, span s) {
  size_t n = s.n < cap ? s.n : cap - 1;
  if (n) memcpy(out, s.p, n);
  out[n] = 0;
}

static int fail(nc_cms_verify_info* info, const char* why) {
  if (!info->error[0]) strcpy(info->error, why);
  return 0;
}

static int unsupported(nc_cms_verify_info* info, const char* why) {
  if (!info->error[0]) info->unsupported = 1; /* else known to be bad */
  return fail(info, why);
}

/* Is the TSTInfo @tst for the content? Reads its time as well. */
static int imprint_matches(nc_cms_verify_info* info, span tst, span a, span b) {
  nc_der_reader r = enter(tst), t, ir;
  span seq, skip, imprint, alg, want, when;
  uint8_t got[NC_SHA512_LEN];
  char name[16];
  size_t n;
  if (!next_is(&r, NC_ASN1_SEQUENCE, &seq)) return 0;
  t = enter(seq);
  if (!next_is(&t, NC_ASN1_INTEGER, &skip) || !next_is(&t, NC_ASN1_OID, &skip) ||
      !next_is(&t, NC_ASN1_SEQUENCE, &imprint) ||
      !next_is(&t, NC_ASN1_INTEGER, &skip) ||
      !next_is(&t, NC_ASN1_GENERALIZEDTIME, &when))
    return 0;
  copy_text(info->signing_time, sizeof(info->signing_time), when);
  ir = enter(imprint);
  if (!next_is(&ir, NC_ASN1_SEQUENCE, &alg) ||
      !next_is(&ir, NC_ASN1_OCTET_STRING, &want))
    return 0;
  n = digest_of(alg, name);
  if (!n) return unsupported(info, "digest algorithm not supported");
  if (n == NC_SHA1_LEN) info->weak = 1;
  digest_spans(n, a, b, got);
  return span_is(want, got, n);
}

/* Find the certificate that the SignerIdentifier @sid (a full element) names. */
static int find_signer(span certificates, span sid, nc_x509_cert* cert, span* der) {
  nc_der_reader r = enter(certificates), s = enter(sid);
  span id, issuer = {NULL, 0}, serial = {NULL, 0}, key_id = {NULL, 0};
  if (next_is(&s, NC_ASN1_SEQUENCE, &id)) {
    nc_der_reader i = enter(id);
    span name;
    issuer.p = i.p;
    if (!next_is(&i, NC_ASN1_SEQUENCE, &name)) return 0;
    issuer.n = (size_t)(i.p - issuer.p);
    if (!next_is(&i, NC_ASN1_INTEGER, &serial)) return 0;
  } else {
    s = enter(sid);
    if (!next_is(&s, 0x80, &key_id)) return 0; /* [0] subjectKeyIdentifier */
  }
  while (r.p < r.end) {
    const uint8_t* start = r.p;
    uint8_t tag = nc_der_read(&r, NULL, NULL);
    if (!r.ok) return 0;
    if (tag != NC_ASN1_SEQUENCE) continue; /* other kinds of certificates */
    der->p = start;
    der->n = (size_t)(r.p - start);
    if (nc_x509_parse(cert, der->p, der->n) != 0) continue;
    if (key_id.n ? span_is(key_id, cert->key_id, cert->key_id_len)
                 : span_is(issuer, cert->issuer, cert->issuer_len) &&
                       span_is(serial, cert->serial, cert->serial_len))
      return 1;
  }
  return 0;
}

static const char kOwnContent[] =
    "signatures of something other than the content are not supported";

/* What checking trust needs of a signature. */
typedef struct {
  span certificates;
  span signer;    /* its certificate */
  span signature; /* the value */
  span token;     /* the timestamp in it */
  span lists;     /* revocation lists and the like */
  span adobe;     /* Adobe's signed attribute with them */
} cms_parts;

static int verify_der(nc_cms_verify_info* info, span cms, span a, span b,
                      uint8_t* cert_out, size_t cert_cap, size_t* cert_len,
                      cms_parts* parts, int nested) {
  static const span none = {NULL, 0};
  nc_der_reader r = enter(cms), sd, si, encap;
  span ci, oid, body, signed_data, skip, encap_info, type, content = {NULL, 0};
  span certificates = {NULL, 0}, infos, signer, sid, digest_alg, sig_alg, signature;
  span attributes = {NULL, 0}, more = {NULL, 0}, cert_der, value, inner;
  nc_x509_cert cert;
  const uint8_t* start;
  uint8_t digest[NC_SHA512_LEN];
  size_t hlen;
  int rc, has_attributes, has_cert, own_content;

  memset(parts, 0, sizeof(*parts));
  if (!next_is(&r, NC_ASN1_SEQUENCE, &ci)) {
    fail(info, "not a CMS signature");
    return 1;
  }
  r = enter(ci);
  if (!next_is(&r, NC_ASN1_OID, &oid) || !SPAN_IS(oid, kOidSignedData) ||
      !next_is(&r, TAG_CONTEXT0_C, &body)) {
    fail(info, "not a CMS signature");
    return 1;
  }
  r = enter(body);
  if (!next_is(&r, NC_ASN1_SEQUENCE, &signed_data)) {
    fail(info, "no SignedData");
    return 1;
  }
  sd = enter(signed_data);
  if (!next_is(&sd, NC_ASN1_INTEGER, &skip) || !next_is(&sd, NC_ASN1_SET, &skip) ||
      !next_is(&sd, NC_ASN1_SEQUENCE, &encap_info)) {
    fail(info, "bad SignedData");
    return 1;
  }
  next_is(&sd, TAG_CONTEXT0_C, &certificates);
  next_is(&sd, TAG_CONTEXT1_C, &parts->lists);
  if (!next_is(&sd, NC_ASN1_SET, &infos)) {
    fail(info, "no signerInfos");
    return 1;
  }
  encap = enter(encap_info);
  r = enter(infos);
  if (!next_is(&encap, NC_ASN1_OID, &type) || !next_is(&r, NC_ASN1_SEQUENCE, &signer)) {
    fail(info, "bad SignerInfo");
    return 1;
  }
  info->parsed = 1;
  if (r.p != r.end) return unsupported(info, "more than one signer");

  si = enter(signer);
  if (!next_is(&si, NC_ASN1_INTEGER, &skip)) return fail(info, "bad SignerInfo");
  sid.p = si.p;
  nc_der_read(&si, NULL, NULL);
  sid.n = si.ok ? (size_t)(si.p - sid.p) : 0;
  if (!next_is(&si, NC_ASN1_SEQUENCE, &digest_alg)) return fail(info, "bad SignerInfo");
  start = si.p;
  has_attributes = next_is(&si, TAG_CONTEXT0_C, &attributes);
  inner.p = start; /* the attributes with their tag */
  inner.n = (size_t)(si.p - start);
  if (!next_is(&si, NC_ASN1_SEQUENCE, &sig_alg) ||
      !next_is(&si, NC_ASN1_OCTET_STRING, &signature))
    return fail(info, "bad SignerInfo");
  next_is(&si, TAG_CONTEXT1_C, &more);

  /* Who and when, for display even if the rest fails. */
  if (has_attributes &&
      attribute_value(attributes, kOidSigningTime, sizeof(kOidSigningTime), &value) == 1) {
    r = enter(value);
    if (next_is(&r, NC_ASN1_UTCTIME, &skip) ||
        next_is(&r, NC_ASN1_GENERALIZEDTIME, &skip))
      copy_text(info->signing_time, sizeof(info->signing_time), skip);
  }
  parts->certificates = certificates;
  if (has_attributes &&
      attribute_value(attributes, kOidAdobeRevocation, sizeof(kOidAdobeRevocation), &value) == 1)
    parts->adobe = value;
  parts->signature = signature;
  has_cert = find_signer(certificates, sid, &cert, &cert_der);
  if (has_cert) {
    parts->signer = cert_der;
    nc_x509_subject_cn(&cert, info->signer_cn, sizeof(info->signer_cn));
    if (cert_len) {
      *cert_len = cert_der.n;
      if (cert_out && cert_der.n <= cert_cap) memcpy(cert_out, cert_der.p, cert_der.n);
    }
  }

  hlen = digest_of(digest_alg, info->digest_algorithm);
  if (!hlen) return unsupported(info, "digest algorithm not supported");
  if (hlen == NC_SHA1_LEN) info->weak = 1;

  /* What is signed: the content itself, or a timestamp's statement about it. */
  own_content = 0;
  if (SPAN_IS(type, kOidTstInfo)) {
    info->is_timestamp = 1;
    if (!next_is(&encap, TAG_CONTEXT0_C, &body)) return fail(info, "bad timestamp");
    encap = enter(body);
    if (!next_is(&encap, NC_ASN1_OCTET_STRING, &content))
      return fail(info, "bad timestamp");
    rc = imprint_matches(info, content, a, b);
    if (info->unsupported) return 0;
    if (!rc) fail(info, "the timestamp is for other content");
    info->digest_valid = rc;
    a = content;
    b = none;
  } else if (!SPAN_IS(type, kOidData)) {
    return unsupported(info, "content type not supported");
  } else {
    /* A copy of the content, or something else like its digest. What counts is
     * whether the signature is good for the content as given. */
    own_content = encap.p != encap.end;
  }

  digest_spans(hlen, a, b, digest);
  if (has_attributes) {
    uint8_t set = NC_ASN1_SET;
    span head, tail;
    /* RFC 5652 5.3: both must be there, and only once. */
    if (attribute_value(attributes, kOidContentType, sizeof(kOidContentType), &value) != 1 ||
        (r = enter(value), !next_is(&r, NC_ASN1_OID, &skip)) ||
        !span_is(skip, type.p, type.n) ||
        attribute_value(attributes, kOidMessageDigest, sizeof(kOidMessageDigest),
                        &value) != 1 ||
        (r = enter(value), !next_is(&r, NC_ASN1_OCTET_STRING, &skip))) {
      info->digest_valid = 0;
      return fail(info, "bad signed attributes");
    }
    if (!span_is(skip, digest, hlen)) {
      info->digest_valid = 0;
      if (own_content) return unsupported(info, kOwnContent);
      fail(info, "the content was changed after signing");
    } else if (!info->is_timestamp) {
      info->digest_valid = 1;
    }
    /* The signature is over the attributes, tagged as a SET. */
    head.p = &set;
    head.n = 1;
    tail.p = inner.p + 1;
    tail.n = inner.n - 1;
    digest_spans(hlen, head, tail, digest);
  }

  if (!has_cert) return unsupported(info, "the signer's certificate is not included");
  rc = nc_x509_verify_digest(&cert, sig_alg.p, sig_alg.n, digest, hlen, signature.p,
                             signature.n, info->key_algorithm);
  if (rc < 0) return unsupported(info, "key or signature algorithm not supported");
  info->signature_valid = rc;
  /* Without attributes, the signature is over the content itself. */
  if (!has_attributes) info->digest_valid = rc && (info->digest_valid || !info->is_timestamp);
  if (!rc && own_content && !has_attributes) return unsupported(info, kOwnContent);
  if (!rc) {
    fail(info, has_attributes ? "not signed with the key of the signer's certificate"
                              : "the content was changed or signed with another key");
  }

  if (!nested && more.n &&
      attribute_value(more, kOidTimestampToken, sizeof(kOidTimestampToken), &value) == 1) {
    nc_cms_verify_info* ts = (nc_cms_verify_info*)calloc(1, sizeof(*ts));
    cms_parts unused;
    info->has_timestamp = 1;
    parts->token = value;
    if (ts) {
      verify_der(ts, value, signature, none, NULL, 0, NULL, &unused, 1);
      if (ts->is_timestamp) {
        memcpy(info->timestamp_time, ts->signing_time, sizeof(info->timestamp_time));
        memcpy(info->timestamp_authority, ts->signer_cn, sizeof(info->timestamp_authority));
        info->timestamp_valid = ts->signature_valid && ts->digest_valid;
      }
      free(ts);
    }
  }
  return 0;
}

/* Where the parts of a message with one signer are, for adding to it. */
typedef struct {
  span signed_data; /* its value */
  size_t infos;     /* where the signerInfos start in that */
  span signer;      /* the value of the only SignerInfo */
  span signature;
  size_t more;      /* where its unsigned attributes start, or its end */
  span attributes;  /* and their value */
} one_signer;

static int find_one_signer(span cms, one_signer* out) {
  nc_der_reader r = enter(cms);
  span v, oid;
  memset(out, 0, sizeof(*out));
  if (!next_is(&r, NC_ASN1_SEQUENCE, &v)) return 0;
  r = enter(v);
  if (!next_is(&r, NC_ASN1_OID, &oid) || !SPAN_IS(oid, kOidSignedData) ||
      !next_is(&r, TAG_CONTEXT0_C, &v))
    return 0;
  r = enter(v);
  if (!next_is(&r, NC_ASN1_SEQUENCE, &out->signed_data)) return 0;
  r = enter(out->signed_data);
  if (!next_is(&r, NC_ASN1_INTEGER, &v) || !next_is(&r, NC_ASN1_SET, &v) ||
      !next_is(&r, NC_ASN1_SEQUENCE, &v))
    return 0;
  next_is(&r, TAG_CONTEXT0_C, &v);
  next_is(&r, TAG_CONTEXT1_C, &v);
  out->infos = (size_t)(r.p - out->signed_data.p);
  if (!next_is(&r, NC_ASN1_SET, &v) || r.p != r.end) return 0;
  r = enter(v);
  if (!next_is(&r, NC_ASN1_SEQUENCE, &out->signer) || r.p != r.end) return 0;
  r = enter(out->signer);
  if (!next_is(&r, NC_ASN1_INTEGER, &v)) return 0;
  nc_der_read(&r, NULL, NULL); /* who */
  if (!r.ok || !next_is(&r, NC_ASN1_SEQUENCE, &v)) return 0;
  next_is(&r, TAG_CONTEXT0_C, &v);
  if (!next_is(&r, NC_ASN1_SEQUENCE, &v) ||
      !next_is(&r, NC_ASN1_OCTET_STRING, &out->signature))
    return 0;
  out->more = (size_t)(r.p - out->signer.p);
  if (r.p != r.end && !next_is(&r, TAG_CONTEXT1_C, &out->attributes)) return 0;
  return r.p == r.end;
}

size_t nc_cms_signature_value(const uint8_t* cms_der, size_t cms_len, uint8_t* out, size_t cap) {
  const uint8_t* p = cms_der;
  nc_buf der;
  one_signer s;
  span cms;
  size_t n = 0;
  int changed = 0;
  nc_buf_init(&der);
  if (cms_der && copy_definite(&p, cms_der + cms_len, &der, &changed, 0)) {
    cms.p = der.data;
    cms.n = der.len;
    if (find_one_signer(cms, &s) && s.signature.n <= cap) {
      n = s.signature.n;
      if (n) memcpy(out, s.signature.p, n);
    }
  }
  nc_buf_free(&der);
  return n;
}

/* Replace @b by an element with @tag that has @before and @b in it. */
static void wrap_after(nc_buf* b, uint8_t tag, const uint8_t* before, size_t len) {
  nc_buf body, all;
  nc_buf_init(&body);
  nc_buf_init(&all);
  if (len) nc_buf_put(&body, before, len);
  nc_buf_put(&body, b->data, b->len);
  nc_der_tlv(&all, tag, body.data, body.len);
  if (b->err || body.err) all.err = 1;
  nc_buf_free(&body);
  nc_buf_free(b);
  *b = all;
}

size_t nc_cms_add_timestamp(const uint8_t* cms_der, size_t cms_len, const uint8_t* token,
                            size_t token_len, uint8_t* out, size_t cap) {
  const uint8_t* p = cms_der;
  nc_buf der, b;
  one_signer s;
  span cms, value;
  size_t n = 0;
  int changed = 0;
  nc_buf_init(&der);
  nc_buf_init(&b);
  if (cms_der && token && token_len && copy_definite(&p, cms_der + cms_len, &der, &changed, 0)) {
    cms.p = der.data;
    cms.n = der.len;
    if (find_one_signer(cms, &s) &&
        (!s.attributes.n || attribute_value(s.attributes, kOidTimestampToken,
                                            sizeof(kOidTimestampToken), &value) == 0)) {
      nc_buf name;
      nc_buf_init(&name);
      nc_der_oid(&name, OID_TIMESTAMP_TOKEN);
      nc_buf_put(&b, token, token_len);
      wrap_after(&b, NC_ASN1_SET, NULL, 0);
      wrap_after(&b, NC_ASN1_SEQUENCE, name.data, name.len);
      wrap_after(&b, TAG_CONTEXT1_C, s.attributes.p, s.attributes.n);
      wrap_after(&b, NC_ASN1_SEQUENCE, s.signer.p, s.more);
      wrap_after(&b, NC_ASN1_SET, NULL, 0);
      wrap_after(&b, NC_ASN1_SEQUENCE, s.signed_data.p, s.infos);
      wrap_after(&b, TAG_CONTEXT0_C, NULL, 0);
      nc_buf_free(&name);
      nc_buf_init(&name);
      nc_der_oid(&name, OID_SIGNED_DATA);
      wrap_after(&b, NC_ASN1_SEQUENCE, name.data, name.len);
      if (!name.err && !b.err) n = b.len;
      nc_buf_free(&name);
      if (n && n <= cap) memcpy(out, b.data, n);
    }
  }
  nc_buf_free(&b);
  nc_buf_free(&der);
  return n;
}

int nc_cms_verify(nc_cms_verify_info* info, const uint8_t* cms_der, size_t cms_len,
                  const uint8_t* a, size_t a_len, const uint8_t* b, size_t b_len,
                  uint8_t* cert, size_t cert_cap, size_t* cert_len) {
  nc_buf der;
  const uint8_t* p = cms_der;
  span cms, first, second;
  cms_parts parts;
  int changed = 0, rc = 1;
  if (cert_len) *cert_len = 0;
  if (!info) return 1;
  memset(info, 0, sizeof(*info));
  first.p = a;
  first.n = a_len;
  second.p = b;
  second.n = b_len;
  nc_buf_init(&der);
  if (cms_der && copy_definite(&p, cms_der + cms_len, &der, &changed, 0)) {
    cms.p = der.data;
    cms.n = der.len;
    rc = verify_der(info, cms, first, second, cert, cert_cap, cert_len, &parts, 0);
  } else {
    fail(info, "not a CMS signature");
  }
  nc_buf_free(&der);
  return rc;
}

int nc_cms_verify_signed_data(nc_cms_verify_info* info, const uint8_t* cms_der,
                              size_t cms_len, const uint8_t* content,
                              size_t content_len) {
  return nc_cms_verify(info, cms_der, cms_len, content, content_len, NULL, 0, NULL, 0,
                       NULL);
}

/* ---- trust ---------------------------------------------------------------- */

#define MAX_CHAIN 16

typedef struct {
  const nc_trust_store* roots;
  span evidence;
  int budget; /* signatures of revocation data still to check */
} judge;

/* What is known about the revocation of a chain. */
typedef struct {
  nc_revocation state;
  char note[192];
} chain_state;

/* Append the revocation data in a signature. */
static void collect_evidence(const cms_parts* parts, nc_buf* out) {
  nc_der_reader r = enter(parts->lists), o;
  span v, id, list;
  int tag;
  while (r.p < r.end) {
    const uint8_t* start = r.p;
    if (next_is(&r, NC_ASN1_SEQUENCE, &v)) {
      nc_buf_put(out, start, (size_t)(r.p - start));
    } else if (next_is(&r, TAG_CONTEXT1_C, &v)) { /* other kinds */
      o = enter(v);
      if (next_is(&o, NC_ASN1_OID, &id) && SPAN_IS(id, kOidOcspResponse))
        nc_buf_put(out, o.p, (size_t)(o.end - o.p));
    } else {
      break;
    }
  }
  /* SEQUENCE { [0] SEQUENCE OF CRL, [1] SEQUENCE OF OCSPResponse, ... } */
  r = enter(parts->adobe);
  if (!next_is(&r, NC_ASN1_SEQUENCE, &v)) return;
  r = enter(v);
  for (tag = TAG_CONTEXT0_C; tag <= TAG_CONTEXT1_C; ++tag) {
    if (!next_is(&r, (uint8_t)tag, &v)) continue;
    o = enter(v);
    if (next_is(&o, NC_ASN1_SEQUENCE, &list)) nc_buf_put(out, list.p, list.n);
  }
}

/* Add the certificate in @from that issued the last one of the chain. */
static int add_issuer(span from, const nc_x509_cert* of, const uint8_t** ders, size_t* lens,
                      int n) {
  nc_der_reader r = enter(from);
  while (r.p < r.end) {
    const uint8_t* start = r.p;
    nc_x509_cert c;
    size_t len;
    int i, known = 0;
    uint8_t tag = nc_der_read(&r, NULL, NULL);
    if (!r.ok) break;
    len = (size_t)(r.p - start);
    if (tag != NC_ASN1_SEQUENCE || nc_x509_parse(&c, start, len) != 0 || !c.is_ca ||
        c.subject_len != of->issuer_len || memcmp(c.subject, of->issuer, c.subject_len) != 0)
      continue;
    for (i = 0; i < n; ++i) known |= lens[i] == len && memcmp(ders[i], start, len) == 0;
    if (known) continue;
    ders[n] = start;
    lens[n++] = len;
    if (n == MAX_CHAIN) break;
  }
  return n;
}

/* The signer's certificate and those that may have issued it and one another. */
static int chain_of(const cms_parts* parts, span evidence, const uint8_t** ders,
                    size_t* lens) {
  int i, n = 1;
  if (!parts->signer.n) return 0;
  ders[0] = parts->signer.p;
  lens[0] = parts->signer.n;
  for (i = 0; i < n; ++i) {
    nc_x509_cert c;
    if (nc_x509_parse(&c, ders[i], lens[i]) != 0) continue;
    if (n < MAX_CHAIN) n = add_issuer(parts->certificates, &c, ders, lens, n);
    if (n < MAX_CHAIN) n = add_issuer(evidence, &c, ders, lens, n);
  }
  return n;
}

/* "YYYY-MM-DD" for seconds since 1970. */
static void date_text(int64_t t, char out[16]) {
  int64_t days = t / 86400 + 719468; /* since 0000-03-01 */
  int64_t era = days / 146097, day = days % 146097;
  int64_t year = (day - day / 1460 + day / 36524 - day / 146096) / 365, month;
  day -= 365 * year + year / 4 - year / 100;
  month = (5 * day + 2) / 153;
  day -= (153 * month + 2) / 5;
  month = month < 10 ? month + 3 : month - 9;
  year += era * 400 + (month <= 2);
  snprintf(out, 16, "%04u-%02u-%02u", (unsigned)year % 10000u, (unsigned)month % 100u,
           (unsigned)(day + 1) % 100u);
}

static const char* reason_text(int reason) {
  switch (reason) {
    case 1: return " (its key was compromised)";
    case 2: return " (its issuer was compromised)";
    case 3: return " (the holder's affiliation changed)";
    case 4: return " (it was replaced)";
    case 5: return " (it was no longer needed)";
    case 6: return " (on hold)";
    case 9: return " (its privileges were withdrawn)";
    default: return "";
  }
}

/* Does the chain lead to a root, with nothing revoked at @at? */
static int chain_is_trusted(judge* j, const cms_parts* parts, int64_t at, char* root_cn,
                            size_t cn_cap, chain_state* revocation, char* reason,
                            size_t cap) {
  const uint8_t* ders[MAX_CHAIN];
  size_t lens[MAX_CHAIN];
  nc_verify_result res;
  int i, n = chain_of(parts, j->evidence, ders, lens);
  if (nc_x509_verify_chain(&res, ders, lens, n, j->roots, NULL, at) != 0 || !res.ok) {
    snprintf(reason, cap, "%s", res.error);
    return 0;
  }
  revocation->state = NC_REVOCATION_GOOD;
  for (i = 0; i < res.path_len; ++i) {
    nc_x509_cert cert, above;
    const nc_x509_cert* issuer = &j->roots->roots[res.root];
    nc_revocation_info info;
    nc_revocation got;
    char name[81], date[16];
    if (nc_x509_parse(&cert, ders[res.path[i]], lens[res.path[i]]) != 0) return 0;
    if (i + 1 < res.path_len) {
      if (nc_x509_parse(&above, ders[res.path[i + 1]], lens[res.path[i + 1]]) != 0) return 0;
      issuer = &above;
    }
    got = nc_check_revocation(&cert, issuer, j->evidence.p, j->evidence.n, at, &j->budget,
                              &info);
    nc_x509_subject_cn(&cert, name, sizeof(name));
    if (info.revoked_at) date_text(info.revoked_at, date);
    if (got == NC_REVOCATION_REVOKED) {
      snprintf(reason, cap, "the certificate of %s was revoked on %s%s", name, date,
               reason_text(info.reason));
      revocation->state = got;
      return 0;
    }
    if (got == NC_REVOCATION_UNKNOWN && revocation->state == NC_REVOCATION_GOOD) {
      revocation->state = got;
      snprintf(revocation->note, sizeof(revocation->note),
               "no current information about the certificate of %s", name);
    } else if (info.revoked_at && !revocation->note[0]) {
      snprintf(revocation->note, sizeof(revocation->note),
               "the certificate of %s was revoked later, on %s%s", name, date,
               reason_text(info.reason));
    }
  }
  if (root_cn) snprintf(root_cn, cn_cap, "%s", res.root_cn);
  return 1;
}

/* The time a verified token proves, if its authority is trusted at @at; else 0. */
static int64_t proven_time(judge* j, const nc_cms_verify_info* token, const cms_parts* parts,
                           int64_t at, char* root_cn, size_t cn_cap, chain_state* revocation,
                           char* reason, size_t cap) {
  nc_x509_cert cert;
  int64_t t;
  if (!token->is_timestamp || !token->signature_valid || !token->digest_valid) {
    snprintf(reason, cap, "the timestamp is not valid");
    return 0;
  }
  if (token->weak) {
    snprintf(reason, cap, "the timestamp uses SHA-1");
    return 0;
  }
  if (nc_x509_parse(&cert, parts->signer.p, parts->signer.n) != 0 || !cert.for_timestamps) {
    snprintf(reason, cap, "the timestamp's certificate is not meant for timestamps");
    return 0;
  }
  if (!chain_is_trusted(j, parts, at, root_cn, cn_cap, revocation, reason, cap)) return 0;
  t = nc_x509_time(NC_ASN1_GENERALIZEDTIME, (const uint8_t*)token->signing_time,
                   strlen(token->signing_time));
  if (t <= 0 || t > at) {
    snprintf(reason, cap, "the timestamp's time is not possible");
    return 0;
  }
  return t;
}

static void set_evidence(judge* j, const nc_buf* known) {
  j->evidence.p = known->data;
  j->evidence.n = known->len;
}

int nc_cms_check_trust(nc_cms_trust_info* trust, const uint8_t* cms_der, size_t cms_len,
                       const uint8_t* a, size_t a_len, const uint8_t* b, size_t b_len,
                       const uint8_t* roots, size_t roots_len,
                       const uint8_t* evidence, size_t evidence_len, int64_t at) {
  static const span none = {NULL, 0};
  nc_cms_verify_info* info;
  nc_trust_store store;
  cms_parts parts;
  span first, second, cms;
  const uint8_t* p = cms_der;
  nc_buf der, known;
  judge j;
  chain_state signer_state, token_state;
  int changed = 0;

  if (!trust) return 0;
  memset(trust, 0, sizeof(*trust));
  trust->time = at;
  first.p = a;
  first.n = a_len;
  second.p = b;
  second.n = b_len;
  if (at <= 0 || nc_trust_store_parse(&store, roots, roots_len) != 0) {
    snprintf(trust->reason, sizeof(trust->reason), "no trusted certificates are given");
    return 0;
  }
  info = (nc_cms_verify_info*)calloc(1, sizeof(*info));
  memset(&signer_state, 0, sizeof(signer_state));
  memset(&token_state, 0, sizeof(token_state));
  j.roots = &store;
  j.evidence = none;
  j.budget = 40; /* a check can take milliseconds */
  nc_buf_init(&known);
  if (evidence_len) nc_buf_put(&known, evidence, evidence_len);
  nc_buf_init(&der);
  if (info && cms_der && copy_definite(&p, cms_der + cms_len, &der, &changed, 0)) {
    cms.p = der.data;
    cms.n = der.len;
    verify_der(info, cms, first, second, NULL, 0, NULL, &parts, 0);
  }
  if (!info || !info->signature_valid || !info->digest_valid) {
    snprintf(trust->reason, sizeof(trust->reason), "the signature is not valid");
  } else if (info->is_timestamp) {
    trust->checked = 1;
    collect_evidence(&parts, &known);
    if (!known.err) set_evidence(&j, &known);
    trust->proven_time =
        proven_time(&j, info, &parts, at, trust->root_cn, sizeof(trust->root_cn),
                    &signer_state, trust->reason, sizeof(trust->reason));
    trust->trusted = trust->proven_time != 0;
  } else {
    nc_cms_verify_info* token = NULL;
    cms_parts token_parts;
    trust->checked = 1;
    collect_evidence(&parts, &known);
    if (parts.token.n && (token = (nc_cms_verify_info*)calloc(1, sizeof(*token))) != NULL) {
      verify_der(token, parts.token, parts.signature, none, NULL, 0, NULL, &token_parts, 1);
      collect_evidence(&token_parts, &known);
    }
    if (!known.err) set_evidence(&j, &known);
    if (token) {
      trust->proven_time =
          proven_time(&j, token, &token_parts, at, NULL, 0, &token_state,
                      trust->timestamp_reason, sizeof(trust->timestamp_reason));
      if (trust->proven_time) trust->time = trust->proven_time;
      free(token);
    }
    trust->trusted =
        chain_is_trusted(&j, &parts, trust->time, trust->root_cn, sizeof(trust->root_cn),
                         &signer_state, trust->reason, sizeof(trust->reason));
    /* A timestamp that was relied on counts as well. */
    if (trust->trusted && trust->proven_time && signer_state.state == NC_REVOCATION_GOOD &&
        token_state.state != NC_REVOCATION_GOOD)
      signer_state = token_state;
  }
  trust->revocation = signer_state.state;
  memcpy(trust->revocation_note, signer_state.note, sizeof(trust->revocation_note));
  nc_buf_free(&known);
  nc_buf_free(&der);
  free(info);
  nc_trust_store_free(&store);
  return trust->trusted;
}

/* ---- what to download ------------------------------------------------------ */

static const uint8_t kOidOcspAccess[] = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x30, 0x01};
static const uint8_t kOidIssuerAccess[] = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x30, 0x02};

typedef struct {
  nc_cms_fetch* out;
  size_t count, max;
} fetch_list;

static void add_fetch(fetch_list* l, nc_fetch_kind kind, span url, const uint8_t* body,
                      size_t body_len) {
  nc_cms_fetch* f;
  size_t i;
  if (l->count == l->max || url.n >= sizeof(f->url) || body_len > sizeof(f->body)) return;
  if (!(url.n > 7 && memcmp(url.p, "http://", 7) == 0) &&
      !(url.n > 8 && memcmp(url.p, "https://", 8) == 0))
    return;
  for (i = 0; i < url.n; ++i)
    if (url.p[i] <= ' ' || url.p[i] > '~') return;
  for (i = 0; i < l->count; ++i) {
    f = &l->out[i];
    if (f->kind == kind && strlen(f->url) == url.n && memcmp(f->url, url.p, url.n) == 0 &&
        f->body_len == body_len && (!body_len || memcmp(f->body, body, body_len) == 0))
      return;
  }
  f = &l->out[l->count++];
  memset(f, 0, sizeof(*f));
  f->kind = kind;
  memcpy(f->url, url.p, url.n);
  if (body_len) memcpy(f->body, body, body_len);
  f->body_len = body_len;
}

/* The addresses for one method of the authorityInfoAccess. */
static void add_access(fetch_list* l, const nc_x509_cert* c, const uint8_t* method,
                       size_t method_len, nc_fetch_kind kind, const uint8_t* body,
                       size_t body_len) {
  span all = {c->info_access, c->info_access_len}, list, x, id, url;
  nc_der_reader r;
  if (!all.n) return;
  r = enter(all);
  if (!next_is(&r, NC_ASN1_SEQUENCE, &list)) return;
  r = enter(list);
  while (next_is(&r, NC_ASN1_SEQUENCE, &x)) {
    nc_der_reader e = enter(x);
    if (next_is(&e, NC_ASN1_OID, &id) && id.n == method_len &&
        memcmp(id.p, method, method_len) == 0 && next_is(&e, 0x86, &url))
      add_fetch(l, kind, url, body, body_len);
  }
}

static void add_crl_points(fetch_list* l, const nc_x509_cert* c) {
  span all = {c->crl_points, c->crl_points_len}, list, x, name, full, url;
  nc_der_reader r;
  if (!all.n) return;
  r = enter(all);
  if (!next_is(&r, NC_ASN1_SEQUENCE, &list)) return;
  r = enter(list);
  while (next_is(&r, NC_ASN1_SEQUENCE, &x)) {
    nc_der_reader e = enter(x);
    if (!next_is(&e, 0xA0, &name)) continue;
    e = enter(name);
    if (!next_is(&e, 0xA0, &full)) continue;
    e = enter(full);
    while (e.p < e.end) {
      if (next_is(&e, 0x86, &url)) {
        add_fetch(l, NC_FETCH_CRL, url, NULL, 0);
      } else {
        nc_der_read(&e, NULL, NULL);
        if (!e.ok) break;
      }
    }
  }
}

static int is_issuer(const nc_x509_cert* issuer, const nc_x509_cert* of) {
  return issuer->is_ca && issuer->subject_len == of->issuer_len &&
         memcmp(issuer->subject, of->issuer, of->issuer_len) == 0 &&
         nc_x509_verify_signature(of, issuer);
}

static void fetches_for_chain(fetch_list* l, judge* j, const cms_parts* parts, int64_t at) {
  const uint8_t* ders[MAX_CHAIN];
  size_t lens[MAX_CHAIN];
  nc_x509_cert cur, next;
  int depth, i, n = chain_of(parts, j->evidence, ders, lens);
  if (!n || nc_x509_parse(&cur, ders[0], lens[0]) != 0) return;
  for (depth = 0; depth < MAX_CHAIN; ++depth) {
    const nc_x509_cert* issuer = NULL;
    nc_revocation_info info;
    int trusted = 0;
    if (cur.subject_len == cur.issuer_len &&
        memcmp(cur.subject, cur.issuer, cur.subject_len) == 0)
      return; /* a root: nobody else can revoke it */
    for (i = 0; i < j->roots->count && !issuer; ++i)
      if (is_issuer(&j->roots->roots[i], &cur)) issuer = &j->roots->roots[i];
    trusted = issuer != NULL;
    for (i = 0; i < n && !issuer; ++i)
      if (nc_x509_parse(&next, ders[i], lens[i]) == 0 && is_issuer(&next, &cur)) issuer = &next;
    if (!issuer) {
      add_access(l, &cur, kOidIssuerAccess, sizeof(kOidIssuerAccess), NC_FETCH_CERTIFICATE,
                 NULL, 0);
      return;
    }
    if (nc_check_revocation(&cur, issuer, j->evidence.p, j->evidence.n, at, &j->budget,
                            &info) == NC_REVOCATION_UNKNOWN) {
      uint8_t request[256];
      size_t len = nc_ocsp_request(&cur, issuer, request, sizeof(request));
      if (len) add_access(l, &cur, kOidOcspAccess, sizeof(kOidOcspAccess), NC_FETCH_OCSP,
                          request, len);
      add_crl_points(l, &cur);
    }
    if (trusted) return;
    cur = next;
  }
}

size_t nc_cms_list_fetches(const uint8_t* cms_der, size_t cms_len, const uint8_t* a,
                           size_t a_len, const uint8_t* b, size_t b_len,
                           const uint8_t* roots, size_t roots_len, const uint8_t* evidence,
                           size_t evidence_len, int64_t at, int64_t now, nc_cms_fetch* out,
                           size_t max) {
  static const span none = {NULL, 0};
  nc_cms_verify_info* info = (nc_cms_verify_info*)calloc(1, sizeof(*info));
  nc_cms_verify_info* token = (nc_cms_verify_info*)calloc(1, sizeof(*token));
  nc_trust_store store;
  cms_parts parts, token_parts;
  span first, second, cms;
  const uint8_t* p = cms_der;
  nc_buf der, known;
  fetch_list list;
  judge j;
  int changed = 0;
  list.out = out;
  list.count = 0;
  list.max = max;
  first.p = a;
  first.n = a_len;
  second.p = b;
  second.n = b_len;
  memset(&store, 0, sizeof(store));
  if (roots_len) nc_trust_store_parse(&store, roots, roots_len);
  nc_buf_init(&known);
  nc_buf_init(&der);
  if (info && token && cms_der && copy_definite(&p, cms_der + cms_len, &der, &changed, 0)) {
    cms.p = der.data;
    cms.n = der.len;
    verify_der(info, cms, first, second, NULL, 0, NULL, &parts, 0);
    if (info->signature_valid && info->digest_valid) {
      if (evidence_len) nc_buf_put(&known, evidence, evidence_len);
      collect_evidence(&parts, &known);
      if (!info->is_timestamp && parts.token.n) {
        verify_der(token, parts.token, parts.signature, none, NULL, 0, NULL, &token_parts, 1);
        if (token->signature_valid && token->digest_valid) collect_evidence(&token_parts, &known);
      }
      j.roots = &store;
      j.evidence = none;
      j.budget = 40;
      if (!known.err) set_evidence(&j, &known);
      fetches_for_chain(&list, &j, &parts, info->is_timestamp ? now : at);
      if (token->signature_valid && token->digest_valid)
        fetches_for_chain(&list, &j, &token_parts, now);
    }
  }
  nc_buf_free(&known);
  nc_buf_free(&der);
  free(info);
  free(token);
  nc_trust_store_free(&store);
  return list.count;
}
