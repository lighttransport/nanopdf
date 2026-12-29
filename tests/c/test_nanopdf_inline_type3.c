/* SPDX-License-Identifier: Apache-2.0
 * Inline images, image masks and Type 3 fonts. Fixture:
 * scripts/gen-inline-type3-fixture.py; coordinates below are its page points.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                                 \
  } while (0)

static int read_file(const char *path, npdf_font_blob *out) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long end = ftell(f);
  rewind(f);
  size_t size = end > 0 ? (size_t)end : 0;
  uint8_t *b = (uint8_t *)malloc(size ? size : 1);
  size_t got = b ? fread(b, 1, size, f) : 0;
  fclose(f);
  if (!b || got != size || !size) {
    free(b);
    return 0;
  }
  free(_Take(out->data));
  out->size = size;
  out->data = b;
  return 1;
}

#define SCALE 2

typedef struct {
  size_t size;
  uint8_t *_Owned _Nullable __counted_by_or_null(size) rgb;
  uint32_t w, h;
} image;

static void render(npdf_document *doc, uint32_t page, image *out) {
  npdf_render_context *ctx = npdf_render_context_create(doc, 8u << 20);
  if (!ctx) return;
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  size_t size = 0;
  int ok = npdf_render_context_page(ctx, page, SCALE, 0, NPDF_PIXEL_FORMAT_RGB,
                                    &px, &w, &h, &size);
  CHECK(ok && px);
  if (px) {
    uint8_t *copy = (uint8_t *)malloc(size ? size : 1);
    if (copy) {
      npdf_memcpy_bytes(copy, npdf_bytes_view(px, size), size);
      free(_Take(out->rgb));
      out->size = size;
      out->rgb = copy;
    }
    free(px);
  }
  out->w = w;
  out->h = h;
  npdf_render_context_destroy(ctx);
}

/* Colour at a point, as 0xRRGGBB. */
static uint32_t at(const image *im, int x, int y) {
  size_t row = im->h - 1 - (size_t)(y * SCALE), i = (row * im->w + (size_t)(x * SCALE)) * 3;
  const uint8_t *_Nullable __bidi_indexable p = im->rgb;
  if (!p || i + 2 >= im->size) return 0xdeadbeef;
  return (uint32_t)p[i] << 16 | (uint32_t)p[i + 1] << 8 | p[i + 2];
}

/* Pixels in a rectangle that are not white. */
static size_t ink(const image *im, int x0, int y0, int x1, int y1) {
  size_t n = 0;
  for (int y = y0; y < y1; ++y)
    for (int x = x0; x < x1; ++x) n += at(im, x, y) != 0xffffff;
  return n;
}

#define RED 0xff0000u
#define GREEN 0x00ff00u
#define BLUE 0x0000ffu
#define WHITE 0xffffffu
#define TEAL 0x00ccccu

__unsafe static void check_images(npdf_image *_Owned array, uint32_t count) {
  npdf_image *__bidi_indexable images = NPDF_VIEW(npdf_image *, array, count);
  CHECK(count == 6);
  if (count == 6) {
    for (size_t i = 0; i < count; ++i) {
      CHECK(images[i].width == 2 && images[i].pixel_size >= 6);
      const uint8_t *__bidi_indexable data = images[i].pixels;
      if (!data || images[i].pixel_size < 6) continue;
      if (i < 3) CHECK(data[0] == 255 && data[5] == 255);
      if (i == 3 || i == 5) CHECK(data[2] == 255 && data[3] == 255);
      if (i == 4) CHECK(data[0] == 0 && data[3] == 200);
    }
  }
  for (uint32_t i = 0; i < count; i++) npdf_image_destroy(&images[i]);
  free(array);
}

