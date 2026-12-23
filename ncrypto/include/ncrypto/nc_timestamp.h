/* SPDX-License-Identifier: Apache-2.0
 * Getting an RFC 3161 timestamp in terms of plain buffers: what to send, and what came
 * back. nc_rfc3161.h has the parts. */
#ifndef NCRYPTO_NC_TIMESTAMP_H_
#define NCRYPTO_NC_TIMESTAMP_H_

#include <stddef.h>
#include <stdint.h>

#if defined(__SAFE_C__)
#pragma clang safe_c legacy
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Write a request for the SHA-256 digest of @a followed by @b, which asks for the
 * authority's certificate as well. @nonce 0 leaves it out. Returns its size, 0 if it does
 * not fit. */
size_t nc_timestamp_request(const uint8_t* a, size_t a_len, const uint8_t* b, size_t b_len,
                            uint64_t nonce, uint8_t* out, size_t cap);

typedef enum {
  NC_TIMESTAMP_OK = 0,
  NC_TIMESTAMP_REFUSED,   /* the authority says no */
  NC_TIMESTAMP_BAD,       /* not an answer, or for another nonce */
  NC_TIMESTAMP_TOO_LARGE  /* @token_len says how much it needs */
} nc_timestamp_status;

/* Take the token out of a response. Its signature is not checked: see nc_cms_verify. */
nc_timestamp_status nc_timestamp_token(const uint8_t* response, size_t len, uint64_t nonce,
                                       uint8_t* token, size_t cap, size_t* token_len);

#ifdef __cplusplus
}
#endif

#endif /* NCRYPTO_NC_TIMESTAMP_H_ */
