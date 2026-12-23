/* SPDX-License-Identifier: Apache-2.0
 * npdf-timestamp.c — see npdf-timestamp.h
 */
#include "npdf-timestamp.h"

#include <stdlib.h>

#include "ncrypto/nc_cms_verify.h"
#include "ncrypto/nc_timestamp.h"
#include "npdf-sign-verify.h"

static int range_fits(size_t size, const size_t range[4]) {
  return range[0] == 0 && range[1] < range[2] && range[2] <= size &&
         range[3] == size - range[2] && range[2] - range[1] > 2;
}

__unsafe static size_t run_request(const uint8_t *__counted_by(a_size) a, size_t a_size,
                                   const uint8_t *__counted_by(b_size) b, size_t b_size,
                                   uint64_t nonce, uint8_t *__counted_by(cap) out, size_t cap) {
  return nc_timestamp_request(a, a_size, b, b_size, nonce, out, cap);
}

size_t npdf_timestamp_request(const uint8_t *__counted_by(size) pdf, size_t size,
                              const size_t byte_range[4], uint64_t nonce,
                              uint8_t *__counted_by(cap) out, size_t cap) {
  if (!range_fits(size, byte_range)) return 0;
  return run_request(pdf, byte_range[1], pdf + byte_range[2], byte_range[3], nonce, out, cap);
}

__unsafe static nc_timestamp_status run_token(const uint8_t *__counted_by(size) response,
                                              size_t size, uint64_t nonce,
                                              uint8_t *__counted_by(cap) token, size_t cap,
                                              size_t *token_size) {
  return nc_timestamp_token(response, size, nonce, token, cap, token_size);
}

static npdf_timestamp_status token_status(nc_timestamp_status status) {
  switch (status) {
    case NC_TIMESTAMP_OK: return NPDF_TIMESTAMP_OK;
    case NC_TIMESTAMP_REFUSED: return NPDF_TIMESTAMP_REFUSED;
    case NC_TIMESTAMP_TOO_LARGE: return NPDF_TIMESTAMP_TOO_LARGE;
    default: return NPDF_TIMESTAMP_BAD;
  }
}

npdf_timestamp_status npdf_timestamp_embed(uint8_t *__counted_by(size) pdf, size_t size,
                                           const size_t byte_range[4],
                                           const uint8_t *__counted_by(response_size) response,
                                           size_t response_size, uint64_t nonce) {
  if (!range_fits(size, byte_range)) return NPDF_TIMESTAMP_ERROR;
  const size_t first = byte_range[1] + 1, end = byte_range[2] - 1;
  if (pdf[first - 1] != '<' || pdf[end] != '>') return NPDF_TIMESTAMP_ERROR;
  for (size_t i = first; i < end; ++i)
    if (pdf[i] != '0') return NPDF_TIMESTAMP_ERROR; /* filled already */

  const size_t cap = (end - first) / 2;
  size_t token_size = 0;
  uint8_t *_Owned _Nullable __bidi_indexable token = (uint8_t *)malloc(cap + 1);
  npdf_signature_check *check = (npdf_signature_check *)malloc(sizeof(*check));
  npdf_timestamp_status status = NPDF_TIMESTAMP_ERROR;
  if (token && check) {
    status = token_status(run_token(response, response_size, nonce, token, cap, &token_size));
    if (status == NPDF_TIMESTAMP_OK &&
        (!npdf_signature_embed(pdf, size, byte_range, token, token_size) ||
         npdf_signature_verify(pdf, size, byte_range, check) != NPDF_SIGNATURE_VALID ||
         !check->is_timestamp)) {
      for (size_t i = first; i < end; ++i) pdf[i] = '0';
      status = NPDF_TIMESTAMP_BAD;
    }
  }
  free(check);
  free(token);
  return status;
}

#define MAX_SIGNATURE_VALUE 1024u

__unsafe static size_t run_value(const uint8_t *__counted_by(size) cms, size_t size,
                                 uint8_t *__counted_by(cap) out, size_t cap) {
  return nc_cms_signature_value(cms, size, out, cap);
}

__unsafe static size_t run_add(const uint8_t *__counted_by(size) cms, size_t size,
                               const uint8_t *__counted_by(token_size) token, size_t token_size,
                               uint8_t *__counted_by(cap) out, size_t cap) {
  return nc_cms_add_timestamp(cms, size, token, token_size, out, cap);
}

size_t npdf_signature_timestamp_request(const uint8_t *__counted_by(size) pdf, size_t size,
                                        const size_t byte_range[4], uint64_t nonce,
                                        uint8_t *__counted_by(cap) out, size_t cap) {
  npdf_signature_data cms = {0};
  uint8_t value[MAX_SIGNATURE_VALUE];
  size_t n = 0;
  if (range_fits(size, byte_range) && npdf_signature_contents(pdf, size, byte_range, &cms) &&
      cms.data)
    n = run_value(cms.data, cms.size, value, sizeof(value));
  free(_Take(cms.data));
  return n ? run_request(value, n, value, 0, nonce, out, cap) : 0;
}

npdf_timestamp_status npdf_signature_timestamp_embed(
    uint8_t *__counted_by(size) pdf, size_t size, const size_t byte_range[4],
    const uint8_t *__counted_by(response_size) response, size_t response_size, uint64_t nonce) {
  if (!range_fits(size, byte_range)) return NPDF_TIMESTAMP_ERROR;
  const size_t first = byte_range[1] + 1, end = byte_range[2] - 1, gap = end - first;
  if (pdf[first - 1] != '<' || pdf[end] != '>') return NPDF_TIMESTAMP_ERROR;
  const size_t cap = gap / 2;
  npdf_signature_data cms = {0};
  if (!npdf_signature_contents(pdf, size, byte_range, &cms) || !cms.data) {
    free(_Take(cms.data));
    return NPDF_TIMESTAMP_ERROR;
  }
  size_t token_size = 0;
  uint8_t *_Owned _Nullable __bidi_indexable token = (uint8_t *)malloc(cap + 1);
  uint8_t *_Owned _Nullable __bidi_indexable both = (uint8_t *)malloc(cap + 1);
  uint8_t *_Owned _Nullable __bidi_indexable old = (uint8_t *)malloc(gap);
  npdf_signature_check *check = (npdf_signature_check *)malloc(sizeof(*check));
  npdf_timestamp_status status = NPDF_TIMESTAMP_ERROR;
  if (token && both && old && check)
    status = token_status(run_token(response, response_size, nonce, token, cap, &token_size));
  if (status == NPDF_TIMESTAMP_OK && token && both && old && check) {
    const size_t n = run_add(cms.data, cms.size, token, token_size, both, cap);
    if (n == 0) {
      status = NPDF_TIMESTAMP_ERROR;
    } else if (n > cap) {
      status = NPDF_TIMESTAMP_TOO_LARGE;
    } else {
      npdf_memcpy_bytes(old, pdf + first, gap);
      for (size_t i = first; i < end; ++i) pdf[i] = '0';
      if (!npdf_signature_embed(pdf, size, byte_range, both, n) ||
          npdf_signature_verify(pdf, size, byte_range, check) == NPDF_SIGNATURE_INVALID ||
          !check->timestamp_valid) {
        npdf_memcpy_bytes(pdf + first, old, gap);
        status = NPDF_TIMESTAMP_BAD;
      }
    }
  }
  free(check);
  free(old);
  free(both);
  free(token);
  free(_Take(cms.data));
  return status;
}
