/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_jbig2.c — JBIG2Decode through the nanopdf-c image pipeline.
 *
 * Fixture (scripts/gen-jbig2-fixture.py): two 16x4 MMR JBIG2 images whose rows
 * are 4 white, 8 black, 4 white pixels. Im2 has valid /JBIG2Globals; Im3 has
 * malformed /JBIG2Globals and must be dropped (proves globals reach the
 * decoder). Im4 is 12 px wide (row byte padding). Checks decode + PDF
 * polarity (0 = black).
 */
#include <stdio.h>
#include <stdlib.h>

#include "npdf.h"
#include "npdf-image.h"

static _Atomic int failures = 0;
#define CHECK(cond, ...)                                            \
  do {                                                              \
    if (!(cond)) {                                                  \
      failures++;                                                   \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                               \
  } while (0)

__unsafe static npdf_image *__bidi_indexable image_view(npdf_image *p,
                                                        size_t n) {
  return NPDF_VIEW(npdf_image *, p, n ? n : 1);
}
__unsafe static void destroy_images(npdf_image *_Owned _Nullable imgs,
                                    size_t n) {
  if (!imgs) return;
  npdf_image *__bidi_indexable v = image_view(imgs, n);
  for (size_t i = 0; i < n; i++) {
    if (v[i].pixels) free(v[i].pixels);
  }
  free(imgs);
}
static int read_file(const char *path, uint8_t *_Owned _Nullable *out,
                     size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  uint8_t *b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
  if (!b) { fclose(f); return 0; }
  size_t got = fread(b, 1, (size_t)sz, f);
  fclose(f);
  if (got != (size_t)sz) { free(b); return 0; }
  if (*out) free(_Take(*out));
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

/* Rows of `w` pixels: (w-8)/2 white, 8 black, (w-8)/2 white. */
static void check_row_pattern(const npdf_image *im, uint32_t w) {
  uint32_t margin = (w - 8) / 2;
  CHECK(im->width == w && im->height == 4);
  CHECK(im->pixel_size == w * 4u * 3u);
  if (im->pixel_size != w * 4u * 3u || !im->pixels) return;
  for (uint32_t y = 0; y < 4; y++) {
    for (uint32_t x = 0; x < w; x++) {
      uint8_t v = im->pixels[(y * w + x) * 3];
      uint8_t want = (x >= margin && x < margin + 8) ? 0 : 255;
      if (v != want) {
        CHECK(v == want);
        fprintf(stderr, "  pixel (%u,%u) = %u, want %u\n", x, y, v, want);
        return;
      }
    }
  }
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "tests/fixtures/jbig2/jbig2_mmr.pdf";
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    if (data) free(_Take(data));
    return 1;
  }
  if (!data) return 1;
  npdf_document_out _doc_out = {0};
  npdf_document *__single _Owned _Nullable doc = NULL;
  const uint8_t *__bidi_indexable data_v = npdf_bytes_view(data, size);
  CHECK(npdf_document_open(data_v, size, &_doc_out));
  doc = _Take(_doc_out.doc);
  if (!doc) { free(data); return 1; }

  npdf_value page;
  npdf_value_init(&page);
  CHECK(npdf_document_get_page(doc, 0, &page));

  uint32_t n = 0;
  npdf_image *__single _Owned _Nullable imgs = npdf_page_collect_images(doc, &page, &n);
  CHECK(imgs != NULL);
  /* Im1, Im2, Im4 decode; Im3 (malformed globals) is dropped. */
  CHECK(n == 3);
  if (imgs) {
    npdf_image *__bidi_indexable imgs_v = image_view(imgs, n ? n : 1);
    if (n >= 3) {
      check_row_pattern(&imgs_v[0], 16);
      check_row_pattern(&imgs_v[1], 16);
      check_row_pattern(&imgs_v[2], 12);
    }
    destroy_images(_Take(imgs), n);
  }
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  free(data);

  printf("jbig2: %s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