int main(void) {
  npdf_font_blob pdf = {0};
  npdf_document_out opened = {0};
  if (!read_file("tests/fixtures/visual/test_inline_type3.pdf", &pdf) || !pdf.data) {
    fprintf(stderr, "cannot read the fixture\n");
    free(_Take(pdf.data));
    return 1;
  }
  int ok = npdf_document_open(npdf_bytes_view(pdf.data, pdf.size), pdf.size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  CHECK(ok && doc);
  if (doc) {
    npdf_value first = {0};
    CHECK(npdf_document_get_page(doc, 0, &first));
    uint32_t count = 0;
    npdf_image *_Owned _Nullable images = npdf_page_collect_images(doc, &first, &count);
    CHECK(images != NULL);
    if (images) check_images(images, count);
    npdf_value_destroy(&first);
    image p = {0};
    render(doc, 0, &p); /* inline images: raw, Flate, hex, indexed, gray, named */
    CHECK(at(&p, 20, 80) == RED && at(&p, 40, 80) == BLUE);
    CHECK(at(&p, 20, 60) == 0x7a2045 && at(&p, 40, 60) == 0x49207a);
    CHECK(at(&p, 70, 70) == RED && at(&p, 90, 70) == BLUE);
    CHECK(at(&p, 120, 70) == RED && at(&p, 140, 70) == BLUE);
    CHECK(at(&p, 20, 25) == BLUE && at(&p, 40, 25) == RED);
    CHECK(at(&p, 70, 25) == 0 && at(&p, 90, 25) == 0xc8c8c8);
    CHECK(at(&p, 120, 25) == BLUE && at(&p, 140, 25) == RED);
    CHECK(at(&p, 175, 50) == GREEN); /* what follows them */
    render(doc, 1, &p); /* padded rows */
    for (int y = 33; y < 70; y += 10) {
      CHECK(at(&p, 12, y) == 0 && at(&p, 28, y) == 0 && at(&p, 32, y) == WHITE);
      CHECK(at(&p, 62, y) == 0 && at(&p, 78, y) == 0 && at(&p, 82, y) == WHITE);
      CHECK(at(&p, 112, y) == 0 && at(&p, 134, y) == 0 && at(&p, 140, y) == WHITE);
    }
    render(doc, 2, &p); /* stencil, inverted stencil, color key, mask stream */
    CHECK(at(&p, 15, 50) == TEAL && at(&p, 35, 50) == RED);
    CHECK(at(&p, 65, 50) == RED && at(&p, 85, 50) == TEAL);
    CHECK(at(&p, 115, 50) == TEAL && at(&p, 135, 50) == BLUE);
    CHECK(at(&p, 165, 60) == RED && at(&p, 185, 60) == BLUE);
    CHECK(at(&p, 165, 40) == TEAL && at(&p, 185, 40) == TEAL);
    render(doc, 3, &p); /* shape, colored and bitmap glyphs, then other text */
    CHECK(at(&p, 25, 55) == RED && at(&p, 65, 55) == GREEN);
    CHECK(at(&p, 95, 55) == RED && at(&p, 112, 55) == WHITE);
    CHECK(ink(&p, 134, 38, 148, 54) > 20 && at(&p, 175, 55) == RED);
    render(doc, 4, &p); /* a glyph's state, clip and font do not leak */
    CHECK(at(&p, 18, 48) == 0xff00ff && at(&p, 30, 60) == WHITE);
    CHECK(at(&p, 65, 55) == RED && at(&p, 145, 55) == RED);
    CHECK(ink(&p, 90, 40, 120, 70) > 100 && at(&p, 190, 5) == RED);
    render(doc, 5, &p); /* hidden, negative size, text in itself, turned */
    CHECK(ink(&p, 0, 68, 29, 100) == 0 && at(&p, 38, 78) == RED);
    CHECK(at(&p, 92, 52) == RED && ink(&p, 0, 0, 60, 40) == 0);
    CHECK(at(&p, 117, 18) == RED && at(&p, 117, 40) == GREEN);
    free(_Take(p.rgb));
    npdf_document_close(doc);
  }
  free(_Take(pdf.data));
  if (failures) return 1;
  printf("inline images and Type 3 fonts: OK\n");
  return 0;
}
