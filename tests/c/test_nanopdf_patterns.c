/* SPDX-License-Identifier: Apache-2.0
 * Tiling patterns, and patterns as the color of image masks and Type 3 glyphs.
 * Fixture: scripts/gen-pattern-fixture.py; coordinates are its page points.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-color-profile.h"
#include "npdf-jpeg.h"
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

#define WHITE 0xffffffu
#define RED 0xff0000u
#define GREEN 0x009900u
#define BLUE 0x0000ffu

static void test_patterns(npdf_document *doc) {
  image im = {0};
  render(doc, 0, &im); /* transparent between the squares */
  CHECK(at(&im, 5, 5) == RED);
  CHECK(at(&im, 15, 5) == GREEN);
  CHECK(at(&im, 5, 15) == GREEN);
  CHECK(at(&im, 125, 45) == RED);
  CHECK(at(&im, 135, 45) == WHITE);

  render(doc, 1, &im); /* 0-5 blue from the neighbor, 5-10 nothing, 10-20 red */
  for (int x = 20; x < 200; x += 60) {
    CHECK(at(&im, x + 2, 30) == BLUE);
    CHECK(at(&im, x + 7, 30) == WHITE);
    CHECK(at(&im, x + 15, 30) == RED);
  }

  render(doc, 2, &im); /* uncolored: fills and a line */
  CHECK(at(&im, 5, 50) == RED);
  CHECK(at(&im, 15, 50) == WHITE);
  CHECK(at(&im, 105, 50) == BLUE);
  CHECK(at(&im, 145, 95) == GREEN);

  render(doc, 3, &im); /* image masks */
  CHECK(at(&im, 30, 70) == BLUE);
  CHECK(at(&im, 70, 30) == RED);
  CHECK(at(&im, 70, 70) == WHITE);
  CHECK(at(&im, 125, 65) == RED);
  CHECK(at(&im, 135, 65) == WHITE);
  CHECK(at(&im, 165, 25) == RED);
  CHECK(at(&im, 98, 7) == 0); /* plain again */

  render(doc, 4, &im); /* glyphs: a path, a mask, one with its own color */
  CHECK(at(&im, 30, 40) == RED);
  CHECK(at(&im, 30, 60) == BLUE);
  CHECK(at(&im, 62, 60) == WHITE);
  CHECK(at(&im, 90, 40) == RED);
  CHECK(at(&im, 90, 60) == BLUE);
  CHECK(at(&im, 150, 40) == GREEN);
  CHECK(at(&im, 150, 60) == GREEN);

  render(doc, 5, &im); /* in a form without it; at half the size */
  CHECK(at(&im, 145, 45) == RED);
  CHECK(at(&im, 155, 45) == WHITE);
  CHECK(at(&im, 105, 5) == WHITE);
  CHECK(at(&im, 42, 42) == RED);
  CHECK(at(&im, 47, 42) == WHITE);
  CHECK(at(&im, 42, 47) == WHITE);
  CHECK(at(&im, 52, 42) == RED);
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

