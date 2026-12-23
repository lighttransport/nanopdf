/* SPDX-License-Identifier: Apache-2.0
 * Verify a CMS / PKCS#7 SignedData signature: plain buffers in and out. */
#ifndef NCRYPTO_NC_CMS_VERIFY_H_
#define NCRYPTO_NC_CMS_VERIFY_H_

#include <stddef.h>
#include <stdint.h>

/* Plain C: Safe-C callers link against the plain symbol. */
#if defined(__SAFE_C__)
#pragma clang safe_c legacy
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  int parsed;            /* the CMS structure parsed */
  int signature_valid;   /* made with the key of the signer's certificate */
  int digest_valid;      /* the signed digest is that of the content */
  char signer_cn[256];   /* the signer's name, as the certificate has it */
  char digest_algorithm[16];   /* e.g. "SHA-256"; "" if not known */
  char signing_time[32];       /* signingTime signed attribute (raw) */
  int has_timestamp;
  char timestamp_time[32];     /* RFC 3161 TSTInfo genTime (raw) */
  char timestamp_authority[256];
  char error[160];       /* why it is not valid or cannot be checked */
  int unsupported;       /* uses something not implemented: neither good nor bad */
  char key_algorithm[16];      /* "RSA", "RSA-PSS" or "ECDSA" */
  int is_timestamp;      /* itself an RFC 3161 token over the content */
  int timestamp_valid;   /* the timestamp is for this signature and valid */
  int weak;              /* depends on SHA-1 */
} nc_cms_verify_info;

/* Verify @cms_der (DER or BER, zero padding may follow) over the detached
 * content @a followed by @b. RSA (PKCS#1 v1.5 and PSS, up to 4096 bits) and ECDSA
 * (P-256, P-384) with SHA-1, SHA-256, SHA-384 or SHA-512; one signer. An RFC 3161
 * token, which has its own content, is checked to be for this content.
 *
 * It is good if both signature_valid and digest_valid are set. Whether the
 * signer's certificate can be trusted, was valid at the time or is meant for
 * signing is not checked: that certificate goes to @cert if it fits, its size to
 * @cert_len (0 if it is not there). @cert and @cert_len may be NULL.
 *
 * Returns 0, or 1 if @cms_der cannot be parsed. */
int nc_cms_verify(nc_cms_verify_info* info, const uint8_t* cms_der, size_t cms_len,
                  const uint8_t* a, size_t a_len, const uint8_t* b, size_t b_len,
                  uint8_t* cert, size_t cert_cap, size_t* cert_len);

/* Copy the signature value of @cms_der, which is what a timestamp in it is for, to @out.
 * Returns its size; 0 if there is not exactly one signer or it does not fit. */
size_t nc_cms_signature_value(const uint8_t* cms_der, size_t cms_len, uint8_t* out, size_t cap);

/* Write @cms_der with the timestamp @token (DER) added to its unsigned attributes, which
 * leaves the signature valid, to @out. Returns the size, which can be more than @cap:
 * nothing is written then. 0 if it cannot be done, or it has a timestamp already. Neither
 * signature is checked. */
size_t nc_cms_add_timestamp(const uint8_t* cms_der, size_t cms_len, const uint8_t* token,
                            size_t token_len, uint8_t* out, size_t cap);

/* Whether certificates have been revoked. */
typedef enum {
  NC_REVOCATION_UNKNOWN = 0, /* nothing current about it */
  NC_REVOCATION_GOOD,        /* not revoked at that time */
  NC_REVOCATION_REVOKED
} nc_revocation;

typedef struct {
  int checked;      /* the signature is good and there are roots to compare with */
  int trusted;
  int64_t time;     /* when the certificates had to be valid (seconds since 1970) */
  int64_t proven_time; /* when it existed according to a trusted timestamp, or 0 */
  char root_cn[256];   /* the trusted certificate */
  char reason[192];    /* why it is not trusted */
  char timestamp_reason[192]; /* why its timestamp proves nothing, if it has one */
  nc_revocation revocation;  /* of its chain and that of a timestamp that counts */
  char revocation_note[192]; /* what is not known, or was revoked later */
} nc_cms_trust_info;

/* Does the certificate of the signature, checked as by nc_cms_verify, lead to one
 * in @roots (PEM, any number, or one in DER)? The certificates must have been valid
 * at the time of signing if a timestamp in the signature proves it; the timestamp's
 * own at @at, which is now or when the signature is known to have existed. Without a
 * trusted timestamp they must be valid at @at: the time that the signer claims is not
 * used. For an RFC 3161 token, the certificate must be meant for timestamps.
 *
 * None may have been revoked at that time, according to the CRLs and OCSP responses in
 * the signature and in @evidence (see nc_check_revocation, may be NULL), where missing
 * certificates are looked for as well. That nothing is known does not make a certificate
 * untrusted: see trust->revocation. Returns trust->trusted. */
int nc_cms_check_trust(nc_cms_trust_info* trust, const uint8_t* cms_der, size_t cms_len,
                       const uint8_t* a, size_t a_len, const uint8_t* b, size_t b_len,
                       const uint8_t* roots, size_t roots_len,
                       const uint8_t* evidence, size_t evidence_len, int64_t at);

/* Something to download for checking a signature later. */
typedef enum {
  NC_FETCH_CERTIFICATE = 0, /* GET: the certificate of an issuer */
  NC_FETCH_CRL,             /* GET */
  NC_FETCH_OCSP             /* POST @body as application/ocsp-request */
} nc_fetch_kind;

typedef struct {
  nc_fetch_kind kind;
  char url[512]; /* http or https, printable ASCII without spaces */
  uint8_t body[256];
  size_t body_len;
} nc_cms_fetch;

/* What is missing in the signature and in @evidence to know whether the certificates of a
 * good signature were revoked at @at, and that of its timestamp at @now. A missing issuer
 * comes first: call again with its certificate added to @evidence. OCSP and CRL are both
 * listed; one of them will do. Returns how many are written to @out. */
size_t nc_cms_list_fetches(const uint8_t* cms_der, size_t cms_len, const uint8_t* a,
                           size_t a_len, const uint8_t* b, size_t b_len,
                           const uint8_t* roots, size_t roots_len, const uint8_t* evidence,
                           size_t evidence_len, int64_t at, int64_t now, nc_cms_fetch* out,
                           size_t max);

#ifdef __cplusplus
}
#endif

#endif /* NCRYPTO_NC_CMS_VERIFY_H_ */
