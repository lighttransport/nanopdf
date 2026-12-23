/* SPDX-License-Identifier: Apache-2.0
 * Line dashes, caps, joins, miter limits and widths. Fixture:
 * scripts/gen-stroke-fixture.py; coordinates below are its page points.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-stroke.h"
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

/* Pixels of one color in the column at x, between two heights. */
static size_t rows(const image *im, int x, int y0, int y1, uint32_t color) {
  const uint8_t *_Nullable __bidi_indexable p = im->rgb;
  size_t n = 0;
  for (size_t y = im->h - (size_t)y1 * SCALE; y < im->h - (size_t)y0 * SCALE; ++y) {
    size_t i = (y * im->w + (size_t)x * SCALE) * 3;
    if (!p || i + 2 >= im->size) return 0;
    n += ((uint32_t)p[i] << 16 | (uint32_t)p[i + 1] << 8 | p[i + 2]) == color;
  }
  return n;
}

#define RED 0xff0000u
#define BLUE 0x0000ffu
#define WHITE 0xffffffu

__unsafe static int by_position(const void *a, const void *b) {
  const double x = ((const npdf_pt *)a)->x, y = ((const npdf_pt *)b)->x;
  return x < y ? -1 : x > y;
}

/* Coverage of dense lines, against sorting all the crossings of each row. */
static void check_dense(void) {
  enum { W = 50, H = 24, POINTS = 1500 };
  npdf_pt pts[POINTS], cross[8 * POINTS];
  for (int kind = 0; kind < 4; ++kind) {
    uint32_t seed = 7 + (uint32_t)kind;
    for (int i = 0; i < POINTS; ++i) {
      seed = seed * 1103515245u + 12345u;
      pts[i].x = kind < 2 ? 40.0 * i / POINTS + 3 : seed / 65536 % 700 / 10.0 - 10;
      seed = seed * 1103515245u + 12345u;
      pts[i].y = seed / 65536 % 300 / 10.0 - 3;
    }
    npdf_outline o = {0};
    npdf_pen pen = {{1, 0, 0, 1}, kind % 2 ? 0.02 : 1.0, 0, 1, NPDF_CAP_BUTT, NPDF_JOIN_MITER, 4,
                    {0}, 0, 0};
    o.w = W;
    o.h = H;
    /* the last kind is sparse lines that leave gaps */
    npdf_outline_stroke(&o, pts, kind == 3 ? 60 : POINTS, 0, &pen);
    npdf_outline_edge *edges = (npdf_outline_edge *)malloc((o.count + 1) * sizeof(*edges));
    const size_t count = o.count;
    if (!edges || !o.edges || count == 0) {
      CHECK(!"no edges");
      free(edges);
      npdf_outline_destroy(&o);
      continue;
    }
    for (size_t i = 0; i < count; ++i) edges[i] = o.edges[i];
    int y0 = 0, y1 = 0, off = 0;
    CHECK(npdf_outline_begin(&o, &y0, &y1));
    for (int y = y0; y < y1; ++y) {
      /* plain rows are sampled 4 times, those with ends or flat sides 20 times */
      double want[2][W] = {{0}};
      for (int sub = 0; sub < 24; ++sub) {
        const int fine = sub >= 4, samples = fine ? 20 : 4;
        const double at = y + ((fine ? sub - 4 : sub) + 0.5) / samples;
        size_t n = 0;
        for (size_t i = 0; i < count && n < 8 * POINTS; ++i) {
          if (edges[i].y0 > at || edges[i].y1 <= at) continue;
          cross[n].x = fmin(W, fmax(0, edges[i].x0 + (at - edges[i].y0) * edges[i].slope));
          cross[n++].y = edges[i].dir;
        }
        qsort(cross, n, sizeof(cross[0]), by_position);
        double winding = 0;
        for (size_t i = 0; i + 1 < n; ++i) {
          winding += cross[i].y;
          for (int x = (int)cross[i].x; winding != 0 && x < W && x < cross[i + 1].x; ++x)
            want[fine][x] += (fmin(x + 1, cross[i + 1].x) - fmax(x, cross[i].x)) / samples;
        }
      }
      int x0 = 0, x1 = 0;
      const int any = npdf_outline_row(&o, y, &x0, &x1);
      int wrong[2] = {0, 0};
      for (int x = 0; x < W; ++x) {
        const double got = any && x >= x0 && x < x1 && o.coverage ? o.coverage[x] : 0;
        for (int k = 0; k < 2; ++k) wrong[k] += fabs(got - want[k][x]) > 2e-4;
      }
      if (wrong[0] && wrong[1]) ++off;
    }
    CHECK(off == 0);
    free(edges);
    npdf_outline_destroy(&o);
  }
}

