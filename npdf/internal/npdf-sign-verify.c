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

typedef enum { LOAD_OK, LOAD_NO_MEMORY, LOAD_BAD_RANGE, LOAD_BAD_GAP } load_status;

/* The signature that `byte_range` leaves out, into the empty `out`. */
static load_status load_signature(const uint8_t *__counted_by(size) pdf, size_t size,
                                  const size_t byte_range[4], npdf_signature_data *out) {
  const size_t first = byte_range[1], second = byte_range[2], rest = byte_range[3];
  if (byte_range[0] != 0 || first > size || second > size || first >= second ||
      rest > size - second)
    return LOAD_BAD_RANGE;
  const size_t cap = (second - first) / 2 + 1;
  uint8_t *_Owned _Nullable __bidi_indexable data = (uint8_t *)malloc(cap);
  size_t n = 0;
  if (!data) return LOAD_NO_MEMORY;
  if (!read_gap(pdf, size, first, second, data, cap, &n)) {
    free(data);
    return LOAD_BAD_GAP;
  }
  free(_Take(out->data));
  out->data = _Take(data);
  out->size = n;
  return LOAD_OK;
}

int npdf_signature_contents(const uint8_t *__counted_by(size) pdf, size_t size,
                            const size_t byte_range[4], npdf_signature_data *out) {
  return load_signature(pdf, size, byte_range, out) == LOAD_OK;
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
  const size_t first = byte_range[1], second = byte_range[2], rest = byte_range[3];
  npdf_signature_data cms = {0};
  const load_status loaded = load_signature(pdf, size, byte_range, &cms);
  if (loaded != LOAD_OK || !cms.data) {
    free(_Take(cms.data));
    if (loaded == LOAD_BAD_RANGE)
      return finish(result, NPDF_SIGNATURE_INVALID, "the signed range does not fit the file");
    if (loaded == LOAD_BAD_GAP)
      return finish(result, NPDF_SIGNATURE_INVALID,
                    "the unsigned part of the file holds more than the signature");
    return finish(result, NPDF_SIGNATURE_UNKNOWN, "out of memory");
  }

  /* Line ends after the signed part are not content. */
  size_t end = second + rest;
  while (end < size && is_space(pdf[end])) ++end;
  result->covers_file = end == size;

  nc_cms_verify_info info = {0};
  int parsed = run_check(&info, cms.data, cms.size, pdf, first, pdf + second, rest, result);
  free(_Take(cms.data));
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
  result->weak = info.weak;

  if (parsed && info.signature_valid && info.digest_valid)
    result->status = NPDF_SIGNATURE_VALID;
  else
    result->status = !parsed || info.unsupported ? NPDF_SIGNATURE_UNKNOWN : NPDF_SIGNATURE_INVALID;
  return result->status;
}

__unsafe static void run_trust(nc_cms_trust_info *info,
                               const uint8_t *__counted_by(cms_size) cms, size_t cms_size,
                               const uint8_t *__counted_by(a_size) a, size_t a_size,
                               const uint8_t *__counted_by(b_size) b, size_t b_size,
                               const uint8_t *__counted_by(roots_size) roots, size_t roots_size,
                               const uint8_t *_Nullable __counted_by(evidence_size) evidence,
                               size_t evidence_size, int64_t at) {
  nc_cms_check_trust(info, cms, cms_size, a, a_size, b, b_size, roots, roots_size, evidence,
                     evidence_size, at);
}

static int trust_at(const uint8_t *__counted_by(size) pdf, size_t size, const size_t range[4],
                    const uint8_t *__counted_by(roots_size) roots, size_t roots_size,
                    const uint8_t *_Nullable __counted_by(evidence_size) evidence,
                    size_t evidence_size, int64_t at, nc_cms_trust_info *info) {
  npdf_signature_data cms = {0};
  *info = (nc_cms_trust_info){0};
  if (load_signature(pdf, size, range, &cms) == LOAD_OK && cms.data)
    run_trust(info, cms.data, cms.size, pdf, range[1], pdf + range[2], range[3], roots,
              roots_size, evidence, evidence_size, at);
  free(_Take(cms.data));
  return info->trusted;
}

/* Timestamps looked at, latest first: enough for one every year for decades. */
#define MAX_TIMESTAMPS 64

