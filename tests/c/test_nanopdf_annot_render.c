/* SPDX-License-Identifier: Apache-2.0
 * Annotations on rendered pages: appearance streams, and drawings made from
 * the annotation's properties where there is none. Fixture:
 * scripts/gen-annotation-fixture.py; coordinates below are its page points.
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

int main(void) {
  npdf_font_blob pdf = {0};
  npdf_document_out opened = {0};
  if (!read_file("tests/fixtures/visual/test_annotations.pdf", &pdf) || !pdf.data) {
    fprintf(stderr, "cannot read the fixture\n");
    free(_Take(pdf.data));
    return 1;
  }
  int ok = npdf_document_open(npdf_bytes_view(pdf.data, pdf.size), pdf.size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  CHECK(ok && doc);
  if (doc) {
    image p = {0};
    render(doc, 0, &p); /* fitted to the rect; hidden ones left out */
    CHECK(at(&p, 21, 21) == RED && at(&p, 58, 78) == RED);
    CHECK(at(&p, 17, 50) == WHITE && at(&p, 63, 50) == WHITE);
    CHECK(ink(&p, 70, 0, 200, 100) == 0);
    render(doc, 1, &p); /* the matrix turns the form */
    CHECK(at(&p, 40, 30) == RED && at(&p, 40, 70) == WHITE);
    render(doc, 2, &p); /* states */
    CHECK(at(&p, 30, 50) == RED && at(&p, 90, 50) == BLUE);
    CHECK(ink(&p, 120, 0, 200, 100) == 0);
    render(doc, 3, &p); /* marks */
    CHECK(ink(&p, 14, 34, 46, 66) > 50);
    CHECK(ink(&p, 74, 34, 106, 66) == 0 && ink(&p, 68, 28, 112, 72) > 50);
    CHECK(at(&p, 150, 50) == 0);
    render(doc, 4, &p); /* alignment */
    CHECK(ink(&p, 10, 70, 60, 90) > 30 && ink(&p, 60, 70, 190, 90) == 0);
    CHECK(ink(&p, 80, 40, 120, 60) > 30 && ink(&p, 10, 40, 80, 60) == 0);
    CHECK(ink(&p, 140, 10, 190, 30) > 30 && ink(&p, 10, 10, 140, 30) == 0);
    render(doc, 5, &p); /* redrawn: gray instead of the stale red */
    CHECK(at(&p, 185, 60) == 0xe6e6e6 && ink(&p, 0, 0, 200, 28) == 0);
    int blue = 0;
    for (int x = 12; x < 120; ++x) blue += at(&p, x, 48) == BLUE;
    CHECK(blue > 3);
    render(doc, 6, &p); /* four wrapped lines inside the box */
    CHECK(ink(&p, 10, 76, 120, 90) > 50 && ink(&p, 10, 62, 120, 74) > 50);
    CHECK(ink(&p, 121, 0, 200, 100) == 0);
    render(doc, 7, &p); /* one digit per cell */
    for (int i = 0; i < 5; ++i) {
      CHECK(ink(&p, 10 + 36 * i + 12, 40, 10 + 36 * i + 24, 60) > 5);
      CHECK(ink(&p, 10 + 36 * i, 30, 10 + 36 * i + 10, 70) == 0);
    }
    render(doc, 8, &p); /* Japanese, then Latin */
    CHECK(ink(&p, 11, 40, 47, 60) > 60 && ink(&p, 47, 40, 57, 60) > 5);
    render(doc, 9, &p); /* asterisks sit high */
    CHECK(ink(&p, 10, 48, 25, 60) > 3 && ink(&p, 10, 30, 25, 48) == 0);
    render(doc, 10, &p); /* "Beta", not "y" */
    CHECK(ink(&p, 25, 40, 40, 60) > 10);
    render(doc, 11, &p); /* the second row is marked */
    CHECK(at(&p, 150, 50) != WHITE && at(&p, 150, 64) == WHITE);
    render(doc, 12, &p); /* shapes */
    CHECK(at(&p, 40, 50) == GREEN && at(&p, 12, 50) == RED);
    CHECK(at(&p, 72, 50) == BLUE && at(&p, 95, 50) == WHITE);
    CHECK(at(&p, 160, 40) == BLUE);
    render(doc, 13, &p); /* lines */
    CHECK(at(&p, 50, 50) == RED && at(&p, 145, 50) == GREEN);
    CHECK(ink(&p, 78, 80, 90, 90) > ink(&p, 10, 10, 22, 20));
    CHECK(at(&p, 122, 50) == BLUE);
    render(doc, 14, &p); /* highlight and lines */
    CHECK(at(&p, 15, 75) == 0xffff00 && at(&p, 50, 75) == 0);
    CHECK(ink(&p, 110, 60, 190, 65) > 50 && ink(&p, 110, 68, 190, 90) == 0);
    CHECK(ink(&p, 10, 20, 90, 28) > 50 && ink(&p, 10, 30, 90, 40) == 0);
    CHECK(ink(&p, 110, 10, 190, 20) > 50);
    render(doc, 15, &p); /* free text, note, link */
    CHECK(at(&p, 100, 60) == 0xffffcc && ink(&p, 130, 60, 150, 80) > 100);
    CHECK(at(&p, 11, 25) == BLUE && at(&p, 35, 25) == WHITE);
    CHECK(ink(&p, 75, 0, 135, 45) == 0);
    render(doc, 16, &p); /* half transparent */
    CHECK((at(&p, 100, 50) >> 16) == 0xff && (at(&p, 100, 50) & 0xff) > 0x70 &&
          (at(&p, 100, 50) & 0xff) < 0x90);
    render(doc, 17, &p); /* turned with the page: bottom left is now top left */
    CHECK(p.w == 200 && p.h == 400);
    CHECK(at(&p, 25, 175) == RED && at(&p, 75, 175) == WHITE);
    free(_Take(p.rgb));
    npdf_document_close(doc);
  }
  free(_Take(pdf.data));
  if (failures) return 1;
  printf("annotations: OK\n");
  return 0;
}
