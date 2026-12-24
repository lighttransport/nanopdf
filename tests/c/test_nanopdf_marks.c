/* SPDX-License-Identifier: Apache-2.0
 * Marks that can still be edited (npdf_writer_add_marks): each kind must be stored as an
 * annotation with a picture, or be drawn into the page, and look the same on cropped and turned pages. The pages of
 * the fixture (scripts/gen-page-geometry-fixture.py) all show an area of 300 x 200 points.
 */
#define _GNU_SOURCE /* memmem */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-annot-write.h"
#include "npdf-document.h"
#include "npdf-jpeg-write.h"
#include "npdf-object.h"
#include "npdf-render.h"
#include "npdf-text-util.h"

static _Atomic int failures = 0;
#define CHECK(x)                                      \
  do {                                                \
    if (!(x)) {                                       \
      fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
      ++failures;                                     \
    }                                                 \
  } while (0)

enum { MARKS = 13 };

__unsafe static uint8_t *_Nullable _Owned read_file(const char *__null_terminated path, size_t *size) {
  FILE *in = fopen(path, "rb");
  *size = 0;
  if (!in) return NULL;
  fseek(in, 0, SEEK_END);
  long n = ftell(in);
  rewind(in);
  uint8_t *data = n > 0 ? (uint8_t *)malloc((size_t)n) : NULL;
  if (data && fread(data, 1, (size_t)n, in) == (size_t)n) *size = (size_t)n;
  fclose(in);
  return data;
}

/* From shown points, measured from the top left corner, to the page's own. */
static void place(const npdf_page_view *v, const double *__counted_by(2 * n) from,
                  double *__counted_by(2 * n) to, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    const double x = from[2 * i], y = from[2 * i + 1];
    to[2 * i] = v->to_page[0] * x + v->to_page[2] * y + v->to_page[4];
    to[2 * i + 1] = v->to_page[1] * x + v->to_page[3] * y + v->to_page[5];
  }
}

