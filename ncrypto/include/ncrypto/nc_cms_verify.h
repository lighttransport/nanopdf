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

#ifdef __cplusplus
}
#endif

#endif /* NCRYPTO_NC_CMS_VERIFY_H_ */
