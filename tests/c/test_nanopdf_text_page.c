/* SPDX-License-Identifier: Apache-2.0
 * Searching and selecting text where the page shows it.
 * Fixture: scripts/gen-text-page-fixture.py; coordinates are its page points.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-text-page.h"
#include "npdf.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                                 \
  } while (0)

#define SIDE 300
#define SCALE 2

typedef struct {
  size_t size;
  uint8_t *_Owned _Nullable __counted_by_or_null(size) data;
} bytes;

static int read_file(const char *path, bytes *out) {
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

static void render(npdf_document *doc, uint32_t page, bytes *out) {
  npdf_render_context *ctx = npdf_render_context_create(doc, 8u << 20);
  if (!ctx) return;
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  size_t size = 0;
  int ok = npdf_render_context_page(ctx, page, SCALE, 0, NPDF_PIXEL_FORMAT_RGB, &px, &w, &h, &size);
  CHECK(ok && px && w == SIDE * SCALE && h == SIDE * SCALE);
  if (px) {
    uint8_t *copy = (uint8_t *)malloc(size ? size : 1);
    if (copy) {
      npdf_memcpy_bytes(copy, npdf_bytes_view(px, size), size);
      free(_Take(out->data));
      out->size = size;
      out->data = copy;
    }
    free(px);
  }
  npdf_render_context_destroy(ctx);
}

/* Dark pixels in a box, in points from the top left corner. */
static int ink(const bytes *im, double x0, double y0, double x1, double y1) {
  int count = 0;
  const uint8_t *_Nullable __bidi_indexable p = im->data;
  if (!p || im->size < (size_t)SIDE * SCALE * SIDE * SCALE * 3) return 0;
  for (int y = (int)fmax(0, y0 * SCALE); y < (int)fmin(SIDE * SCALE, y1 * SCALE); ++y)
    for (int x = (int)fmax(0, x0 * SCALE); x < (int)fmin(SIDE * SCALE, x1 * SCALE); ++x)
      count += p[((size_t)y * SIDE * SCALE + (size_t)x) * 3] < 128;
  return count;
}

typedef struct {
  int found;
  size_t first, last;
  double x0, y0, x1, y1; /* of the first line */
} place;

static place find(const npdf_text_page *p, const char *__null_terminated text, size_t from) {
  place r = {0};
  r.found = npdf_text_page_find(p, text, 0, from, &r.first, &r.last);
  if (!r.found) return r;
  double q[8] = {0};
  int visible = 0;
  npdf_text_page_segment(p, r.first, r.last, q, &visible);
  CHECK(visible);
  r.x0 = fmin(q[0], q[4]);
  r.x1 = fmax(q[0], q[4]);
  r.y0 = fmin(q[1], q[5]);
  r.y1 = fmax(q[1], q[5]);
  return r;
}

/* The match is there once, and its box is where the text is drawn. */
static place check_drawn(const npdf_text_page *p, const bytes *im,
                         const char *__null_terminated text) {
  const int before = failures;
  place r = find(p, text, 0);
  CHECK(r.found);
  if (r.found) {
    CHECK(!find(p, text, r.first + 1).found);
    const double w = r.x1 - r.x0, h = r.y1 - r.y0;
    CHECK(ink(im, r.x0, r.y0, r.x1, r.y1) > 20);
    if (getenv("NPDF_TEST_VERBOSE")) printf("%s: %g %g to %g %g\n", text, r.x0, r.y0, r.x1, r.y1);
    /* There is some near each end. */
    if (w > h) {
      CHECK(ink(im, r.x0, r.y0, r.x0 + h / 2, r.y1) > 0);
      CHECK(ink(im, r.x1 - h / 2, r.y0, r.x1, r.y1) > 0);
    } else {
      CHECK(ink(im, r.x0, r.y0, r.x1, r.y0 + w) > 0);
      CHECK(ink(im, r.x0, r.y1 - w, r.x1, r.y1) > 0);
    }
  }
  if (failures != before) fprintf(stderr, "  for \"%s\"\n", text);
  return r;
}