/* Add one mark of each kind to every page. */
__unsafe static int add_all(npdf_writer *w, npdf_document *doc, uint32_t pages, int flat) {
  static const uint8_t picture[16] = {255, 0,   0,   255, 0,   255, 0,   255,
                                      0,   0,   255, 255, 255, 255, 255, 0};
  static const struct {
    npdf_mark_kind kind;
    double at[4];
    double color[3];
  } kinds[MARKS] = {
      {NPDF_MARK_SQUARE, {10, 10, 50, 40}, {1, 0, 0}},
      {NPDF_MARK_CIRCLE, {60, 10, 100, 40}, {0, 1, 0}},
      {NPDF_MARK_LINE, {110, 25, 150, 25}, {0, 0, 1}},
      {NPDF_MARK_ARROW, {160, 25, 200, 25}, {0, 0, 1}},
      {NPDF_MARK_INK, {210, 25, 250, 25}, {1, 0, 1}},
      {NPDF_MARK_HIGHLIGHT, {10, 60, 50, 80}, {1, 1, 0}},
      {NPDF_MARK_UNDERLINE, {60, 60, 100, 80}, {1, 0, 0}},
      {NPDF_MARK_SQUIGGLY, {110, 60, 150, 80}, {1, 0, 0}},
      {NPDF_MARK_STRIKEOUT, {160, 60, 200, 80}, {1, 0, 0}},
      {NPDF_MARK_TEXT, {10, 100, 110, 130}, {1, 0, 0}},
      {NPDF_MARK_NOTE, {120, 100, 140, 120}, {1, 0.9, 0.4}},
      {NPDF_MARK_IMAGE, {160, 100, 200, 140}, {0, 0, 0}},
      {NPDF_MARK_LINK, {210, 100, 250, 120}, {0, 0, 0}},
  };
  npdf_mark *m = calloc((size_t)pages * MARKS, sizeof(*m));
  double *points = calloc((size_t)pages * MARKS, 8 * sizeof(double));
  if (!m || !points) {
    free(m);
    free(points);
    return 0;
  }
  for (uint32_t page = 0; page < pages; ++page) {
    npdf_page_view v = {0};
    CHECK(npdf_document_page_view(doc, page, &v));
    CHECK(v.width == 300 && v.height == 200);
    /* A page can have larger units. */
    const double unit = fabs(v.to_page[0]) + fabs(v.to_page[1]);
    for (int k = 0; k < MARKS; ++k) {
      npdf_mark *to = &m[page * MARKS + k];
      double *q = &points[8 * (page * MARKS + k)];
      const double *a = kinds[k].at;
      to->kind = kinds[k].kind;
      to->page = page;
      for (int i = 0; i < 3; ++i) to->color[i] = kinds[k].color[i];
      place(&v, a, to->rect, 2);
      to->width = 4 * unit;
      if (k == 0) to->filled = 1;
      if (to->kind == NPDF_MARK_LINE || to->kind == NPDF_MARK_ARROW || to->kind == NPDF_MARK_INK) {
        place(&v, a, q, 2);
        to->point_count = 2;
        to->points = NPDF_VIEW(const double *, q, 4);
      } else if (k >= 5 && k <= 8) {
        const double corners[8] = {a[0], a[1], a[2], a[1], a[0], a[3], a[2], a[3]};
        place(&v, corners, q, 4);
        to->point_count = 4;
        to->points = NPDF_VIEW(const double *, q, 8);
      }
      if (k == 5) to->opacity = 0.5;
      if (to->kind == NPDF_MARK_TEXT) {
        to->text = "MMMMMM";
        to->font_size = 16 * unit;
      }
      if (to->kind == NPDF_MARK_NOTE) to->text = "Pr\xc3\xbc" "fen";
      if (to->kind == NPDF_MARK_IMAGE) {
        to->image_width = to->image_height = 2;
        to->image_size = sizeof(picture);
        to->image = NPDF_VIEW(const uint8_t *, picture, sizeof(picture));
      }
      to->target = pages - 1;
    }
  }
  size_t missing = 99;
  const npdf_mark *__bidi_indexable all = NPDF_VIEW(const npdf_mark *, m, pages * MARKS);
  const size_t n = (size_t)pages * MARKS;
  int ok = flat ? npdf_writer_draw_marks(w, all, n, &missing)
                : npdf_writer_add_marks(w, all, n, &missing);
  CHECK(missing == 0);
  /* What cannot be added must not change anything. */
  npdf_mark bad = m[0];
  bad.page = pages;
  CHECK(!npdf_writer_add_marks(w, &bad, 1, NULL));
  bad = m[0];
  bad.rect[2] = bad.rect[0];
  CHECK(!npdf_writer_add_marks(w, &bad, 1, NULL));
  bad = m[2];
  bad.points = NULL;
  bad.point_count = 0;
  CHECK(!npdf_writer_add_marks(w, &bad, 1, NULL));
  bad = m[11];
  bad.image_size = 0;
  bad.image = NULL;
  CHECK(!npdf_writer_add_marks(w, &bad, 1, NULL));
  bad = m[12];
  bad.target = pages;
  CHECK(!npdf_writer_add_marks(w, &bad, 1, NULL));
  free(m);
  free(points);
  return ok;
}

typedef struct {
  uint32_t w, h;
  size_t size;
  uint8_t *_Nullable _Owned __counted_by_or_null(size) px;
} picture;

/* 1 if the pixel is about r, g, b. */
static int is(const picture *p, int x, int y, int r, int g, int b) {
  const uint8_t *_Nullable __bidi_indexable px = p->px;
  if (!px || p->w != 300 || p->h != 200) return 0;
  const size_t i = 3 * ((size_t)y * p->w + (size_t)x);
  int ok = abs(px[i] - r) < 60 && abs(px[i + 1] - g) < 60 && abs(px[i + 2] - b) < 60;
  if (!ok) fprintf(stderr, "(%d, %d) is %d %d %d\n", x, y, px[i], px[i + 1], px[i + 2]);
  return ok;
}