int main(void) {
  check_dense();
  npdf_font_blob pdf = {0};
  npdf_document_out opened = {0};
  if (!read_file("tests/fixtures/visual/test_strokes.pdf", &pdf) || !pdf.data) {
    fprintf(stderr, "cannot read the fixture\n");
    free(_Take(pdf.data));
    return 1;
  }
  int ok = npdf_document_open(npdf_bytes_view(pdf.data, pdf.size), pdf.size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  CHECK(ok && doc);
  if (doc) {
    image p = {0};
    render(doc, 0, &p); /* caps */
    CHECK(at(&p, 41, 80) == 0 && at(&p, 38, 80) == WHITE);
    CHECK(at(&p, 32, 50) == 0 && at(&p, 32, 58) == WHITE && at(&p, 108, 50) == 0);
    CHECK(at(&p, 31, 20) == 0 && at(&p, 31, 28) == 0 && at(&p, 109, 12) == 0);
    CHECK(ink(&p, 130, 65, 170, 95) == 0);
    CHECK(at(&p, 150, 50) == RED && at(&p, 142, 58) == WHITE);
    CHECK(at(&p, 150, 20) == RED && at(&p, 142, 28) == RED);
    render(doc, 1, &p); /* joins */
    CHECK(at(&p, 13, 87) == 0 && at(&p, 73, 87) == WHITE && at(&p, 133, 87) == WHITE);
    CHECK(at(&p, 76, 85) == 0 && at(&p, 133, 84) == WHITE && at(&p, 137, 82) == 0);
    CHECK(at(&p, 66, 3) == WHITE && at(&p, 58, 5) == BLUE);
    CHECK(at(&p, 98, 20) == RED && at(&p, 98, 8) == RED && at(&p, 115, 20) == WHITE);
    render(doc, 2, &p); /* dashes */
    CHECK(at(&p, 11, 90) == 0 && at(&p, 29, 90) == 0 && at(&p, 31, 90) == WHITE);
    CHECK(at(&p, 12, 70) == 0 && at(&p, 16, 70) == WHITE && at(&p, 26, 70) == 0);
    CHECK(at(&p, 24, 50) == 0 && at(&p, 26, 50) == WHITE && at(&p, 41, 50) == 0);
    CHECK(at(&p, 10, 30) == 0 && at(&p, 20, 30) == WHITE && at(&p, 30, 30) == 0);
    CHECK(at(&p, 38, 12) == RED && at(&p, 38, 17) == WHITE);
    CHECK(at(&p, 150, 10) == RED && at(&p, 102, 10) == RED);
    render(doc, 3, &p); /* an uneven matrix */
    CHECK(at(&p, 32, 70) == 0 && at(&p, 48, 70) == 0 && at(&p, 52, 70) == WHITE);
    CHECK(at(&p, 100, 51) == 0 && at(&p, 100, 54) == WHITE);
    CHECK(at(&p, 190, 10) == 0 && at(&p, 190, 20) == WHITE);
    render(doc, 4, &p); /* thin lines, and equal ones */
    CHECK(rows(&p, 100, 88, 93, 0) == 1 && rows(&p, 100, 78, 83, 0) == 1);
    for (int y = 40; y <= 60; y += 10) /* two whole pixels, no gray */
      CHECK(rows(&p, 50, y - 3, y + 4, 0) == 2 &&
            rows(&p, 50, y - 3, y + 4, WHITE) == 12);
    CHECK(rows(&p, 100, 15, 25, WHITE) < 20);
    render(doc, 5, &p); /* one coat of paint */
    CHECK(at(&p, 60, 20) == at(&p, 20, 20) && at(&p, 100, 80) == at(&p, 60, 80));
    CHECK(at(&p, 12, 50) == at(&p, 12, 12) && at(&p, 60, 50) == WHITE);
    CHECK((at(&p, 60, 20) & 0xff) > 0x70 && (at(&p, 60, 20) & 0xff) < 0x90);
    render(doc, 6, &p); /* ExtGState line style, undone by Q */
    CHECK(at(&p, 30, 80) == 0 && at(&p, 40, 80) == WHITE && at(&p, 50, 80) == 0);
    CHECK(at(&p, 60, 40) == 0 && at(&p, 60, 43) == WHITE && at(&p, 185, 40) == 0);
    free(_Take(p.rgb));
    npdf_document_close(doc);
  }
  free(_Take(pdf.data));
  if (failures) return 1;
  printf("strokes: OK\n");
  return 0;
}
