/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_lzw.c — LZWDecode /EarlyChange and /Predictor.
 *
 * Fixtures: tests/fixtures/lzw/ (scripts/gen-lzw-fixtures.py; its encoder is
 * checked bit-for-bit against libtiff). Each NAME.lzw decodes to NAME.raw.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-filter.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                                 \
  } while (0)

static int read_file(const char *__null_terminated path, uint8_t *_Owned _Nullable *out,
                     size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  if (sz <= 0) {
    fclose(f);
    return 0;
  }
  uint8_t *b = (uint8_t *)malloc((size_t)sz);
  if (!b) {
    fclose(f);
    return 0;
  }
  size_t got = fread(b, 1, (size_t)sz, f);
  fclose(f);
  if (*out) free(_Take(*out));
  *out = b;
  *out_size = got;
  return got == (size_t)sz;
}

/* Decode tests/fixtures/lzw/NAME.lzw with `p` and compare with NAME.raw. */
static void check_case(const char *__null_terminated name, const npdf_decode_params *p) {
  char lzw_path[256], raw_path[256];
  snprintf(lzw_path, sizeof(lzw_path), "tests/fixtures/lzw/%s.lzw", name);
  snprintf(raw_path, sizeof(raw_path), "tests/fixtures/lzw/%s.raw", name);
  uint8_t *__single _Owned _Nullable in = NULL;
  uint8_t *__single _Owned _Nullable raw = NULL;
  size_t in_size = 0, raw_size = 0;
  int ok_in = read_file(lzw_path, &in, &in_size);
  int ok_raw = read_file(raw_path, &raw, &raw_size);
  if (!in) {
    if (raw) free(_Take(raw));
    fprintf(stderr, "cannot read fixture %s\n", name);
    failures++;
    return;
  }
  if (!raw || !ok_in || !ok_raw) {
    if (raw) free(_Take(raw));
    free(_Take(in));
    fprintf(stderr, "cannot read fixture %s\n", name);
    failures++;
    return;
  }
  const uint8_t *__bidi_indexable in_v = npdf_bytes_view(in, in_size);
  const uint8_t *__bidi_indexable raw_v = npdf_bytes_view(raw, raw_size);
  npdf_decode_result r = {0};
  npdf_decode_lzw(in_v, in_size, p, &r);
  int same = 0;
  if (r.success && r.length == raw_size && r.data) {
    const uint8_t *__bidi_indexable got = r.data;
    same = 1;
    for (size_t i = 0; same && i < raw_size; i++) same = got[i] == raw_v[i];
  }
  if (!same)
    fprintf(stderr, "%s: success=%d length=%zu want=%zu\n", name, r.success, r.length,
            raw_size);
  CHECK(same);
  free(_Take(r.data));
  free(_Take(in));
  free(_Take(raw));
}

static void params(npdf_decode_params *p, int predictor, int colors, int columns, int early) {
  /* Every field the LZW and predictor paths read; the rest stay zero. */
  p->predictor = predictor;
  p->colors = colors;
  p->bits_per_component = 8;
  p->columns = columns;
  p->early_change = early;
}

int main(void) {
  npdf_decode_params p = {0};
  params(&p, 1, 1, 1, 1);
  check_case("early1", &p);
  params(&p, 1, 1, 1, 0);
  check_case("early0", &p);
  params(&p, 12, 1, 64, 1); /* PNG predictors (any 10-15) read per-row tags */
  check_case("png_up", &p);
  params(&p, 2, 3, 64, 1);
  check_case("tiff2", &p);

  /* EarlyChange 1 data must not decode under EarlyChange 0. */
  uint8_t *__single _Owned _Nullable in = NULL;
  size_t in_size = 0;
  int ok_early = read_file("tests/fixtures/lzw/early1.lzw", &in, &in_size);
  CHECK(ok_early);
  if (in) {
    const uint8_t *__bidi_indexable in_v = npdf_bytes_view(in, in_size);
    npdf_decode_result r = {0};
    params(&p, 1, 1, 1, 0);
    npdf_decode_lzw(in_v, in_size, &p, &r);
    CHECK(!r.success || r.length != 32768);
    free(_Take(r.data));
  }
  if (in) free(_Take(in));

  printf("lzw: %s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
