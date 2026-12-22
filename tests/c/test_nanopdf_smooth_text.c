/* SPDX-License-Identifier: Apache-2.0
 * Antialiased fills and clips, W, text rendering modes, pattern colors.
 * Fixture: scripts/gen-smooth-text-fixture.py; coordinates are its page points.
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

/* Whether a colour is near the expected one, per channel. */
static int near(uint32_t got, uint32_t want) {
  for (int shift = 0; shift < 24; shift += 8) {
    int d = (int)(got >> shift & 255) - (int)(want >> shift & 255);
    if (d < -4 || d > 4) return 0;
  }
  return 1;
}

#define WHITE 0xffffffu
#define RED 0xff0000u
#define GREEN 0x009900u
#define BLUE 0x0000ffu

/* Pixels of rows y0 to y1 between x0 and x1 with a value from lo to hi. */
static int count(const image *im, int x0, int y0, int x1, int y1, uint32_t lo,
                 uint32_t hi) {
  int n = 0;
  for (int x = x0; x < x1; ++x) {
    for (int y = y0; y < y1; ++y) {
      uint32_t c = at(im, x, y);
      n += c >= lo && c <= hi;
    }
  }
  return n;
}

static void check(npdf_document *doc) {
  image im = {0};
  render(doc, 0, &im); /* edges: gray pixels, the same through a clip */
  int gray = count(&im, 5, 5, 95, 95, 0x010101, 0xfefefe);
  CHECK(gray > 20);
  CHECK(gray == count(&im, 105, 5, 195, 95, 0x010101, 0xfefefe));
  CHECK(at(&im, 50, 50) == 0 && at(&im, 150, 50) == 0);
  for (int x = 5; x < 95; ++x) CHECK(near(at(&im, x, 30), at(&im, x + 100, 30)));

  render(doc, 1, &im); /* open stars */
  CHECK(at(&im, 50, 50) == RED);
  CHECK(at(&im, 150, 50) == WHITE);
  CHECK(at(&im, 150, 75) == BLUE);
  CHECK(at(&im, 80, 85) == WHITE);

  render(doc, 2, &im); /* W */
  CHECK(at(&im, 20, 80) == RED);
  CHECK(at(&im, 70, 30) == BLUE);
  CHECK(at(&im, 95, 30) == WHITE);
  CHECK(at(&im, 120, 50) == GREEN);
  CHECK(at(&im, 150, 50) == WHITE);

  render(doc, 3, &im); /* fill, stroke, both */
  CHECK(count(&im, 5, 15, 61, 90, RED, RED) > 500);
  CHECK(count(&im, 5, 15, 61, 90, BLUE, BLUE) == 0);
  CHECK(count(&im, 64, 15, 118, 90, RED, RED) == 0);
  CHECK(count(&im, 64, 15, 118, 90, BLUE, BLUE) > 100);
  CHECK(count(&im, 122, 15, 180, 90, RED, RED) > 300);
  CHECK(count(&im, 122, 15, 180, 90, BLUE, BLUE) > 100);

  render(doc, 4, &im); /* clip only; invisible */
  int red = count(&im, 0, 1, 200, 99, RED, RED);
  CHECK(red > 500 && red < 6000);
  CHECK(at(&im, 50, 95) == WHITE && at(&im, 50, 20) == WHITE);
  CHECK(at(&im, 150, 80) == WHITE);
  CHECK(at(&im, 150, 50) == BLUE); /* the clip is gone */

  render(doc, 5, &im); /* paint, then clip */
  CHECK(at(&im, 25, 70) == RED && at(&im, 25, 30) == BLUE);
  CHECK(at(&im, 50, 20) == WHITE && at(&im, 5, 30) == WHITE);
  CHECK(at(&im, 125, 30) == GREEN && at(&im, 150, 20) == WHITE);
  CHECK(at(&im, 125, 70) == WHITE);

  render(doc, 6, &im); /* gradient from red below to blue above */
  uint32_t low = at(&im, 24, 20), high = at(&im, 24, 80), line = at(&im, 150, 50);
  CHECK((low >> 16) > 0xb0 && (low & 255) < 0x50);
  CHECK((high >> 16) < 0x50 && (high & 255) > 0xb0);
  CHECK(near(line, 0x7f007f) || near(line, 0x80007f));
  CHECK(at(&im, 150, 70) == WHITE);

  render(doc, 7, &im); /* negative size */
  int turned = count(&im, 40, 10, 82, 62, 0, 0);
  CHECK(turned > 100);
  int upright = count(&im, 118, 38, 160, 90, 0, 0);
  CHECK(turned > upright * 9 / 10 && turned < upright * 11 / 10);

  render(doc, 8, &im); /* outlined serif letter */
  CHECK(count(&im, 5, 5, 60, 95, RED, RED) > 50);
  CHECK(count(&im, 5, 5, 60, 95, 0, 0) == 0);

  render(doc, 9, &im); /* rectangles take whole pixels; g ends a pattern */
  CHECK(count(&im, 0, 1, 200, 99, 0x010101, 0xfefefe) == 0);
  CHECK(at(&im, 50, 70) == 0 && at(&im, 85, 70) == 0);
  int rule = 0;
  for (int y = 17; y < 24; ++y) rule += at(&im, 50, y) == 0;
  const uint8_t *_Nullable __bidi_indexable px = im.rgb;
  for (uint32_t row = 0; px && rule == 0 && row < im.h; ++row)
    if (row > im.h * 3 / 4 && px[((size_t)row * im.w + 100) * 3] == 0) rule = 1;
  CHECK(rule > 0);
  CHECK(at(&im, 150, 50) == 0);
  free(_Take(im.rgb));
}

/* Open a fixture and check it. */
static void with(const char *path, void (*check)(npdf_document *)) {
  npdf_font_blob pdf = {0};
  npdf_document_out opened = {0};
  int have = read_file(path, &pdf);
  CHECK(have);
  if (have && pdf.data) {
    int ok = npdf_document_open(npdf_bytes_view(pdf.data, pdf.size), pdf.size, &opened);
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    CHECK(ok && doc);
    if (doc) {
      check(doc);
      npdf_document_close(doc);
    }
  }
  free(_Take(pdf.data));
}

int main(void) {
  with("tests/fixtures/visual/test_smooth_text.pdf", check);
  if (failures) return 1;
  printf("smooth fills and text modes: OK\n");
  return 0;
}