static int near_to(double a, double b, double by) { return fabs(a - b) <= by; }

static int copy_is(const npdf_text_page *p, size_t first, size_t last,
                   const char *__null_terminated want) {
  char *_Nullable _Owned __null_terminated text = npdf_text_page_copy(p, first, last);
  int same = 0;
  if (text) {
    same = strcmp(text, want) == 0;
    if (!same) fprintf(stderr, "text is \"%s\"\n", text);
  }
  free(text);
  return same;
}

static void horizontal(npdf_document *doc) {
  npdf_text_page p = {0};
  bytes im = {0};
  CHECK(npdf_document_text_page(doc, 0, &p));
  CHECK(p.width == SIDE && p.height == SIDE);
  render(doc, 0, &im);
  /* A TJ array with a gap for a space; standard widths. */
  place r = check_drawn(&p, &im, "HELLO   world");
  CHECK(copy_is(&p, r.first, r.last, "Hello world"));
  CHECK(near_to(r.x0, 20, 0.1) && near_to(r.x1, 79.484, 0.01));
  CHECK(!npdf_text_page_find(&p, "HELLO", 1, 0, &r.first, &r.last));
  /* cm */
  r = check_drawn(&p, &im, "Scaled");
  CHECK(near_to(r.x0, 120, 0.1) && near_to(r.x1, 181.14, 0.01));
  /* Over line ends */
  r = find(&p, "example", 0);
  CHECK(r.found && copy_is(&p, r.first, r.last, "exam-\nple"));
  r = find(&p, "exam-ple of a line end", 0);
  CHECK(r.found && copy_is(&p, r.first, r.last, "exam-\nple of a\nline end"));
  size_t at = r.first, lines = 0;
  while (r.found && at <= r.last) {
    double q[8];
    int visible;
    const size_t n = npdf_text_page_segment(&p, at, r.last, q, &visible);
    CHECK(n && visible);
    if (!n) break;
    at += n;
    ++lines;
  }
  CHECK(lines == 3);
  /* The box of a line is not that of the whole match. */
  CHECK(near_to(r.x0, 20 + 18, 1) && r.y1 - r.y0 < 14);
  /* Letters of a ligature */
  r = check_drawn(&p, &im, "office");
  CHECK(copy_is(&p, r.first, r.last, "Office"));
  r = find(&p, "\xef\xac\x81", 0); /* fi */
  CHECK(r.found && r.last == r.first + 1);
  /* Drawn twice, read once */
  r = check_drawn(&p, &im, "Heavy");
  /* Letters set apart are one word. */
  r = check_drawn(&p, &im, "Apart");
  CHECK(copy_is(&p, r.first, r.last, "Apart"));
  check_drawn(&p, &im, "mc2");
  /* Columns stay apart, in the order of the file. */
  r = find(&p, "one left two", 0);
  CHECK(r.found);
  CHECK(find(&p, "one right two", 0).found);
  /* Turned text */
  r = check_drawn(&p, &im, "Upwards");
  CHECK(r.y1 - r.y0 > 3 * (r.x1 - r.x0) && near_to(r.y1, SIDE - 100, 0.1));
  /* What nobody sees is not found. */
  CHECK(!find(&p, "Outside", 0).found);
  r = find(&p, "replaced text", 0);
  CHECK(r.found && near_to(r.x0, 20, 0.1));
  CHECK(!find(&p, "R3p1", 0).found);
  CHECK(!find(&p, "", 0).found && !find(&p, "missing", 0).found);

  /* The nearest character: on it, and to the right of the end of its line. */
  r = find(&p, "Heavy", 0);
  size_t i = 0;
  double distance = 0;
  CHECK(npdf_text_page_nearest(&p, r.x0 + 2, (r.y0 + r.y1) / 2, &i, &distance));
  CHECK(i == r.first && distance == 0);
  CHECK(npdf_text_page_nearest(&p, r.x1 + 40, r.y1 - 1, &i, &distance));
  CHECK(i == r.last && near_to(distance, 40, 1));
  free(_Take(im.data));
  npdf_text_page_destroy(&p);
}

