/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_flate.c — FlateDecode bounds (npdf-flate.h).
 *
 * Fixtures (scripts/gen-flate-fixtures.py):
 *   tests/fixtures/flate/zeros16m.zlib  16 MiB of zeros, level 9 (~1028:1)
 *   tests/fixtures/flate/corrupt.zlib   out-of-window distance; miniz loops
 *                                       on it, so the decoder must give up
 *                                       at the deflate expansion bound.
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "npdf-flate.h"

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

/* Inflate `path`; report success, output size, and whether every byte is 0. */
static int inflate_file(const char *__null_terminated path, size_t *out_size, int *all_zero,
                        double *seconds) {
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  int ok = read_file(path, &data, &size);
  *out_size = 0;
  *all_zero = 0;
  *seconds = 0;
  if (!data) {
    fprintf(stderr, "cannot open %s\n", path);
    failures++;
    return 0;
  }
  npdf_flate_out out = {0};
  clock_t t0 = clock();
  int inflated = ok && npdf_flate_inflate(npdf_bytes_view(data, size), size, &out);
  *seconds = (double)(clock() - t0) / CLOCKS_PER_SEC;
  free(_Take(data));
  if (out.data) {
    int zero = 1;
    for (size_t i = 0; i < out.size && zero; i++) zero = out.data[i] == 0;
    *all_zero = zero;
    *out_size = out.size;
    free(_Take(out.data));
  }
  return inflated;
}

int main(void) {
  size_t n = 0;
  int zero = 0;
  double secs = 0;
  /* Valid, maximally compressible input still decodes in full. */
  CHECK(inflate_file("tests/fixtures/flate/zeros16m.zlib", &n, &zero, &secs));
  CHECK(n == 16u * 1024u * 1024u);
  CHECK(zero);
  /* The corrupt stream fails, and quickly (it used to grow to 256 MiB). */
  CHECK(!inflate_file("tests/fixtures/flate/corrupt.zlib", &n, &zero, &secs));
  CHECK(secs < 0.5);
  printf("flate: %s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
