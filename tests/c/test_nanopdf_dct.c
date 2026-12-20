/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_dct.c — differential test for the pure-C11 DCTDecode decoder
 * (npdf-dct) vs. the C API decoder (nanopdf__decode_dct).
 *
 * Usage: test_nanopdf_dct <file.jpg>...
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-dct.h"
#include "nanopdf_c.h"
#include "nanopdf_image_decoder.h"

static int failures = 0;
#define CHECK(cond, fmt, ...)                                        \
  do {                                                               \
    if (!(cond)) {                                                   \
      failures++;                                                    \
      fprintf(stderr, "FAIL %s:%d: " fmt "\n", __FILE__, __LINE__,   \
              ##__VA_ARGS__);                                        \
    }                                                                \
  } while (0)

static int read_file(const char *path, uint8_t **out, size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  uint8_t *b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
  if (!b) { fclose(f); return 0; }
  fread(b, 1, (size_t)sz, f);
  fclose(f);
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <file.jpg>...\n", argv[0]);
    return 2;
  }
  for (int a = 1; a < argc; ++a) {
    uint8_t *data = NULL;
    size_t size = 0;
    if (!read_file(argv[a], &data, &size)) {
      fprintf(stderr, "cannot open %s\n", argv[a]);
      failures++;
      continue;
    }

    uint8_t *my_pixels = NULL;
    size_t my_size = 0;
    int w1 = 0, h1 = 0, c1 = 0;
    int ok_c = npdf_dct_decode(data, size, &my_pixels, &my_size, &w1, &h1, &c1);

    nanopdf_context_options co;
    nanopdf_default_context_options(&co);
    nanopdf_context *ctx = NULL;
    uint8_t *cpp_pixels = NULL;
    size_t cpp_size = 0;
    nanopdf_context_create(&co, &ctx);
    nanopdf_status st = nanopdf__decode_dct(ctx, data, size, &cpp_pixels, &cpp_size);

    CHECK(ok_c == (st == NANOPDF_STATUS_OK),
          "%s: decode success parity (c=%d cpp=%d)", argv[a], ok_c,
          st == NANOPDF_STATUS_OK);
    if (ok_c && st == NANOPDF_STATUS_OK) {
      printf("%s: %dx%d c=%d  %zu bytes\n", argv[a], w1, h1, c1, my_size);
      CHECK(my_size == cpp_size, "%s: size mismatch (my=%zu cpp=%zu)",
            argv[a], my_size, cpp_size);
      if (my_size == cpp_size) {
        CHECK(npdf_memcmp_bytes(my_pixels, cpp_pixels, my_size) == 0,
              "%s: decoded pixels differ", argv[a]);
      }
      CHECK(my_size == (size_t)w1 * h1 * c1, "%s: size != w*h*c", argv[a]);

      for (int reduction = 2; reduction <= 8; reduction *= 2) {
        uint8_t *reduced = NULL;
        size_t reduced_size = 0;
        int rw = 0, rh = 0, rc = 0;
        int reduced_ok = npdf_dct_decode_reduced(
            data, size, reduction, &reduced, &reduced_size, &rw, &rh, &rc);
        CHECK(reduced_ok, "%s: 1/%d reduced decode failed", argv[a],
              reduction);
        if (reduced_ok) {
          CHECK(rw == (w1 + reduction - 1) / reduction,
                "%s: 1/%d width mismatch (%d)", argv[a], reduction, rw);
          CHECK(rh == (h1 + reduction - 1) / reduction,
                "%s: 1/%d height mismatch (%d)", argv[a], reduction, rh);
          CHECK(rc == c1, "%s: 1/%d channel mismatch (%d)", argv[a],
                reduction, rc);
          CHECK(reduced_size == (size_t)rw * rh * rc,
                "%s: 1/%d size mismatch (%zu)", argv[a], reduction,
                reduced_size);
          if (rc == c1) {
            unsigned int max_delta = 0;
            uint64_t total_delta = 0;
            size_t sample_count = 0;
            for (int y = 0; y < rh; ++y) {
              int source_y = y * reduction + reduction / 2;
              if (source_y >= h1) source_y = h1 - 1;
              for (int x = 0; x < rw; ++x) {
                int source_x = x * reduction + reduction / 2;
                if (source_x >= w1) source_x = w1 - 1;
                for (int channel = 0; channel < rc; ++channel) {
                  unsigned int actual =
                      reduced[((size_t)y * rw + x) * rc + channel];
                  unsigned int expected =
                      my_pixels[((size_t)source_y * w1 + source_x) * c1 +
                                channel];
                  unsigned int delta = actual > expected ? actual - expected
                                                         : expected - actual;
                  if (delta > max_delta) max_delta = delta;
                  total_delta += delta;
                  ++sample_count;
                }
              }
            }
            if (rc == 1) {
              CHECK(max_delta <= 2,
                    "%s: 1/%d grayscale sample delta too large (%u)",
                    argv[a], reduction, max_delta);
            }
            (void)total_delta;
            (void)sample_count;
          }
        }
        free(reduced);
      }
    }
    free(my_pixels);
    free(cpp_pixels);
    nanopdf_context_destroy(ctx);
    free(data);
  }
  printf(failures == 0 ? "dct differential: OK\n"
                       : "dct differential: %d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}
