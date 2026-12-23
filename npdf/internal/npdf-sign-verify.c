/* SPDX-License-Identifier: Apache-2.0
 * npdf-sign-verify.c — see npdf-sign-verify.h
 */
#include "npdf-sign-verify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ncrypto/nc_cms_verify.h"

static int hex_digit(uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int is_space(uint8_t c) {
  return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0;
}

/* Decode the hex string that fills [from, to), with or without its brackets.
 * Returns 0 if there is anything else. */
static int read_gap(const uint8_t *__counted_by(size) pdf, size_t size, size_t from, size_t to,
                    uint8_t *__counted_by(cap) out, size_t cap, size_t *length) {
  size_t n = 0;
  int high = -1;
  if (from >= to || to > size) return 0;
  if (pdf[from] == '<') {
    if (to - from < 2 || pdf[to - 1] != '>') return 0;
    ++from;
    --to;
  } else if (from == 0 || to == size || pdf[from - 1] != '<' || pdf[to] != '>') {
    return 0;
  }
  for (size_t i = from; i < to; ++i) {
    if (is_space(pdf[i])) continue;
    int d = hex_digit(pdf[i]);
    if (d < 0) return 0;
    if (high < 0) {
      high = d;
      continue;
    }
    if (n == cap) return 0;
    out[n++] = (uint8_t)(high * 16 + d);
    high = -1;
  }
  if (high >= 0) {
    if (n == cap) return 0;
    out[n++] = (uint8_t)(high * 16);
  }
  *length = n;
  return n > 0;
}

/* Text of a plain C struct: ends in 0 within its array. */
static void copy_name(char *__counted_by(size) to, const char *__counted_by(size) from,
                      size_t size) {
  npdf_memcpy_bytes(to, from, size);
  to[size - 1] = 0;
}

__unsafe static int run_check(nc_cms_verify_info *info, const uint8_t *__counted_by(cms_size) cms,
                              size_t cms_size, const uint8_t *__counted_by(a_size) a, size_t a_size,
                              const uint8_t *__counted_by(b_size) b, size_t b_size,
                              npdf_signature_check *result) {
  size_t length = 0;
  int bad = nc_cms_verify(info, cms, cms_size, a, a_size, b, b_size, result->certificate,
                          NPDF_SIGNATURE_MAX_CERTIFICATE, &length);
  result->certificate_size = length <= NPDF_SIGNATURE_MAX_CERTIFICATE ? length : 0;
  return !bad;
}

static npdf_signature_status finish(npdf_signature_check *result, npdf_signature_status status,
                                    const char *__null_terminated reason) {
  result->status = status;
  snprintf(result->reason, sizeof(result->reason), "%s", reason);
  return status;
}

npdf_signature_status npdf_signature_verify(const uint8_t *__counted_by(size) pdf, size_t size,
                                            const size_t byte_range[4],
                                            npdf_signature_check *result) {
  *result = (npdf_signature_check){0};
  const size_t start = byte_range[0], first = byte_range[1];
  const size_t second = byte_range[2], rest = byte_range[3];
  if (start != 0 || first > size || second > size || first >= second || rest > size - second)
    return finish(result, NPDF_SIGNATURE_INVALID, "the signed range does not fit the file");

  const size_t cap = (second - first) / 2 + 1;
  uint8_t *__bidi_indexable cms = (uint8_t *)malloc(cap);
  if (!cms) return finish(result, NPDF_SIGNATURE_UNKNOWN, "out of memory");
  size_t cms_size = 0;
  if (!read_gap(pdf, size, first, second, cms, cap, &cms_size)) {
    free(cms);
    return finish(result, NPDF_SIGNATURE_INVALID,
                  "the unsigned part of the file holds more than the signature");
  }

  /* Line ends after the signed part are not content. */
  size_t end = second + rest;
  while (end < size && is_space(pdf[end])) ++end;
  result->covers_file = end == size;

  nc_cms_verify_info info = {0};
  int parsed = run_check(&info, cms, cms_size, pdf, first,
                         pdf + second, rest, result);
  free(cms);
  result->content_unchanged = info.digest_valid;
  result->key_matches = info.signature_valid;
  result->is_timestamp = info.is_timestamp;
  result->has_timestamp = info.has_timestamp;
  result->timestamp_valid = info.timestamp_valid;
  copy_name(result->signer, info.signer_cn, sizeof(result->signer));
  copy_name(result->signing_time, info.signing_time, sizeof(result->signing_time));
  copy_name(result->timestamp_time, info.timestamp_time, sizeof(result->timestamp_time));
  copy_name(result->timestamp_authority, info.timestamp_authority,
            sizeof(result->timestamp_authority));
  copy_name(result->digest, info.digest_algorithm, sizeof(result->digest));
  copy_name(result->key, info.key_algorithm, sizeof(result->key));
  copy_name(result->reason, info.error, sizeof(result->reason));
  result->weak = npdf_memcmp_bytes(result->digest, "SHA-1", 6) == 0;

  if (parsed && info.signature_valid && info.digest_valid)
    result->status = NPDF_SIGNATURE_VALID;
  else
    result->status = !parsed || info.unsupported ? NPDF_SIGNATURE_UNKNOWN : NPDF_SIGNATURE_INVALID;
  return result->status;
}
