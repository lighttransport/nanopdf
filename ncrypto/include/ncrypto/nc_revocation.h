/* SPDX-License-Identifier: Apache-2.0
 * Has a certificate been revoked? Answers from certificate revocation lists (CRL,
 * RFC 5280) and OCSP responses (RFC 6960) that are at hand; nothing is fetched. */
#ifndef NCRYPTO_NC_REVOCATION_H_
#define NCRYPTO_NC_REVOCATION_H_

#include <stddef.h>
#include <stdint.h>

#include "ncrypto/nc_cms_verify.h"
#include "ncrypto/nc_x509.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  int64_t revoked_at; /* seconds since 1970; also set if that was after @at; or 0 */
  int reason;         /* CRLReason, -1 if not given */
} nc_revocation_info;

/* Was @cert, issued by @issuer, revoked at time @at? @evidence is any number of CRLs,
 * OCSP responses (OCSPResponse or BasicOCSPResponse) and other DER elements, one after
 * the other. Only statements signed by the issuer, or for OCSP by a responder with a
 * certificate from it, count. That a certificate is not revoked must be said by one
 * that was current at @at or made later. Each signature that is checked lowers
 * *@budget; at 0 the rest is not looked at. */
nc_revocation nc_check_revocation(const nc_x509_cert* cert, const nc_x509_cert* issuer,
                                  const uint8_t* evidence, size_t evidence_len, int64_t at,
                                  int* budget, nc_revocation_info* info);

/* Write an OCSPRequest (DER) about @cert to @out. Returns its size, 0 if it does not fit. */
size_t nc_ocsp_request(const nc_x509_cert* cert, const nc_x509_cert* issuer, uint8_t* out,
                       size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* NCRYPTO_NC_REVOCATION_H_ */