__unsafe static void check_page(npdf_document *doc, uint32_t index, int flat) {
  static const char *const kinds[MARKS] = {"Square",    "Circle",    "Line",     "Line", "Ink",
                                           "Highlight", "Underline", "Squiggly", "StrikeOut",
                                           "FreeText",  "Text",      "Stamp",    "Link"};
  npdf_value page, annots;
  npdf_value_init(&page);
  npdf_value_init(&annots);
  CHECK(npdf_document_get_page(doc, index, &page));
  const npdf_value *list = npdf_value_dict_get_const(&page, "Annots");
  CHECK(list && npdf_resolve_copy(doc, list, &annots));
  /* A note and a link cannot be part of the page. */
  CHECK(npdf_value_array_length(&annots) == (flat ? 2 : MARKS));
  for (size_t i = 0; !flat && i < npdf_value_array_length(&annots) && i < MARKS; ++i) {
    npdf_value a;
    npdf_value_init(&a);
    CHECK(npdf_resolve_copy(doc, npdf_value_array_get_const(&annots, i), &a));
    const npdf_value *type = npdf_value_dict_get_const(&a, "Subtype");
    const char *_Nullable __null_terminated name = type ? npdf_value_name(type) : NULL;
    CHECK(name && !strcmp(name, __unsafe_forge_null_terminated(const char *, kinds[i])));
    CHECK((npdf_value_dict_get_const(&a, "AP") != NULL) == (i != 12));
    CHECK((npdf_value_dict_get_const(&a, "LE") != NULL) == (i == 3));
    CHECK((npdf_value_dict_get_const(&a, "Dest") != NULL) == (i == 12));
    CHECK((npdf_value_dict_get_const(&a, "QuadPoints") != NULL) == (i >= 5 && i <= 8));
    CHECK((npdf_value_dict_get_const(&a, "Contents") != NULL) == (i == 9 || i == 10));
    npdf_value_destroy(&a);
  }
  picture p = {0};
  uint8_t *__single _Owned _Nullable px = NULL;
  size_t n = 0;
  CHECK(npdf_page_render(doc, &page, 1, &px, &p.w, &p.h, &n));
  p.size = n;
  p.px = NPDF_VIEW(uint8_t *, px, n);
  const int before = failures;
  CHECK(is(&p, 30, 25, 255, 0, 0));      /* filled */
  CHECK(is(&p, 62, 25, 0, 255, 0));      /* the edge of the oval */
  CHECK(is(&p, 80, 25, 255, 255, 255));  /* and its middle */
  CHECK(is(&p, 62, 12, 255, 255, 255));  /* outside, in its corner */
  CHECK(is(&p, 130, 25, 0, 0, 255));
  CHECK(is(&p, 193, 21, 0, 0, 255));     /* the head of the arrow */
  CHECK(is(&p, 193, 29, 0, 0, 255));
  CHECK(is(&p, 167, 21, 255, 255, 255)); /* none at its start */
  CHECK(is(&p, 230, 25, 255, 0, 255));
  CHECK(is(&p, 30, 70, 255, 255, 128));  /* half transparent */
  CHECK(is(&p, 80, 65, 255, 255, 255));
  CHECK(is(&p, 180, 71, 255, 0, 0) || is(&p, 180, 70, 255, 0, 0));
  CHECK(is(&p, 170, 110, 255, 0, 0));    /* the image is upright */
  CHECK(is(&p, 190, 110, 0, 255, 0));
  CHECK(is(&p, 170, 130, 0, 0, 255));
  CHECK(is(&p, 190, 130, 255, 255, 255));
  /* Text runs from left to right at the top of its box. */
  int x0 = 300, x1 = 0, y0 = 200, y1 = 0;
  const uint8_t *__bidi_indexable v = npdf_bytes_view(px, n);
  if (p.w == 300 && p.h == 200)
    for (int y = 96; y < 134; ++y)
      for (int x = 6; x < 114; ++x)
        if (v[3 * (y * 300 + x) + 1] < 128) {
          x0 = x < x0 ? x : x0;
          x1 = x > x1 ? x : x1;
          y0 = y < y0 ? y : y0;
          y1 = y > y1 ? y : y1;
        }
  CHECK(x0 >= 10 && x0 < 18 && x1 > 80 && x1 < 110);
  CHECK(y0 >= 100 && y1 < 120 && y1 - y0 > 7 && y1 - y0 < 14);
  if (failures != before) fprintf(stderr, "on page %u\n", (unsigned)index + 1);
  free(px);
  npdf_value_destroy(&annots);
  npdf_value_destroy(&page);
}