/* CMYK colors look like printed ink, and JPEG images hold the inks as stored. */
static void test_cmyk(void) {
  static const char pdf[] =
      "%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n"
      "2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1>>endobj\n"
      "3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 30 10]/Contents 4 0 R"
      "/Resources<</XObject<</A 5 0 R>>>>>>endobj\n"
      "4 0 obj<</Length 63>>stream\n"
      "0 1 0 0 k 0 0 10 10 re f 0 0 0 1 k 10 0 10 10 re f              \nendstream endobj\n"
      "5 0 obj<<>>endobj\ntrailer<</Root 1 0 R/Size 6>>\n%%EOF\n";
  npdf_document_out opened = {0};
  int ok = npdf_document_open((const uint8_t *)pdf, sizeof(pdf) - 1, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  CHECK(ok && doc);
  if (!doc) return;
  image im = {0};
  render(doc, 0, &im);
  CHECK(at(&im, 5, 5) == 0xec008cu);
  CHECK(at(&im, 15, 5) == 0x231f20u);
  CHECK(at(&im, 25, 5) == WHITE);
  free(_Take(im.rgb));
  npdf_document_close(doc);

  static const char hex[] =
      "FFD8FFEE000E41646F626500640000000002FFDB0043000D090A0B0A080D0B0A0B0E0E0D0F132015"
      "13121213271C1E17202E2931302E292D2C333A4A3E333646372C2D405741464C4E525352323E5A61"
      "5A50604A51524FFFDB0043010E0E0E131113261515264F352D354F4F4F4F4F4F4F4F4F4F4F4F4F4F"
      "4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4F4FFFC00014"
      "080008000804012200021101031101042200FFC40016000101010000000000000000000000000000"
      "0507FFC40014100100000000000000000000000000000000FFC40015010101000000000000000000"
      "00000000000507FFC40014110100000000000000000000000000000000FFDA000E04010002110311"
      "0400003F00BE0194D9A700FFD9";
  uint8_t jpeg[(sizeof(hex) - 1) / 2];
  for (size_t i = 0; i < sizeof(jpeg); ++i) {
    unsigned byte = 0;
    for (int k = 0; k < 2; ++k) {
      char c = hex[2 * i + (size_t)k];
      byte = byte * 16 + (unsigned)(c <= '9' ? c - '0' : c - 'A' + 10);
    }
    jpeg[i] = (uint8_t)byte;
  }
  size_t size = 0;
  int w = 0, h = 0, channels = 0;
  uint8_t *_Owned _Nullable px =
      npdf_jpeg_decode(jpeg, sizeof(jpeg), 1, &size, &w, &h, &channels);
  CHECK(px && channels == 4 && size == 8 * 8 * 4);
  if (px && size >= 4) CHECK(px[0] > 250 && px[1] < 5 && px[2] < 5 && px[3] > 250);
  free(_Take(px));
}

typedef struct {
  size_t size;
  uint8_t data[512];
} bytes;

static void add(bytes *b, uint32_t v, int count) {
  while (count-- > 0 && b->size < sizeof(b->data))
    b->data[b->size++] = count < 4 ? (uint8_t)(v >> 8 * count) : 0;
}

/* A version 4 profile for CMYK. Lightness is 50 for all cyan, 20 for all black
 * and 0 for other full inks, and halved by a matrix if `dim`. */
static void make_profile(bytes *b, int dim) {
  memset(b, 0, sizeof(*b));
  add(b, 0, 4), add(b, 0, 4), add(b, 0x04300000, 4), add(b, 0x70727472, 4); /* prtr */
  add(b, 0x434d594b, 4), add(b, 0x4c616220, 4);                           /* CMYK, Lab */
  while (b->size < 128) add(b, 0, 4);
  add(b, 1, 4), add(b, 0x41324230, 4), add(b, 144, 4), add(b, 248, 4); /* A2B0 */
  add(b, 0x6d414220, 4), add(b, 0, 4), add(b, 0x04030000, 4);          /* mAB */
  add(b, 32, 4), add(b, 68, 4), add(b, 32, 4), add(b, 164, 4), add(b, 116, 4);
  for (int i = 0; i < 3; ++i) add(b, 0x63757276, 4), add(b, 0, 4), add(b, 0, 4); /* 32: B, M */
  for (int i = 0; i < 9; ++i) add(b, i % 4 ? 0 : i || !dim ? 0x10000 : 0x8000, 4); /* 68 */
  for (int i = 0; i < 3; ++i) add(b, 0, 4);
  for (int i = 0; i < 4; ++i) add(b, 0x63757276, 4), add(b, 0, 4), add(b, 0, 4); /* 116: A */
  add(b, 0x02020202, 4);                                                        /* 164 */
  for (int i = 0; i < 3; ++i) add(b, 0, 4);
  add(b, 1, 1), add(b, 0, 3);
  for (int i = 0; i < 16; ++i) /* the first ink varies slowest */
    add(b, i == 0 ? 255 : i == 8 ? 128 : i == 1 ? 51 : 0, 1), add(b, 0x8080, 2);
  add(b, 0, 16);
}

/* The gray of some inks, -1 if it is none. */
static int gray(const npdf_color_profile *p, double c, double k) {
  const double ink[4] = {c, 0, 0, k};
  double r = 0, g = 0, b = 0;
  npdf_color_profile_to_rgb(p, ink, 4, &r, &g, &b);
  const int v = (int)(g * 255 + 0.5);
  return abs((int)(r * 255 + 0.5) - v) <= 1 && abs((int)(b * 255 + 0.5) - v) <= 1 ? v : -1;
}

static void test_profile(void) {
  bytes icc;
  make_profile(&icc, 0);
  npdf_color_profile *_Owned _Nullable p = npdf_color_profile_load(icc.data, icc.size, 4);
  CHECK(p);
  if (p) {
    CHECK(gray(p, 0, 0) >= 254);
    CHECK(abs(gray(p, 1, 0) - 119) <= 1);
    CHECK(abs(gray(p, 0, 1) - 48) <= 1);
  }
  npdf_color_profile_destroy(p);

  bytes dim;
  make_profile(&dim, 1);
  npdf_color_profile *_Owned _Nullable q = npdf_color_profile_load(dim.data, dim.size, 4);
  CHECK(q);
  if (q) CHECK(abs(gray(q, 0, 0) - 119) <= 1);
  npdf_color_profile_destroy(q);

  /* Not for these colors, or cut off. */
  npdf_color_profile *_Owned _Nullable none = npdf_color_profile_load(icc.data, icc.size, 3);
  CHECK(!none);
  npdf_color_profile_destroy(none);
  for (size_t n = 0; n < 144 + 184 + 48; n += 5) {
    npdf_color_profile *_Owned _Nullable cut = npdf_color_profile_load(icc.data, n, 4);
    CHECK(!cut);
    npdf_color_profile_destroy(cut);
  }

  /* As the color space of a page, directly and for a palette. */
  static const char head[] =
      "%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n"
      "2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1>>endobj\n"
      "3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 20 10]/Contents 4 0 R/Resources<<"
      "/ColorSpace<</A[/ICCBased 5 0 R]/B[/Indexed[/ICCBased 5 0 R]1<00000000FF000000>]>>>>>>"
      "endobj\n4 0 obj<</Length 58>>stream\n"
      "/A cs 0 0 0 1 scn 0 0 10 10 re f /B cs 1 scn 10 0 10 10 re\nf\nendstream endobj\n"
      "5 0 obj<</N 4/Length 392>>stream\n";
  static const char tail[] = "\nendstream endobj\ntrailer<</Root 1 0 R/Size 6>>\n%%EOF\n";
  uint8_t pdf[sizeof(head) + sizeof(icc.data) + sizeof(tail)];
  size_t size = 0;
  for (size_t i = 0; i < sizeof(head) - 1; ++i) pdf[size++] = (uint8_t)head[i];
  CHECK(icc.size == 392);
  for (size_t i = 0; i < icc.size; ++i) pdf[size++] = icc.data[i];
  for (size_t i = 0; i < sizeof(tail) - 1; ++i) pdf[size++] = (uint8_t)tail[i];
  npdf_document_out opened = {0};
  int ok = npdf_document_open(pdf, size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  CHECK(ok && doc);
  if (!doc) return;
  image im = {0};
  render(doc, 0, &im);
  CHECK(abs((int)(at(&im, 5, 5) & 255) - 48) <= 1);
  CHECK(abs((int)(at(&im, 15, 5) & 255) - 119) <= 1);
  free(_Take(im.rgb));
  npdf_document_close(doc);
}

int main(void) {
  test_cmyk();
  test_profile();
  with("tests/fixtures/visual/test_patterns.pdf", test_patterns);
  if (failures) return 1;
  printf("patterns: OK\n");
  return 0;
}
