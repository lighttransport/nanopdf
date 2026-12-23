/* SPDX-License-Identifier: Apache-2.0
 * CRL and OCSP answers, see nc_revocation.h. */
#include "ncrypto/nc_revocation.h"

#include <string.h>

#include "ncrypto/nc_asn1.h"
#include "ncrypto/nc_hash.h"

typedef struct {
  const uint8_t* p;
  size_t n;
} span;

typedef struct {
  const nc_x509_cert* cert;
  const nc_x509_cert* issuer;
  int64_t at;
  int* budget;
  nc_revocation_info* info;
} question;

static const uint8_t kOidBasicOcsp[] = {0x2B, 0x06, 0x01, 0x05, 0x05,
                                        0x07, 0x30, 0x01, 0x01};
static const uint8_t kOidSha1[] = {0x2B, 0x0E, 0x03, 0x02, 0x1A};
static const uint8_t kOidSha256[] = {0x60, 0x86, 0x48, 0x01, 0x65,
                                     0x03, 0x04, 0x02, 0x01};
static const uint8_t kOidReason[] = {0x55, 0x1D, 0x15};
static const uint8_t kOidIssuingPoint[] = {0x55, 0x1D, 0x1C};
static const uint8_t kOidIssuerKey[] = {0x55, 0x1D, 0x23};
static const uint8_t kOidCrlNumber[] = {0x55, 0x1D, 0x14};

#define SPAN_IS(s, arr) span_is((s), (arr), sizeof(arr))
#define REASON_REMOVE_FROM_CRL 8

static int span_is(span s, const uint8_t* q, size_t n) {
  return s.n == n && n > 0 && q && memcmp(s.p, q, n) == 0;
}

static nc_der_reader enter(span s) {
  nc_der_reader r;
  nc_der_reader_init(&r, s.p, s.n);
  return r;
}

/* The value of the next element if it has @tag; otherwise nothing is read. */
static int next_is(nc_der_reader* r, uint8_t tag, span* value) {
  const uint8_t *b, *e;
  if (r->p >= r->end || *r->p != tag || nc_der_read(r, &b, &e) != tag || !r->ok) return 0;
  value->p = b;
  value->n = (size_t)(e - b);
  return 1;
}

static int next_time(nc_der_reader* r, int64_t* t) {
  span v;
  uint8_t tag = r->p < r->end ? *r->p : 0;
  if ((tag != NC_ASN1_UTCTIME && tag != NC_ASN1_GENERALIZEDTIME) || !next_is(r, tag, &v))
    return 0;
  *t = nc_x509_time(tag, v.p, v.n);
  return *t > 0;
}

/* SEQUENCE { @body (kept with its tag in @whole), algorithm, BIT STRING }. */
typedef struct {
  span whole, body, alg, sig;
} signed_part;

static int read_signed(nc_der_reader* r, signed_part* s) {
  s->whole.p = r->p;
  if (!next_is(r, NC_ASN1_SEQUENCE, &s->body)) return 0;
  s->whole.n = (size_t)(r->p - s->whole.p);
  if (!next_is(r, NC_ASN1_SEQUENCE, &s->alg) || !next_is(r, NC_ASN1_BIT_STRING, &s->sig) ||
      s->sig.n < 1 || s->sig.p[0] != 0)
    return 0;
  s->sig.p++;
  s->sig.n--;
  return 1;
}

static int signed_by(const question* q, const signed_part* s, const nc_x509_cert* signer) {
  if (*q->budget <= 0) return 0;
  --*q->budget;
  return nc_x509_verify_part(signer, s->whole.p, s->whole.n, s->alg.p, s->alg.n, s->sig.p,
                             s->sig.n);
}

/* Does "not revoked", said at @made and current until @until (0: not given), hold at
 * the time in question? A list need not have expired certificates. */
static int is_current(const question* q, int64_t made, int64_t until) {
  if (made > q->cert->not_after) return 0;
  return made >= q->at || (until ? until : made + 86400) >= q->at;
}

static nc_revocation revoked(const question* q, int64_t when, int reason) {
  if (!q->info->revoked_at || when < q->info->revoked_at) {
    q->info->revoked_at = when;
    q->info->reason = reason;
  }
  return when <= q->at ? NC_REVOCATION_REVOKED : NC_REVOCATION_GOOD;
}

static int contains(span in, span what) {
  size_t i;
  if (!what.n) return 0;
  for (i = 0; i + what.n <= in.n; ++i)
    if (memcmp(in.p + i, what.p, what.n) == 0) return 1;
  return 0;
}

typedef enum { SCOPE_ALL, SCOPE_PARTIAL, SCOPE_OTHER } scope;

