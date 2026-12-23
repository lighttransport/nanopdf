/* SPDX-License-Identifier: Apache-2.0
 * sign_cms_helper.h — test-only CMS helper (host-compiled; see .c). Declared
 * legacy so Safe-C callers link against the plain symbols. */
#ifndef SIGN_CMS_HELPER_H_
#define SIGN_CMS_HELPER_H_
#include <stddef.h>
#include <stdint.h>
#if defined(__SAFE_C__)
#pragma clang safe_c legacy
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* Detached CMS SignedData over `content` (malloc'd into *out). 1 on success. */
int sign_helper_cms(const uint8_t* content, size_t len, uint8_t** out, size_t* out_len);
/* 1 when `cms` is a valid signature by the test signer over `content`. */
int sign_helper_verify(const uint8_t* cms, size_t cms_len, const uint8_t* content,
                       size_t len);
/* Sign the /ByteRange `br` of a prepared PDF; the CMS goes to out[0..cap).
 * Returns its length (0 on failure). */
size_t sign_helper_cms_pdf(const uint8_t* pdf, size_t size, const size_t br[4], uint8_t* out,
                           size_t cap);
/* 1 when the /Contents CMS of a signed PDF verifies over its /ByteRange. */
/* Common name the verified certificate must have (default: the helper's). */
void sign_helper_expect_signer(const char* cn);
int sign_helper_verify_pdf(const uint8_t* pdf, size_t size, const size_t br[4]);
/* Answer a timestamp request as an authority would, at `time` ("YYYYMMDDhhmmssZ").
 * Returns the size of the response, 0 on failure. */
size_t sign_helper_timestamp(const uint8_t* request, size_t len, const char* time,
                             uint8_t* out, size_t cap);
/* The certificate that issued the one for timestamps (PEM). Returns its size. */
size_t sign_helper_root(uint8_t* out, size_t cap);
#ifdef __cplusplus
}
#endif
#endif
