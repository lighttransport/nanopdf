/* SPDX-License-Identifier: Apache-2.0
 * npdf-sign-pkcs12.c — see npdf-sign-pkcs12.h
 */
#include "npdf-sign-pkcs12.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ncrypto/nc_pkcs12_sign.h"
#include "npdf-text-util.h"

/* The signature of `content`; its length, 0 on failure. */
__unsafe static size_t p12_sign(const uint8_t *__counted_by(p12_size) p12, size_t p12_size,
                                const char *__null_terminated _Noescape password,
                                const uint8_t *__counted_by(size) content, size_t size,
                                const char *__counted_by(14) time_utc,
                                uint8_t *__counted_by(cap) out, size_t cap,
                                char *__counted_by(256) name) {
  const char *__bidi_indexable t = __null_terminated_to_indexable(
      __unsafe_forge_null_terminated(const char *, time_utc));
  return nc_pkcs12_sign(p12, p12_size, password, content, size, t, out, cap,
                        name, 256);
}

/* "D:YYYYMMDDHHmmSSZ", from the options or the clock. */
static int p12_time(const char *_Nullable __null_terminated given,
                             char *__counted_by(18) out) {
  if (given && given[0]) {
    if (strlen(given) != 17) return 0;
    snprintf(out, 18, "%s", given);
  } else {
    /* Days since 1970 to a date, counting years from March (no gmtime: it
     * shares a buffer, and gmtime_r is not standard C). */
    int64_t now = (int64_t)time(NULL);
    if (now < 0 || now > INT64_C(253402300799)) return 0;
    int second = (int)(now % 86400);
    int64_t days = now / 86400 + 719468;
    int64_t era = days / 146097, day = days % 146097;
    int64_t year = (day - day / 1460 + day / 36524 - day / 146096) / 365;
    day -= 365 * year + year / 4 - year / 100;
    int64_t month = (5 * day + 2) / 153;
    day -= (153 * month + 2) / 5;
    month = month < 10 ? month + 3 : month - 9;
    year += era * 400 + (month <= 2);
    char text[80];
    snprintf(text, sizeof(text), "D:%04d%02d%02d%02d%02d%02dZ", (int)year, (int)month,
             (int)day + 1, second / 3600, second / 60 % 60, second % 60);
    npdf_memcpy_bytes(out, text, 17);
    out[17] = 0;
  }
  if (out[0] != 'D' || out[1] != ':' || out[16] != 'Z') return 0;
  for (int i = 2; i < 16; ++i)
    if (out[i] < '0' || out[i] > '9') return 0;
  return 1;
}

npdf_sign_status npdf_pkcs12_signer_name(
    const uint8_t *__counted_by(p12_size) p12, size_t p12_size,
    const char *__null_terminated _Noescape password, char name[256]) {
  name[0] = 0;
  if (!p12 || !password) return NPDF_SIGN_BAD_OPTIONS;
  uint8_t *cms = (uint8_t *)malloc(NPDF_SIGN_MAX_CONTENTS);
  if (!cms) return NPDF_SIGN_BAD_OPTIONS;
  /* A trial signature, which is thrown away. */
  static const uint8_t nothing[1] = {0};
  static const char time_utc[15] = "20260101000000";
  size_t n = p12_sign(p12, p12_size, password, nothing, 0, time_utc, cms,
                      NPDF_SIGN_MAX_CONTENTS, name);
  free(cms);
  if (n) return NPDF_SIGN_OK;
  name[0] = 0;
  return NPDF_SIGN_BAD_CERTIFICATE_FILE;
}

