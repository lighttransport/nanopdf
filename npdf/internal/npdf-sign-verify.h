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
 * the gap in the range, which may hold nothing else. Trust in the certificate, its
 * validity period and revocation are not checked. */
npdf_signature_status npdf_signature_verify(const uint8_t *__counted_by(size) pdf, size_t size,
                                            const size_t byte_range[4],
                                            npdf_signature_check *result);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_SIGN_VERIFY_H_ */
