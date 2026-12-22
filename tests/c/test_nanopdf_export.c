/* SPDX-License-Identifier: Apache-2.0
 * Pages as SVG and canvas scripts, and the geometry they share with rendering.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-document.h"
#include "npdf-export.h"
#include "npdf-render.h"
#include "npdf-xml.h"

static _Atomic int failures = 0;
#define CHECK(x)                                      \
  do {                                                \
    if (!(x)) {                                       \
      fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
      ++failures;                                     \
    }                                                 \
  } while (0)

#define VISUAL "tests/fixtures/visual/"

/* A file, which the document borrows. */
__unsafe static npdf_document *_Nullable _Owned open_file(const char *__null_terminated path,
                                                          npdf_flate_out *bytes) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  rewind(f);
  uint8_t *data = (uint8_t *)malloc(n > 0 ? (size_t)n : 1);
  size_t got = data && n > 0 ? fread(npdf_mut_bytes_view(data, (size_t)n), 1, (size_t)n, f) : 0;
  fclose(f);
  free(bytes->data);
  bytes->size = got;
  bytes->data = data;
  npdf_document_out out = {0};
  if (got) npdf_document_open(npdf_bytes_view(data, got), got, &out);
  return out.doc;
}

/* Export as a C string, NULL on failure. */
__unsafe static char *_Nullable export_text(npdf_document *doc, uint32_t page,
                                            const npdf_export_options *_Nullable options) {
  npdf_flate_out out = {0};
  if (!npdf_export_page(doc, page, options, &out) || !out.data) return NULL;
  char *s = (char *)malloc(out.size + 1);
  if (s) {
    npdf_memcpy_bytes(s, out.data, out.size);
    npdf_mut_bytes_view(s, out.size + 1)[out.size] = 0;
  }
  free(out.data);
  return s;
}

static int count(const char *s, const char *what) {
  int n = 0;
  for (const char *p = strstr(s, what); p; p = strstr(p + 1, what)) ++n;
  return n;
}

__unsafe static int contains(const char *s, const char *_Noescape what) {
  return strstr(s, __unsafe_forge_null_terminated(const char *, what)) != NULL;
}

/* Every `#id` used has been defined. */
static int references_hold(const char *svg, const char *use) {
  int good = 1;
  const size_t skip = strlen(use);
  for (const char *p = strstr(svg, use); p; p = strstr(p + 1, use)) {
    char id[64] = {'i', 'd', '=', '"'};
    size_t n = 4;
    const char *q = p;
    for (size_t i = 0; i < skip; ++i) ++q;
    for (; n < sizeof(id) - 2 && *q && *q != '"' && *q != ')'; ++q) id[n++] = *q;
    id[n] = '"';
    if (!contains(svg, id)) good = 0;
  }
  return good;
}

/* Every page of every kind of content, both ways. */
__unsafe static void check_all(const char *name) {
  char path[256];
  npdf_flate_out bytes = {0};
  snprintf(path, sizeof(path), VISUAL "%s.pdf", name);
  npdf_document *doc = open_file(path, &bytes);
  if (!doc) {
    fprintf(stderr, "cannot open %s\n", path);
    ++failures;
    free(bytes.data);
  bytes.size = 0;
  bytes.data = NULL;
    return;
  }
  uint32_t pages = npdf_document_page_count(doc);
  for (uint32_t i = 0; i < pages; ++i) {
    npdf_export_options canvas = {0};
    canvas.format = NPDF_EXPORT_CANVAS_JS;
    char *_Nullable __null_terminated svg = export_text(doc, i, NULL);
    char *_Nullable __null_terminated script = export_text(doc, i, &canvas);
    if (!svg || !script) {
      fprintf(stderr, "%s: page %u was not exported\n", name, i + 1);
      ++failures;
    } else {
      npdf_xml xml = {0};
      if (!npdf_xml_parse(NPDF_VIEW(const uint8_t *, svg, strlen(svg)), strlen(svg), &xml) ||
          !references_hold(svg, "href=\"#") || !references_hold(svg, "url(#")) {
        fprintf(stderr, "%s: page %u is not sound SVG\n", name, i + 1);
        ++failures;
      }
      npdf_xml_destroy(&xml);
      /* Quotes and brackets pair up: nothing was cut off. */
      if (count(script, "(") != count(script, ")") || count(script, "{") != count(script, "}") ||
          count(script, "\"") % 2 || !strstr(script, "async function drawPage(canvas, scale = 1)")) {
        fprintf(stderr, "%s: page %u is not a sound script\n", name, i + 1);
        ++failures;
      }
    }
    free(svg);
    free(script);
  }
  npdf_document_close(doc);
  free(bytes.data);
  bytes.size = 0;
  bytes.data = NULL;
}

__unsafe static void check_options(void) {
  npdf_flate_out bytes = {0};
  npdf_document *doc = open_file(VISUAL "test_export.pdf", &bytes);
  CHECK(doc != NULL);
  if (!doc) return;
  npdf_export_options o = {0};
  o.name = "p1_";
  char *_Nullable __null_terminated s = export_text(doc, 1, &o);
  CHECK(s && strstr(s, "<pattern id=\"p1_") && references_hold(s, "url(#"));
  free(s);
  o.format = NPDF_EXPORT_CANVAS_HTML;
  o.name = "showIt";
  s = export_text(doc, 1, &o);
  CHECK(s && strstr(s, "async function showIt(") && strstr(s, "showIt(document.getElementById"));
  CHECK(s && !strncmp(s, "<!DOCTYPE html>", 15));
  free(s);
  static const char *const bad[] = {"", "1a", "a b", "a\"b", "a-b",
                                    "a_name_that_is_a_good_deal_too_long"};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
    o.name = bad[i];
    s = export_text(doc, 0, &o);
    CHECK(!s);
    free(s);
  }
  o.name = NULL;
  o.max_size = 50;
  s = export_text(doc, 0, &o);
  CHECK(!s);
  free(s);
  o.max_size = 0;
  s = export_text(doc, 99, &o);
  CHECK(!s);
  free(s);
  npdf_document_close(doc);
  free(bytes.data);
  bytes.size = 0;
  bytes.data = NULL;
}

