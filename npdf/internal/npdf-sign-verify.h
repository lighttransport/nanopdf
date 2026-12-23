/* SPDX-License-Identifier: Apache-2.0
 * npdf-sign-verify.h — check a signature of a PDF
 *
 * In the library nanopdf-c-sign, so that nanopdf-c itself needs no RSA code.
 */
#ifndef NPDF_SIGN_VERIFY_H_
#define NPDF_SIGN_VERIFY_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Longest certificate that is returned. */
#define NPDF_SIGNATURE_MAX_CERTIFICATE 16384

typedef enum {
  /* It uses something not supported, or is stored in an unusual way: it may be
   * good or bad. */
  NPDF_SIGNATURE_UNKNOWN = 0,
  /* The signed content is unchanged and was signed with the key of the
   * certificate in the signature. Anyone can make a certificate with any name:
   * who signed is only known if the certificate is trusted. */
  NPDF_SIGNATURE_VALID,
  NPDF_SIGNATURE_INVALID,
} npdf_signature_status;

typedef struct {
  npdf_signature_status status;
  int content_unchanged; /* the signed digest is that of the content */
  int key_matches;       /* signed with the key of the signer's certificate */
  int covers_file;       /* nothing was added to the file after signing */
  int weak;              /* SHA-1, for which false content can be made */
  int is_timestamp;      /* a timestamp for the document, not a signature */
  int has_timestamp;
  int timestamp_valid;     /* it is for this signature and unchanged */
  char signer[256];        /* the name in the certificate, usually UTF-8 */
  char signing_time[32];   /* what the signer claims, "YYMMDDhhmmssZ" or with a
                            * four-digit year; the time of a timestamp */
  char timestamp_time[32]; /* "YYYYMMDDhhmmssZ" */
  char timestamp_authority[256];
  char digest[16]; /* "SHA-256" */
  char key[16];    /* "RSA", "RSA-PSS", "ECDSA" */
  char reason[160]; /* why the status is not VALID */
  size_t certificate_size; /* 0 if missing or too long */
  uint8_t certificate[NPDF_SIGNATURE_MAX_CERTIFICATE]; /* the signer's (DER) */
} npdf_signature_check;

/* Check the signature that a /ByteRange belongs to. `pdf` is the file as it is
 * stored: for an encrypted one, not a decrypted copy. The signature is read from
 * the gap in the range, which may hold nothing else. For the certificate, see
 * npdf_signature_check_trust. */
npdf_signature_status npdf_signature_verify(const uint8_t *__counted_by(size) pdf, size_t size,
                                            const size_t byte_range[4],
                                            npdf_signature_check *result);

typedef struct {
  size_t byte_range[4];
} npdf_signature_range;

typedef enum {
  NPDF_REVOCATION_UNKNOWN = 0, /* nothing current about a certificate that counts */
  NPDF_REVOCATION_NONE,        /* none had been revoked at `time` */
  NPDF_REVOCATION_REVOKED,     /* so it is not trusted, see `reason` */
} npdf_revocation;

typedef struct {
  int checked; /* the signature is valid and there are certificates to compare with */
  int trusted;
  int proven;   /* `time` is from trusted timestamps, otherwise it is `now` */
  int64_t time; /* when the certificates had to be valid, in seconds since 1970 */
  char root[256];             /* the trusted certificate it leads to */
  char reason[192];           /* why it is not trusted */
  char timestamp_reason[192]; /* why a timestamp does not prove the time */
  npdf_revocation revocation; /* about the signer's certificates and, if they prove the
                               * time, those of timestamps */
  char revocation_note[192];  /* what is not known, or was revoked after `time` */
} npdf_signature_trust;

/* Does the signer's certificate lead to one of `roots` (PEM text, or a single
 * certificate in DER)? Certificates must have been valid when the document was signed,
 * if that is proven by a timestamp in the signature or by a later timestamp for the
 * document; else at `now`. The time that the signer claims proves nothing. Timestamps
 * must be trusted by `roots` as well.
 *
 * `all` are the /ByteRanges of all signatures and timestamps in the document, in any
 * order; without them, only a timestamp in the signature itself counts.
 *
 * `evidence` are more certificates, revocation lists and OCSP responses, as
 * npdf_document_validation_data (npdf-dss.h) finds them; they are used with those in the
 * signature. Only what the issuer of a certificate signed counts. Nothing is fetched,
 * and a certificate that nothing is known about can still be trusted: see
 * result->revocation. Returns result->trusted. */
int npdf_signature_check_trust(const uint8_t *__counted_by(size) pdf, size_t size,
                               const size_t byte_range[4],
                               const npdf_signature_range *_Nullable __counted_by(count) all,
                               size_t count, const uint8_t *__counted_by(roots_size) roots,
                               size_t roots_size,
                               const uint8_t *_Nullable __counted_by(evidence_size) evidence,
                               size_t evidence_size, int64_t now,
                               npdf_signature_trust *result);

typedef struct {
  uint8_t *_Nullable _Owned __counted_by_or_null(size) data;
  size_t size;
} npdf_signature_data;

/* The signature that `byte_range` leaves out (CMS, with its padding), into the empty `out`;
 * free its data. Returns 1 on success. */
int npdf_signature_contents(const uint8_t *__counted_by(size) pdf, size_t size,
                            const size_t byte_range[4], npdf_signature_data *out);

typedef enum {
  NPDF_FETCH_CERTIFICATE = 0, /* GET: the certificate of an issuer */
  NPDF_FETCH_CRL,             /* GET */
  NPDF_FETCH_OCSP,            /* POST `body` as application/ocsp-request */
} npdf_fetch_kind;

typedef struct {
  npdf_fetch_kind kind;
  char url[512]; /* http or https; comes from a certificate that anyone can have made */
  uint8_t body[256];
  size_t body_size;
} npdf_signature_fetch;

/* What to download so that npdf_signature_check_trust can tell whether a certificate of
 * this signature or its timestamp was revoked. This library downloads nothing. The
 * parameters are those of npdf_signature_check_trust; `out` receives at most `max`
 * entries. OCSP and CRL are both listed for a certificate: one of them will do.
 *
 * Add each answer with npdf_validation_data_add (npdf-dss.h) and call this again with the
 * result as `evidence`, as the certificate of an issuer can lead to more, until it returns
 * 0 or an answer that did not help is asked for again. Then store it with
 * npdf_writer_add_validation_data. Returns how many entries there are, 0 for a signature
 * that is not valid. */
size_t npdf_signature_fetches(const uint8_t *__counted_by(size) pdf, size_t size,
                              const size_t byte_range[4],
                              const npdf_signature_range *_Nullable __counted_by(count) all,
                              size_t count, const uint8_t *__counted_by(roots_size) roots,
                              size_t roots_size,
                              const uint8_t *_Nullable __counted_by(evidence_size) evidence,
                              size_t evidence_size, int64_t now,
                              npdf_signature_fetch *__counted_by(max) out, size_t max);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_SIGN_VERIFY_H_ */
