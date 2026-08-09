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
        CHECK(memcmp(my_pixels, cpp_pixels, my_size) == 0,
              "%s: decoded pixels differ", argv[a]);
      }
      CHECK(my_size == (size_t)w1 * h1 * c1, "%s: size != w*h*c", argv[a]);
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
