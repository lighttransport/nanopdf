/* SPDX-License-Identifier: Apache-2.0
 * Renders a camera resolution chart and measures it: the shapes are known
 * exactly, so grays, slanted edges, fine lines and distances must come out right
 * without a reference image.
 *
 * data/iso-12233-resolution-chart-a4.pdf by CamTestKit, CC BY 4.0
 * (docs/THIRD_PARTY.md). The file is not in git; without it the test is skipped.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"

#define CHART "data/iso-12233-resolution-chart-a4.pdf"
#define PAGE_HEIGHT 595.2756
#define FRAME_HEIGHT 435.2953 /* the picture height that LW/PH refer to */
#define CENTER_X 420.9449
#define CENTER_Y 323.1496

static _Atomic int failures = 0;
#define CHECK(cond, ...)                                                \
  do {                                                                  \
    if (!(cond)) {                                                      \
      failures++;                                                       \
      fprintf(stderr, "FAIL %s:%d: " #cond ": ", __FILE__, __LINE__);   \
      fprintf(stderr, __VA_ARGS__);                                     \
      fprintf(stderr, "\n");                                            \
    }                                                                   \
  } while (0)

typedef struct {
  double scale; /* pixels per point */
  uint32_t width, height;
  size_t size;
  uint8_t *_Nullable _Owned __counted_by_or_null(size) pixels; /* RGB */
} picture;

/* 0 for white, 1 for black. */
static double ink(const picture *p, uint32_t x, uint32_t y) {
  if (!p->pixels || x >= p->width || y >= p->height) return 0;
  return 1 - p->pixels[((size_t)y * p->width + x) * 3 + 1] / 255.0;
}

/* The ink in a row (or, with `down`, a column) between two places in points, as a
 * length in points. */
static double ink_length(const picture *p, double from, double to, uint32_t line, int down) {
  double sum = 0;
  if (down) { /* y counts from the bottom of the page */
    double top = PAGE_HEIGHT - to;
    to = PAGE_HEIGHT - from;
    from = top;
  }
  for (uint32_t i = (uint32_t)lround(from * p->scale); i < (uint32_t)lround(to * p->scale); ++i)
    sum += down ? ink(p, line, i) : ink(p, i, line);
  return sum / p->scale;
}

static uint32_t row_of(const picture *p, double y) {
  return (uint32_t)((PAGE_HEIGHT - y) * p->scale);
}

static void check_grays(const picture *p) {
  static const double gray[10] = {0,       .109804, .223529, .333333, .443137,
                                  .556863, .666667, .776471, .890196, 1};
  for (int i = 0; i < 10; ++i) {
    double x = 227.4803 + (i + .5) * 38.69291;
    double got = 1 - ink(p, (uint32_t)(x * p->scale), row_of(p, 127.7));
    CHECK(fabs(got - gray[i]) < .003, "patch %d: %.4f, not %.4f", i, got, gray[i]);
  }
}

/* The right edges of the four big blocks lean by 5 degrees: in every row, the ink
 * from the middle of the block must end where the edge is. */
static void check_edges(const picture *p) {
  static const double block[4][4] = {/* middle, half width, sine */
                                     {308.7354, 377.5615, 32.88898, -.087156},
                                     {533.1543, 268.7377, 32.88898, .087156},
                                     {533.1543, 377.5615, 40.62756, -.087156},
                                     {308.7354, 268.7377, 40.62756, .087156}};
  double worst = 0;
  for (int i = 0; i < 4; ++i) {
    double x = block[i][0], y = block[i][1], half = block[i][2], s = block[i][3], c = .996195;
    double start = lround(x * p->scale) / p->scale;
    for (uint32_t row = row_of(p, y + 15); row <= row_of(p, y - 15); ++row) {
      double down = PAGE_HEIGHT - (row + .5) / p->scale - y; /* of the row's middle */
      double along = (down - s * half) / c;
      double edge = x + c * half - s * along;
      double got = start + ink_length(p, start, edge + 5, row, 0);
      worst = fmax(worst, fabs(got - edge) * p->scale);
    }
  }
  CHECK(worst < .06, "scale %g: an edge is %.3f pixels off", p->scale, worst);
}

/* The wedges: five lines that get thinner from 200 to 2000 lines per picture
 * height, each painted on its own. Lines of a pixel and more keep their share of
 * ink; finer ones share pixels, where paint covers paint, which loses a little. */
static void check_wedges(const picture *p) {
  static const int at[7] = {4, 6, 8, 10, 12, 16, 20};
  for (int i = 0; i < 7; ++i) {
    double line = FRAME_HEIGHT / (100.0 * at[i]);
    double along = (at[i] - 2) / 18.0 * 126.2356 - (at[i] == 20 ? 1 : 0);
    double reach = 4.5 * line + 1.2;
    double across[2] = {505.9736 - along, 149.0315 + along}; /* upper and lower */
    double beside[2] = {103.663 + (at[i] - 2) / 18.0 * 177.9874 - (at[i] == 20 ? 1 : 0), 0};
    beside[1] = 2 * CENTER_X - beside[0];
    for (int k = 0; k < 4; ++k) {
      int down = k >= 2;
      uint32_t where = down ? (uint32_t)(beside[k - 2] * p->scale) : row_of(p, across[k]);
      double middle = down ? CENTER_Y : CENTER_X;
      double got = ink_length(p, middle - reach, middle + reach, where, down) / 5;
      double wide = line * p->scale; /* in pixels */
      double allowed = (wide >= 1 ? .04 : wide >= .5 ? .07 : .17) * line;
      CHECK(fabs(got - line) < allowed, "scale %g, wedge %d at %d: lines of %.4f pt, not %.4f",
            p->scale, k, at[i], got, line);
    }
  }
}

/* Lines of 2 pixels and more are separate: five dark ones, four gaps. */
static void check_separate(const picture *p) {
  static const int at[3] = {4, 6, 8};
  for (int i = 0; i < 3; ++i) {
    double line = FRAME_HEIGHT / (100.0 * at[i]);
    if (line * p->scale < 2) continue;
    uint32_t row = row_of(p, 505.9736 - (at[i] - 2) / 18.0 * 126.2356);
    int dark = 0, count = 0;
    for (uint32_t x = (uint32_t)((CENTER_X - 6 * line) * p->scale);
         x < (uint32_t)((CENTER_X + 6 * line) * p->scale); ++x) {
      double v = ink(p, x, row);
      if (!dark && v > .7) ++count;
      dark = dark ? v > .3 : v > .7;
    }
    CHECK(count == 5, "scale %g at %d: %d lines", p->scale, at[i], count);
  }
}

/* The long marks of the ruler are 10 mm apart. Such rules are moved to whole
 * pixels, so that all look alike. */
static void check_ruler(const picture *p) {
  uint32_t row = row_of(p, 60.5);
  for (int i = 0; i <= 5; ++i) {
    double want = 350.0787 + i * 72 / 2.54, sum = 0, at = 0;
    for (uint32_t x = (uint32_t)((want - 3) * p->scale); x <= (uint32_t)((want + 3) * p->scale);
         ++x) {
      sum += ink(p, x, row);
      at += ink(p, x, row) * (x + .5);
    }
    at = sum > 0 ? at / sum / p->scale : 0;
    double wide = fmax(1, round(.8 * p->scale)) / p->scale;
    CHECK(fabs(at - want) * p->scale <= .5, "mark %d at %.3f, not %.3f", i, at, want);
    CHECK(fabs(sum / p->scale - wide) < .01, "mark %d is %.3f wide", i, sum / p->scale);
  }
}

static void check_text(npdf_document *doc) {
  static const char *const want[4] = {"ISO 12233 Resolution Test Chart",
                                      "Wedge scale 2\u201320 (\u00d7100 LW/PH)",
                                      "5\u00b0 Slanted Edges", "Active frame: 273.0 \u00d7 153.6 mm"};
  char *__single _Owned _Nullable text = NULL;
  size_t n = 0;
  CHECK(npdf_document_extract_page_text(doc, 0, &text, &n) && text, "no text");
  if (!text) return;
  const uint8_t *__bidi_indexable t = npdf_bytes_view(text, n);
  for (int i = 0; i < 4; ++i) {
    size_t length = strlen(want[i]);
    const char *__bidi_indexable w = __null_terminated_to_indexable(want[i]);
    int found = 0;
    for (size_t k = 0; k + length <= n && !found; ++k)
      found = npdf_memcmp_bytes(t + k, w, length) == 0;
    CHECK(found, "no \"%s\"", want[i]);
  }
  free(text);
}

int main(void) {
  FILE *f = fopen(CHART, "rb");
  if (!f) {
    printf("SKIP: no %s\n", CHART);
    return 77; /* SKIP_RETURN_CODE in cmake/nanopdf-c.cmake */
  }
  enum { ROOM = 1 << 16 };
  uint8_t *data = (uint8_t *)malloc(ROOM);
  size_t size = data ? fread(data, 1, ROOM, f) : 0;
  fclose(f);
  if (!data) return 1;
  npdf_document_out opened = {0};
  CHECK(npdf_document_open(data, size, &opened), "cannot open");
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (!doc) {
    free(data);
    return 1;
  }
  check_text(doc);
  npdf_render_context *ctx = npdf_render_context_create(doc, 1u << 20);
  static const double scales[5] = {1, 1.5, 2, 4, 6.25};
  for (int i = 0; ctx && i < 5; ++i) {
    picture p = {0};
    uint8_t *__single _Owned _Nullable px = NULL;
    size_t n = 0;
    int ok = npdf_render_context_page(ctx, 0, scales[i], 0, NPDF_PIXEL_FORMAT_RGB, &px, &p.width,
                                      &p.height, &n);
    CHECK(ok && px, "scale %g", scales[i]);
    if (!px) continue;
    uint8_t *copy = (uint8_t *)malloc(n);
    if (copy) npdf_memcpy_bytes(copy, npdf_bytes_view(px, n), n);
    free(_Take(px));
    if (!copy) continue;
    p.size = n;
    p.pixels = copy;
    p.scale = scales[i];
    check_grays(&p);
    check_edges(&p);
    check_wedges(&p);
    check_separate(&p);
    check_ruler(&p);
    free(_Take(p.pixels));
  }
  if (ctx) npdf_render_context_destroy(ctx);
  npdf_document_close(doc);
  free(data);
  if (failures) return 1;
  printf("resolution chart: OK\n");
  return 0;
}
