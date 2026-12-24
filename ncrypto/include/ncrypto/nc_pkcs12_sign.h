/* SPDX-License-Identifier: Apache-2.0
 * Sign with the key of a PKCS#12 file in one call: plain buffers in and out. */
#ifndef NCRYPTO_NC_PKCS12_SIGN_H_
#define NCRYPTO_NC_PKCS12_SIGN_H_

#include <stddef.h>
#include <stdint.h>

/* Plain C: Safe-C callers link against the plain symbol. */
#if defined(__SAFE_C__)
#pragma clang safe_c legacy
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Build a detached CMS SignedData (RSA or ECDSA) over @content into @out,
 * including the certificates of the file. @time_utc is "YYMMDDhhmmssZ".
 * Returns the DER's length; 0 if the password is wrong, the file has no RSA,
 * P-256 or P-384 key
 * with a matching certificate, or @out is too small. The signature is verified
 * before it is returned. If @cn is given, it receives the signer's common name. */
size_t nc_pkcs12_sign(const uint8_t* p12, size_t p12_len, const char* password,
                      const uint8_t* content, size_t content_len,
                      const char* time_utc, uint8_t* out, size_t out_cap,
                      char* cn, size_t cn_cap);

#ifdef __cplusplus
}
#endif

#endif /* NCRYPTO_NC_PKCS12_SIGN_H_ */