__unsafe static void run(int flat) {
  size_t size = 0, out_size = 0;
  uint8_t *data = read_file("tests/fixtures/forms/page-geometry.pdf", &size);
  CHECK(data && size);
  if (!data) return;
  npdf_document_out d = {0};
  CHECK(npdf_document_open(npdf_bytes_view(data, size), size, &d));
  npdf_writer *w = npdf_writer_create();
  uint8_t *__single _Owned _Nullable out = NULL;
  const uint32_t pages = d.doc ? npdf_document_page_count(d.doc) : 0;
  CHECK(pages == 9);
  if (w && d.doc) {
    CHECK(npdf_writer_load_existing(w, npdf_bytes_view(data, size), size));
    CHECK(npdf_writer_add_marks(w, NULL, 0, NULL) == 0);
    CHECK(add_all(w, d.doc, pages, flat));
    CHECK(npdf_writer_write_incremental(w, &out, &out_size));
  }
  if (w) npdf_writer_destroy(w);
  if (d.doc) npdf_document_close(d.doc);
  npdf_document_out e = {0};
  CHECK(out && npdf_document_open(npdf_bytes_view(out, out_size), out_size, &e));
  const char *_Nullable save = getenv("MARKS_OUT");
  FILE *f = save ? fopen(save, "wb") : NULL;
  if (f && out) fwrite(npdf_bytes_view(out, out_size), 1, out_size, f);
  if (f) fclose(f);
  if (e.doc) {
    for (uint32_t i = 0; i < pages; ++i) check_page(e.doc, i, flat);
    npdf_document_close(e.doc);
  }
  free(out);
  free(data);
}

/* A page that is one JPEG file, which is stored as it is. */
__unsafe static void run_jpeg(void) {
  uint8_t pixels[3 * 40 * 20];
  for (size_t i = 0; i < sizeof(pixels); ++i) pixels[i] = i % 3 == 0 ? 200 : 30;
  npdf_flate_out jpeg = {0};
  CHECK(npdf_jpeg_encode(pixels, sizeof(pixels), 40, 20, 3, 95, 0, &jpeg));
  npdf_writer *w = npdf_writer_create(), *u = npdf_writer_create();
  uint8_t *__single _Owned _Nullable empty = NULL;
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t empty_size = 0, size = 0;
  static const uint8_t none[1] = {' '};
  CHECK(w && u && npdf_writer_add_page(w, 80, 40, none, 1) &&
        npdf_writer_write(w, &empty, &empty_size) &&
        npdf_writer_load_existing(u, npdf_bytes_view(empty, empty_size), empty_size));
  npdf_mark m = {0};
  m.kind = NPDF_MARK_IMAGE;
  m.rect[2] = 80;
  m.rect[3] = 40;
  const uint8_t *__bidi_indexable file = npdf_bytes_view(jpeg.data, jpeg.size);
  m.jpeg_size = 10; /* cut off */
  m.jpeg = file;
  if (u) {
    CHECK(!npdf_writer_draw_marks(u, &m, 1, NULL));
    npdf_writer_destroy(u);
  }
  u = npdf_writer_create();
  m.jpeg_size = jpeg.size;
  m.jpeg = file;
  CHECK(u && npdf_writer_load_existing(u, npdf_bytes_view(empty, empty_size), empty_size) &&
        npdf_writer_draw_marks(u, &m, 1, NULL) && npdf_writer_write_incremental(u, &out, &size));
  CHECK(out && memmem(npdf_bytes_view(out, size), size, file, jpeg.size));
  npdf_document_out d = {0};
  CHECK(out && npdf_document_open(npdf_bytes_view(out, size), size, &d));
  npdf_value page;
  npdf_value_init(&page);
  if (d.doc && npdf_document_get_page(d.doc, 0, &page)) {
    uint8_t *__single _Owned _Nullable px = NULL;
    uint32_t width = 0, height = 0;
    size_t n = 0;
    CHECK(npdf_page_render(d.doc, &page, 1, &px, &width, &height, &n) && width == 80 && height == 40);
    const uint8_t *__bidi_indexable v = npdf_bytes_view(px, n);
    for (size_t i = 0; px && i < n; i += 3 * 37) CHECK(abs(v[i] - 200) < 6 && abs(v[i + 1] - 30) < 6);
    free(px);
  }
  npdf_value_destroy(&page);
  if (d.doc) npdf_document_close(d.doc);
  if (w) npdf_writer_destroy(w);
  if (u) npdf_writer_destroy(u);
  free(empty);
  free(out);
  free(jpeg.data);
}

int main(void) {
  run(0);
  run(1);
  run_jpeg();
  printf("marks: %s\n", failures ? "FAILED" : "OK");
  return failures ? 1 : 0;
}