__unsafe npdf_sign_status npdf_writer_sign_pkcs12(
    npdf_writer *w, const npdf_signature_options *options,
    const uint8_t *__counted_by(p12_size) p12, size_t p12_size,
    const char *__null_terminated _Noescape password, uint8_t *_Owned _Nullable *out,
    size_t *out_size) {
  if (*out) free(_Take(*out));
  *out_size = 0;
  if (!w || !options || !p12 || !password) return NPDF_SIGN_BAD_OPTIONS;
  char when[18] = {0}, name[256] = {0};
  if (!p12_time(options->signing_time, when)) return NPDF_SIGN_BAD_OPTIONS;

  /* A trial run checks the file and tells the name and the size. */
  uint8_t *cms = (uint8_t *)malloc(NPDF_SIGN_MAX_CONTENTS);
  if (!cms) return NPDF_SIGN_BAD_OPTIONS;
  static const uint8_t nothing[1] = {0};
  size_t cms_size = p12_sign(p12, p12_size, password, nothing, 0, &when[4], cms,
                             NPDF_SIGN_MAX_CONTENTS, name);
  if (!cms_size) {
    free(cms);
    return NPDF_SIGN_BAD_CERTIFICATE_FILE;
  }
  npdf_signature_options o = *options;
  char *_Nullable _Owned __null_terminated when_owned = npdf_strdup(when);
  char *_Nullable _Owned __null_terminated name_owned = npdf_strdup(name);
  if (!when_owned || !name_owned) {
    free(when_owned);
    free(name_owned);
    free(cms);
    return NPDF_SIGN_BAD_OPTIONS;
  }
  o.signing_time = when_owned;
  if (!o.signer_name || !o.signer_name[0])
    o.signer_name = name_owned;
  if (!o.contents_capacity) o.contents_capacity = cms_size + 256;
  if (o.contents_capacity > NPDF_SIGN_MAX_CONTENTS)
    o.contents_capacity = NPDF_SIGN_MAX_CONTENTS;

  uint8_t *__single _Owned _Nullable pdf = NULL;
  size_t size = 0, range[4] = {0, 0, 0, 0};
  int ok = npdf_writer_prepare_signature_ex(w, &o, &pdf, &size, range);
  uint8_t *content = NULL;
  if (ok && pdf) content = (uint8_t *)malloc(range[1] + range[3]);
  if (content) {
    const uint8_t *__bidi_indexable from = npdf_bytes_view(pdf, size);
    uint8_t *__bidi_indexable to = npdf_mut_bytes_view(content, range[1] + range[3]);
    npdf_memcpy_bytes(to, from, range[1]);
    npdf_memcpy_bytes(to + range[1], from + range[2], range[3]);
    cms_size = p12_sign(p12, p12_size, password, to, range[1] + range[3], &when[4], cms,
                        NPDF_SIGN_MAX_CONTENTS, name);
    ok = 0;
    if (cms_size)
      ok = npdf_signature_embed(npdf_mut_bytes_view(pdf, size), size, range, cms, cms_size);
  } else {
    ok = 0;
  }
  free(content);
  free(cms);
  free(when_owned);
  free(name_owned);
  if (!ok) {
    free(pdf);
    return NPDF_SIGN_BAD_OPTIONS;
  }
  *out = _Take(pdf);
  *out_size = size;
  return NPDF_SIGN_OK;
}

/* A number at *at, after spaces. */
static int read_number(const uint8_t *__counted_by(size) d, size_t size, size_t *at,
                       size_t *value) {
  size_t i = *at, n = 0;
  while (i < size && (d[i] == ' ' || d[i] == '\n' || d[i] == '\r' || d[i] == '\t')) i++;
  const size_t first = i;
  for (; i < size && d[i] >= '0' && d[i] <= '9'; i++) {
    if (n > (SIZE_MAX - 9) / 10) return 0;
    n = n * 10 + (size_t)(d[i] - '0');
  }
  *at = i;
  *value = n;
  return i > first;
}

int npdf_signature_last_range(const uint8_t *__counted_by(size) pdf, size_t size,
                              size_t byte_range[4]) {
  static const char kKey[] = "/ByteRange";
  if (size < 10) return 0;
  for (size_t i = size - 10 + 1; i-- > 0;) {
    if (pdf[i] != '/' || npdf_memcmp_bytes(pdf + i, kKey, 10) != 0) continue;
    size_t at = i + 10, r[4] = {0, 0, 0, 0};
    while (at < size && (pdf[at] == ' ' || pdf[at] == '[')) at++;
    int ok = 1;
    for (int k = 0; ok && k < 4; k++) ok = read_number(pdf, size, &at, &r[k]);
    if (!ok || r[0] != 0 || r[1] >= r[2] || r[2] > size || r[3] != size - r[2]) continue;
    for (int k = 0; k < 4; k++) byte_range[k] = r[k];
    return 1;
  }
  return 0;
}