static void vertical(npdf_document *doc) {
  npdf_text_page p = {0};
  bytes im = {0};
  CHECK(npdf_document_text_page(doc, 1, &p));
  render(doc, 1, &im);
  /* A word goes on in the next line without a space. */
  place r = find(&p, "\xe4\xba\xac\xe9\x83\xbd", 0);
  CHECK(r.found && copy_is(&p, r.first, r.last, "\xe4\xba\xac\n\xe9\x83\xbd"));
  /* Columns are centred on the point where they begin, and hang from it. */
  r = check_drawn(&p, &im, "\xe7\xb8\xa6\xe6\x9b\xb8\xe3\x81\x8d");
  CHECK(near_to(r.x0, 190, 0.1) && near_to(r.x1, 210, 0.1));
  CHECK(near_to(r.y0, 20, 2) && near_to(r.y1, 80, 6));
  CHECK(ink(&im, r.x0 - 8, 0, r.x0 - 1, 100) == 0 && ink(&im, r.x1 + 1, 0, 300, 100) == 0);
  CHECK(ink(&im, 185, 0, 215, 19) == 0 && ink(&im, 185, 81, 215, 120) == 0);
  /* Tc and the numbers of TJ go down the column: 20 + 5 + 10 points. */
  r = check_drawn(&p, &im, "\xe4\xb8\x8a\xe4\xb8\x8b");
  CHECK(ink(&im, 150, 40, 170, 54) == 0 && ink(&im, 150, 54, 170, 76) > 20);
  /* DW2: 30 points for each */
  r = check_drawn(&p, &im, "\xe5\xb7\xa6\xe5\x8f\xb3");
  CHECK(ink(&im, 110, 41, 130, 49) == 0 && ink(&im, 110, 50, 130, 71) > 20);
  free(_Take(im.data));
  npdf_text_page_destroy(&p);
}

/* Fonts that number their glyphs as in Adobe-Japan1 need not say which characters
 * they show. */
static void japan1(npdf_document *doc) {
  npdf_text_page p = {0};
  CHECK(npdf_document_text_page(doc, 3, &p));
  CHECK(find(&p, "\xe3\x81\x82\xe4\xb8\x80", 0).found);             /* あ一 */
  CHECK(find(&p, "\xe6\x9c\x89\xe9\x99\x90\xe4\xbc\x9a\xe7\xa4\xbe", 0).found); /* 有限会社 */
  CHECK(find(&p, "X\xe4\xb8\x80", 0).found); /* the font's own map comes first */
  npdf_text_page_destroy(&p);
  CHECK(npdf_document_text_page(doc, 2, &p));
  CHECK(p.count == 6 && !find(&p, "\xe6\xa2\xaf", 0).found); /* 梯 in Adobe-Japan1 */
  npdf_text_page_destroy(&p);
}

int main(void) {
  bytes file = {0};
  CHECK(read_file("tests/fixtures/visual/test_text_page.pdf", &file));
  npdf_document_out out = {0};
  if (file.data && npdf_document_open(file.data, file.size, &out) && out.doc) {
    horizontal(out.doc);
    vertical(out.doc);
    japan1(out.doc);
    npdf_text_page none = {0};
    CHECK(!npdf_document_text_page(out.doc, 9, &none));
    npdf_text_page_destroy(&none);
  } else {
    CHECK(!"open");
  }
  npdf_document *_Owned _Nullable doc = _Take(out.doc);
  if (doc) npdf_document_close(doc);
  free(_Take(file.data));
  if (failures) fprintf(stderr, "%d failure(s)\n", (int)failures);
  return failures ? 1 : 0;
}