/* Which certificates a list is for, by its issuingDistributionPoint. */
static scope point_scope(const question* q, span point) {
  nc_der_reader r = enter(point);
  span seq, v, points = {q->cert->crl_points, q->cert->crl_points_len};
  scope found = SCOPE_ALL;
  if (!next_is(&r, NC_ASN1_SEQUENCE, &seq)) return SCOPE_OTHER;
  r = enter(seq);
  if (next_is(&r, 0xA0, &v)) {
    /* One of several lists, unless the certificate names it. */
    nc_der_reader names = enter(v);
    found = SCOPE_PARTIAL;
    if (next_is(&names, 0xA0, &v)) {
      names = enter(v);
      while (next_is(&names, 0x86, &v)) /* URI */
        if (contains(points, v)) found = SCOPE_ALL;
    }
  }
  while (r.p < r.end) {
    const uint8_t *b, *e;
    uint8_t tag = nc_der_read(&r, &b, &e);
    if (!r.ok) return SCOPE_OTHER;
    if (tag == 0x81 || tag == 0x82) { /* only end users, only authorities */
      if (e - b == 1 && *b && q->cert->is_ca != (tag == 0x82)) return SCOPE_OTHER;
    } else {
      return SCOPE_OTHER; /* some reasons only, indirect, attribute certificates */
    }
  }
  return found;
}

static scope crl_scope(const question* q, span extensions) {
  nc_der_reader r = enter(extensions);
  scope found = SCOPE_ALL;
  span list, x;
  if (!next_is(&r, NC_ASN1_SEQUENCE, &list)) return SCOPE_OTHER;
  r = enter(list);
  while (r.p < r.end) {
    span id, critical = {NULL, 0}, value;
    nc_der_reader e;
    if (!next_is(&r, NC_ASN1_SEQUENCE, &x)) return SCOPE_OTHER;
    e = enter(x);
    if (!next_is(&e, NC_ASN1_OID, &id)) return SCOPE_OTHER;
    next_is(&e, NC_ASN1_BOOLEAN, &critical);
    if (!next_is(&e, NC_ASN1_OCTET_STRING, &value)) return SCOPE_OTHER;
    if (SPAN_IS(id, kOidIssuingPoint)) {
      found = point_scope(q, value);
      if (found == SCOPE_OTHER) return found;
    } else if (critical.n == 1 && critical.p[0] && !SPAN_IS(id, kOidIssuerKey) &&
               !SPAN_IS(id, kOidCrlNumber)) {
      return SCOPE_OTHER; /* such as a list of changes only */
    }
  }
  return found;
}

static int entry_reason(nc_der_reader* entry) {
  nc_der_reader r;
  span list, x, id, value, code, unused;
  if (!next_is(entry, NC_ASN1_SEQUENCE, &list)) return -1;
  r = enter(list);
  while (next_is(&r, NC_ASN1_SEQUENCE, &x)) {
    nc_der_reader e = enter(x);
    if (!next_is(&e, NC_ASN1_OID, &id) || !SPAN_IS(id, kOidReason)) continue;
    next_is(&e, NC_ASN1_BOOLEAN, &unused);
    if (!next_is(&e, NC_ASN1_OCTET_STRING, &value)) return -1;
    e = enter(value);
    return next_is(&e, NC_ASN1_ENUMERATED, &code) && code.n == 1 ? code.p[0] : -1;
  }
  return -1;
}

static nc_revocation ask_crl(const question* q, span crl) {
  nc_der_reader r = enter(crl), t;
  signed_part s;
  span v, entries = {NULL, 0}, extensions = {NULL, 0};
  int64_t made, until = 0, when = 0;
  int reason = -1, listed = 0;
  scope covers = SCOPE_ALL;
  const uint8_t* start;
  if (!read_signed(&r, &s)) return NC_REVOCATION_UNKNOWN;
  t = enter(s.body);
  next_is(&t, NC_ASN1_INTEGER, &v); /* version */
  if (!next_is(&t, NC_ASN1_SEQUENCE, &v)) return NC_REVOCATION_UNKNOWN;
  start = t.p;
  if (!next_is(&t, NC_ASN1_SEQUENCE, &v)) return NC_REVOCATION_UNKNOWN;
  v.p = start;
  v.n = (size_t)(t.p - start);
  if (!span_is(v, q->issuer->subject, q->issuer->subject_len) || !next_time(&t, &made))
    return NC_REVOCATION_UNKNOWN;
  next_time(&t, &until);
  next_is(&t, NC_ASN1_SEQUENCE, &entries);
  if (next_is(&t, 0xA0, &extensions)) covers = crl_scope(q, extensions);
  if (t.p != t.end || covers == SCOPE_OTHER) return NC_REVOCATION_UNKNOWN;

  t = enter(entries);
  while (t.p < t.end) {
    nc_der_reader e;
    span serial;
    if (!next_is(&t, NC_ASN1_SEQUENCE, &v)) return NC_REVOCATION_UNKNOWN;
    e = enter(v);
    if (!next_is(&e, NC_ASN1_INTEGER, &serial)) return NC_REVOCATION_UNKNOWN;
    if (!span_is(serial, q->cert->serial, q->cert->serial_len)) continue;
    if (!next_time(&e, &when)) return NC_REVOCATION_UNKNOWN;
    reason = entry_reason(&e);
    listed = reason != REASON_REMOVE_FROM_CRL;
    break;
  }
  if (!listed && (covers == SCOPE_PARTIAL || !is_current(q, made, until)))
    return NC_REVOCATION_UNKNOWN;
  if (!signed_by(q, &s, q->issuer)) return NC_REVOCATION_UNKNOWN;
  return listed ? revoked(q, when, reason) : NC_REVOCATION_GOOD;
}