int npdf_signature_check_trust(const uint8_t *__counted_by(size) pdf, size_t size,
                               const size_t byte_range[4],
                               const npdf_signature_range *_Nullable __counted_by(count) all,
                               size_t count, const uint8_t *__counted_by(roots_size) roots,
                               size_t roots_size,
                               const uint8_t *_Nullable __counted_by(evidence_size) evidence,
                               size_t evidence_size, int64_t now,
                               npdf_signature_trust *result) {
  *result = (npdf_signature_trust){0};
  result->time = now;
  npdf_signature_check *check = (npdf_signature_check *)malloc(sizeof(*check));
  if (!check) return 0;
  if (npdf_signature_verify(pdf, size, byte_range, check) != NPDF_SIGNATURE_VALID) {
    snprintf(result->reason, sizeof(result->reason), "the signature is not valid");
    free(check);
    return 0;
  }

  /* What a timestamp for the document covers existed at its time, earlier timestamps
   * included: those need only have been good then. */
  nc_cms_trust_info info = {0};
  char unknown[192] = {0}; /* about a timestamp that counts */
  int64_t at = now;
  size_t covered = size; /* everything before existed at `at` */
  size_t last = (size_t)-1;
  for (int k = 0; all && k < MAX_TIMESTAMPS; ++k) {
    size_t best = count, end = 0;
    for (size_t i = 0; i < count; ++i) {
      const size_t to = all[i].byte_range[1];
      if (to >= last || to <= end || to < byte_range[2]) continue;
      best = i;
      end = to;
    }
    if (best == count) break;
    last = end;
    size_t range[4];
    for (int i = 0; i < 4; ++i) range[i] = all[best].byte_range[i];
    if (range[2] > covered) continue;
    if (npdf_signature_verify(pdf, size, range, check) != NPDF_SIGNATURE_VALID ||
        !check->is_timestamp)
      continue;
    if (trust_at(pdf, size, range, roots, roots_size, evidence, evidence_size, at, &info) &&
        info.proven_time > 0) {
      if (info.revocation == NC_REVOCATION_UNKNOWN && !unknown[0])
        copy_name(unknown, info.revocation_note, sizeof(unknown));
      at = info.proven_time;
      covered = range[1];
      result->proven = 1;
    } else {
      copy_name(result->timestamp_reason, info.reason, sizeof(result->timestamp_reason));
    }
  }
  free(check);

  trust_at(pdf, size, byte_range, roots, roots_size, evidence, evidence_size, at, &info);
  result->checked = info.checked;
  result->trusted = info.trusted;
  result->time = info.proven_time > 0 ? info.proven_time : at;
  if (info.proven_time > 0) result->proven = 1;
  copy_name(result->root, info.root_cn, sizeof(result->root));
  copy_name(result->reason, info.reason, sizeof(result->reason));
  if (info.revocation == NC_REVOCATION_REVOKED)
    result->revocation = NPDF_REVOCATION_REVOKED;
  else if (info.revocation == NC_REVOCATION_GOOD && !unknown[0])
    result->revocation = NPDF_REVOCATION_NONE;
  copy_name(result->revocation_note, info.revocation_note, sizeof(result->revocation_note));
  if (info.revocation == NC_REVOCATION_GOOD && unknown[0])
    copy_name(result->revocation_note, unknown, sizeof(result->revocation_note));
  if (result->proven)
    result->timestamp_reason[0] = 0;
  else if (info.timestamp_reason[0])
    copy_name(result->timestamp_reason, info.timestamp_reason,
              sizeof(result->timestamp_reason));
  return result->trusted;
}

#define MAX_FETCHES 32

typedef struct {
  nc_cms_fetch items[MAX_FETCHES];
} fetch_buffer;

__unsafe static size_t run_fetches(fetch_buffer *found,
                                   const uint8_t *__counted_by(cms_size) cms, size_t cms_size,
                                   const uint8_t *__counted_by(a_size) a, size_t a_size,
                                   const uint8_t *__counted_by(b_size) b, size_t b_size,
                                   const uint8_t *__counted_by(roots_size) roots,
                                   size_t roots_size,
                                   const uint8_t *_Nullable __counted_by(evidence_size) evidence,
                                   size_t evidence_size, int64_t at, int64_t now) {
  return nc_cms_list_fetches(cms, cms_size, a, a_size, b, b_size, roots, roots_size, evidence,
                             evidence_size, at, now, found->items, MAX_FETCHES);
}

size_t npdf_signature_fetches(const uint8_t *__counted_by(size) pdf, size_t size,
                              const size_t byte_range[4],
                              const npdf_signature_range *_Nullable __counted_by(count) all,
                              size_t count, const uint8_t *__counted_by(roots_size) roots,
                              size_t roots_size,
                              const uint8_t *_Nullable __counted_by(evidence_size) evidence,
                              size_t evidence_size, int64_t now,
                              npdf_signature_fetch *__counted_by(max) out, size_t max) {
  /* When the certificates had to be good. */
  npdf_signature_trust trust = {0};
  npdf_signature_check_trust(pdf, size, byte_range, all, count, roots, roots_size, evidence,
                             evidence_size, now, &trust);
  npdf_signature_data cms = {0};
  size_t n = 0;
  fetch_buffer *found = (fetch_buffer *)malloc(sizeof(*found));
  if (found && load_signature(pdf, size, byte_range, &cms) == LOAD_OK && cms.data)
    n = run_fetches(found, cms.data, cms.size, pdf, byte_range[1], pdf + byte_range[2],
                    byte_range[3], roots, roots_size, evidence, evidence_size, trust.time, now);
  if (n > max) n = max;
  for (size_t i = 0; found && i < n; ++i) {
    out[i] = (npdf_signature_fetch){0};
    out[i].kind = found->items[i].kind == NC_FETCH_OCSP  ? NPDF_FETCH_OCSP
                  : found->items[i].kind == NC_FETCH_CRL ? NPDF_FETCH_CRL
                                                  : NPDF_FETCH_CERTIFICATE;
    copy_name(out[i].url, found->items[i].url, sizeof(out[i].url));
    npdf_memcpy_bytes(out[i].body, found->items[i].body, sizeof(out[i].body));
    out[i].body_size = found->items[i].body_len;
  }
  free(found);
  free(_Take(cms.data));
  return n;
}