/* What is written, for a few things that must not become something else. */
__unsafe static void check_output(void) {
  npdf_flate_out bytes = {0};
  npdf_document *doc = open_file(VISUAL "test_export.pdf", &bytes);
  if (!doc) return;
  /* Curves stay curves; with y the second control point is the end. */
  char *_Nullable __null_terminated s = export_text(doc, 0, NULL);
  CHECK(s && strstr(s, "M10 90C10 90 50 10 90 50"));
  CHECK(s && strstr(s, "C120 10 190 10 190 10"));
  CHECK(s && strstr(s, "viewBox=\"0 0 200 100\""));
  free(s);
  s = export_text(doc, 2, NULL); /* turned */
  CHECK(s && strstr(s, "viewBox=\"0 0 100 200\""));
  free(s);
  s = export_text(doc, 3, NULL);
  CHECK(s && count(s, "<linearGradient") == 1 && count(s, "<radialGradient") == 1);
  CHECK(s && count(s, "stop-opacity=\"0\"") == 3 && !strstr(s, "<image"));
  free(s);
  npdf_document_close(doc);
  free(bytes.data);
  bytes.size = 0;
  bytes.data = NULL;

  /* Text: glyphs are defined once, and there is text to search. */
  doc = open_file(VISUAL "synthetic_text_search_selection.pdf", &bytes);
  CHECK(doc != NULL);
  if (!doc) return;
  npdf_export_options o = {0};
  s = export_text(doc, 0, &o);
  CHECK(s && strstr(s, "<text ") && count(s, "<use ") > count(s, "<path id="));
  free(s);
  o.no_text = 1;
  s = export_text(doc, 0, &o);
  CHECK(s && !strstr(s, "<text "));
  free(s);
  npdf_document_close(doc);
  free(bytes.data);
  bytes.size = 0;
  bytes.data = NULL;
}

/* The same pages rendered: red, green and blue at points from the top left. */
typedef struct {
  uint32_t page, x, y;
  uint8_t rgb[3];
} sample;

__unsafe static void check_rendered(void) {
  static const sample samples[] = {
      {0, 40, 60, {0, 0, 0}},        {0, 20, 60, {255, 255, 255}}, /* v */
      {0, 130, 40, {0, 0, 255}},     {0, 115, 30, {255, 255, 255}}, /* y */
      {1, 20, 70, {255, 0, 0}},      {1, 10, 80, {0, 0, 255}}, /* not moved by cm or crop */
      {2, 15, 15, {0, 0, 255}},      {2, 12, 32, {255, 0, 0}}, /* turned */
      {3, 100, 20, {128, 0, 128}},   {3, 20, 20, {255, 0, 0}},
      {3, 180, 20, {255, 255, 255}}, {3, 50, 75, {255, 255, 255}},
      {4, 1100, 50, {0, 128, 0}},    {4, 1300, 50, {0, 0, 255}}, /* not cut off */
  };
  npdf_flate_out bytes = {0};
  npdf_document *doc = open_file(VISUAL "test_export.pdf", &bytes);
  if (!doc) return;
  for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
    const sample *t = &samples[i];
    /* Twice the size: the cell on page 5 is larger than a tile may get. */
    const uint32_t scale = 2;
    npdf_value page;
    uint8_t *__single _Owned _Nullable pixels = NULL;
    uint32_t w = 0, h = 0;
    size_t size = 0;
    npdf_value_init(&page);
    if (npdf_document_get_page(doc, t->page, &page) &&
        npdf_page_render(doc, &page, scale, &pixels, &w, &h, &size) && pixels) {
      const uint8_t *__bidi_indexable p =
          npdf_bytes_view(pixels, size) + ((size_t)t->y * scale * w + t->x * scale) * 3;
      int near = 1;
      for (int k = 0; k < 3; ++k) near = near && abs(p[k] - t->rgb[k]) <= 6;
      if (!near) {
        fprintf(stderr, "page %u at %u,%u: %d %d %d\n", t->page + 1, t->x, t->y, p[0], p[1], p[2]);
        ++failures;
      }
    } else {
      ++failures;
    }
    free(pixels);
    npdf_value_destroy(&page);
  }
  npdf_document_close(doc);
  free(bytes.data);
  bytes.size = 0;
  bytes.data = NULL;
}

int main(void) {
  static const char *const files[] = {
      "blank",           "test_annotations",    "test_blendmodes",  "test_blendmodes_all",
      "test_cmyk",       "test_curves",         "test_export",      "test_fallback_fonts",
      "test_groups",     "test_image_transform", "test_inline_type3", "test_layers",
      "test_linestyles", "test_sfnt_cmap",      "test_shadings",    "test_smooth_text",
      "test_softmask",   "test_softmask_groups", "test_split_contents", "test_strokes",
      "test_transforms", "test_winding"};
  for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) check_all(files[i]);
  check_options();
  check_output();
  check_rendered();
  if (failures) fprintf(stderr, "%d checks failed\n", failures);
  return failures != 0;
}