/* Is @id the CertID of the certificate? */
static int is_cert_id(const question* q, span id) {
  nc_der_reader r = enter(id);
  span alg, oid, name, key, serial;
  uint8_t a[NC_SHA256_LEN], b[NC_SHA256_LEN];
  size_t n;
  if (!next_is(&r, NC_ASN1_SEQUENCE, &alg) || !next_is(&r, NC_ASN1_OCTET_STRING, &name) ||
      !next_is(&r, NC_ASN1_OCTET_STRING, &key) || !next_is(&r, NC_ASN1_INTEGER, &serial) ||
      !span_is(serial, q->cert->serial, q->cert->serial_len) || !q->issuer->key_bits)
    return 0;
  r = enter(alg);
  if (!next_is(&r, NC_ASN1_OID, &oid)) return 0;
  if (SPAN_IS(oid, kOidSha1)) {
    n = NC_SHA1_LEN;
    nc_sha1(q->issuer->subject, q->issuer->subject_len, a);
    nc_sha1(q->issuer->key_bits, q->issuer->key_bits_len, b);
  } else if (SPAN_IS(oid, kOidSha256)) {
    n = NC_SHA256_LEN;
    nc_sha256(q->issuer->subject, q->issuer->subject_len, a);
    nc_sha256(q->issuer->key_bits, q->issuer->key_bits_len, b);
  } else {
    return 0;
  }
  return span_is(name, a, n) && span_is(key, b, n);
}

/* Signed by the issuer, or by a responder that it made a certificate for. */
static int is_ocsp_signature(const question* q, const signed_part* s, span certificates,
                             int64_t produced) {
  nc_der_reader r = enter(certificates);
  span list;
  if (signed_by(q, s, q->issuer)) return 1;
  if (!next_is(&r, NC_ASN1_SEQUENCE, &list)) return 0;
  r = enter(list);
  while (r.p < r.end) {
    const uint8_t* start = r.p;
    nc_x509_cert c;
    span v;
    if (!next_is(&r, NC_ASN1_SEQUENCE, &v)) return 0;
    if (nc_x509_parse(&c, start, (size_t)(r.p - start)) != 0 || !c.for_ocsp ||
        c.issuer_len != q->issuer->subject_len ||
        memcmp(c.issuer, q->issuer->subject, c.issuer_len) != 0 || produced < c.not_before ||
        produced > c.not_after || *q->budget <= 0)
      continue;
    --*q->budget;
    if (nc_x509_verify_signature(&c, q->issuer) && signed_by(q, s, &c)) return 1;
  }
  return 0;
}

static nc_revocation ask_basic_ocsp(const question* q, span basic) {
  nc_der_reader r = enter(basic), t;
  signed_part s;
  span v, responses, certificates = {NULL, 0};
  int64_t produced;
  nc_revocation best = NC_REVOCATION_UNKNOWN;
  int checked = 0;
  if (!read_signed(&r, &s)) return best;
  next_is(&r, 0xA0, &certificates);
  t = enter(s.body);
  next_is(&t, 0xA0, &v); /* version */
  if ((!next_is(&t, 0xA1, &v) && !next_is(&t, 0xA2, &v)) || !next_time(&t, &produced) ||
      !next_is(&t, NC_ASN1_SEQUENCE, &responses))
    return best;
  t = enter(responses);
  while (next_is(&t, NC_ASN1_SEQUENCE, &v)) {
    nc_der_reader one = enter(v), x;
    span id, status, next;
    int64_t made, until = 0, when = 0;
    int reason = -1, listed = 0;
    nc_revocation got;
    if (!next_is(&one, NC_ASN1_SEQUENCE, &id) || !is_cert_id(q, id)) continue;
    if (next_is(&one, 0xA1, &status)) {
      x = enter(status);
      if (!next_time(&x, &when)) continue;
      listed = 1;
      if (next_is(&x, 0xA0, &v)) {
        x = enter(v);
        if (next_is(&x, NC_ASN1_ENUMERATED, &v) && v.n == 1) reason = v.p[0];
      }
    } else if (!next_is(&one, 0x80, &status)) {
      continue; /* not known to the responder */
    }
    if (!next_time(&one, &made)) continue;
    if (next_is(&one, 0xA0, &next)) {
      x = enter(next);
      if (!next_time(&x, &until)) continue;
    }
    if (!listed && !is_current(q, made, until)) continue;
    if (!checked && !is_ocsp_signature(q, &s, certificates, produced)) return best;
    checked = 1;
    got = listed ? revoked(q, when, reason) : NC_REVOCATION_GOOD;
    if (got > best) best = got;
  }
  return best;
}

static nc_revocation ask_ocsp(const question* q, span response) {
  nc_der_reader r = enter(response);
  span v, type;
  if (!next_is(&r, NC_ASN1_ENUMERATED, &v) || v.n != 1 || v.p[0] != 0 || !next_is(&r, 0xA0, &v))
    return NC_REVOCATION_UNKNOWN;
  r = enter(v);
  if (!next_is(&r, NC_ASN1_SEQUENCE, &v)) return NC_REVOCATION_UNKNOWN;
  r = enter(v);
  if (!next_is(&r, NC_ASN1_OID, &type) || !SPAN_IS(type, kOidBasicOcsp) ||
      !next_is(&r, NC_ASN1_OCTET_STRING, &v))
    return NC_REVOCATION_UNKNOWN;
  r = enter(v);
  if (!next_is(&r, NC_ASN1_SEQUENCE, &v)) return NC_REVOCATION_UNKNOWN;
  return ask_basic_ocsp(q, v);
}

nc_revocation nc_check_revocation(const nc_x509_cert* cert, const nc_x509_cert* issuer,
                                  const uint8_t* evidence, size_t evidence_len, int64_t at,
                                  int* budget, nc_revocation_info* info) {
  question q;
  nc_der_reader r;
  nc_revocation best = NC_REVOCATION_UNKNOWN;
  memset(info, 0, sizeof(*info));
  info->reason = -1;
  if (!evidence || !evidence_len || !cert->parsed || !issuer->parsed) return best;
  q.cert = cert;
  q.issuer = issuer;
  q.at = at;
  q.budget = budget;
  q.info = info;
  nc_der_reader_init(&r, evidence, evidence_len);
  while (r.p < r.end && *budget > 0) {
    span item;
    nc_revocation got;
    if (!next_is(&r, NC_ASN1_SEQUENCE, &item)) {
      nc_der_read(&r, NULL, NULL);
      if (!r.ok) break;
      continue;
    }
    if (item.n && item.p[0] == NC_ASN1_ENUMERATED) {
      got = ask_ocsp(&q, item);
    } else {
      got = ask_crl(&q, item);
      if (got == NC_REVOCATION_UNKNOWN) got = ask_basic_ocsp(&q, item);
    }
    if (got > best) best = got;
  }
  return best;
}

size_t nc_ocsp_request(const nc_x509_cert* cert, const nc_x509_cert* issuer, uint8_t* out,
                       size_t cap) {
  uint8_t hash[NC_SHA1_LEN];
  nc_buf id, whole;
  size_t n = 0;
  int i;
  if (!cert->parsed || !cert->serial || !issuer->parsed || !issuer->key_bits) return 0;
  nc_buf_init(&id);
  nc_buf_init(&whole);
  /* CertID; SHA-1 is what every responder knows, and nothing depends on its strength. */
  nc_der_tlv(&whole, NC_ASN1_OID, kOidSha1, sizeof(kOidSha1));
  nc_der_null(&whole);
  nc_der_tlv(&id, NC_ASN1_SEQUENCE, whole.data, whole.len);
  nc_sha1(issuer->subject, issuer->subject_len, hash);
  nc_der_octet_string(&id, hash, sizeof(hash));
  nc_sha1(issuer->key_bits, issuer->key_bits_len, hash);
  nc_der_octet_string(&id, hash, sizeof(hash));
  nc_der_tlv(&id, NC_ASN1_INTEGER, cert->serial, cert->serial_len);
  /* OCSPRequest { TBSRequest { requestList { Request { CertID } } } } */
  for (i = 0; i < 5; ++i) {
    whole.len = 0;
    nc_der_tlv(&whole, NC_ASN1_SEQUENCE, id.data, id.len);
    id.len = 0;
    nc_buf_put(&id, whole.data, whole.len);
  }
  if (!id.err && !whole.err && id.len <= cap) {
    n = id.len;
    memcpy(out, id.data, n);
  }
  nc_buf_free(&id);
  nc_buf_free(&whole);
  return n;
}
