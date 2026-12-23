/* SPDX-License-Identifier: Apache-2.0
 * Soft masks and optional content. Fixtures:
 * scripts/gen-softmask-layers-fixture.py; coordinates are its page points.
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

static void test_masks(npdf_document *doc) {
  image im = {0};
  render(doc, 0, &im); /* ramp */
  CHECK(near(at(&im, 2, 50), 0xfffcfc));
  CHECK(near(at(&im, 100, 50), 0xff7f7f));
  CHECK(near(at(&im, 198, 50), 0xff0303));

  render(doc, 1, &im); /* alpha */
  CHECK(near(at(&im, 50, 50), 0x7f7fff));
  CHECK(at(&im, 150, 50) == BLUE);
  CHECK(at(&im, 100, 50) == WHITE);
  CHECK(at(&im, 50, 90) == WHITE);

  render(doc, 2, &im); /* backdrop */
  CHECK(at(&im, 10, 10) == BLUE);
  CHECK(at(&im, 190, 90) == BLUE);
  CHECK(at(&im, 100, 50) == WHITE);

  render(doc, 3, &im); /* transfer function */
  CHECK(near(at(&im, 2, 50), 0xff0303));
  CHECK(near(at(&im, 198, 50), 0xfffcfc));

  render(doc, 4, &im); /* scope and matrix */
  CHECK(at(&im, 50, 85) == RED);
  CHECK(at(&im, 150, 85) == WHITE);
  CHECK(at(&im, 150, 50) == BLUE);
  CHECK(at(&im, 45, 27) == GREEN);
  CHECK(at(&im, 60, 27) == WHITE);
  CHECK(at(&im, 150, 5) == GREEN);

  render(doc, 5, &im); /* stroke, image, shading, pattern, text */
  CHECK(at(&im, 50, 90) == RED);
  CHECK(at(&im, 50, 72) == BLUE);
  CHECK(at(&im, 50, 52) == 0xff00ff);
  CHECK(at(&im, 50, 32) == GREEN);
  int ink = 0, leaked = 0;
  for (int x = 0; x < 200; ++x) {
    for (int y = 1; y < 100; ++y) {
      if (x < 99 && y < 22) ink += at(&im, x, y) != WHITE;
      if (x > 100) leaked += at(&im, x, y) != WHITE;
    }
  }
  CHECK(ink > 100);
  CHECK(leaked == 0);

  render(doc, 6, &im); /* group: the hidden overlap does not shine through */
  CHECK(near(at(&im, 110, 20), 0xff7373));
  CHECK(near(at(&im, 140, 20), 0x4c4cff));
  CHECK(near(at(&im, 180, 20), 0x1919ff));
  CHECK(at(&im, 95, 20) == WHITE);
  free(_Take(im.rgb));
}

static void test_layers(npdf_document *doc) {
  image im = {0};
  render(doc, 0, &im);
  CHECK(at(&im, 20, 80) == GREEN);
  CHECK(at(&im, 80, 80) == BLUE);
  CHECK(at(&im, 140, 80) == GREEN); /* AnyOn */
  CHECK(at(&im, 170, 80) == GREEN); /* expression */
  CHECK(at(&im, 140, 50) == GREEN); /* unknown name */
  CHECK(at(&im, 140, 10) == GREEN); /* form */
  CHECK(at(&im, 188, 10) == GREEN); /* annotation */
  CHECK(at(&im, 5, 5) == WHITE);    /* form drawn in hidden content */
  int red = 0;
  for (int x = 0; x < 200; ++x)
    for (int y = 1; y < 100; ++y) red += at(&im, x, y) == RED;
  CHECK(red == 0);
  free(_Take(im.rgb));
}

static void check_text(npdf_document *doc, const char *__null_terminated want) {
  char *__single _Owned _Nullable text = NULL;
  size_t len = 0;
  int ok = npdf_document_extract_page_text(doc, 0, &text, &len);
  CHECK(ok && text);
  size_t n = strlen(want);
  CHECK(len == n);
  if (text && len == n) {
    const uint8_t *__bidi_indexable got = npdf_bytes_view(text, n);
    const char *__bidi_indexable expected = __null_terminated_to_indexable(want);
    int same = 1;
    for (size_t i = 0; i < n; ++i) same &= got[i] == (uint8_t)expected[i];
    CHECK(same);
  }
  free(text);
}

static void check_layer(npdf_document *doc, uint32_t index,
                        const char *__null_terminated want, int depth, int visible) {
  npdf_layer_info info;
  CHECK(npdf_document_layer_info(doc, index, &info));
  CHECK(info.depth == depth && info.visible == visible);
  CHECK(info.heading == (info.object_number == 0));
  CHECK(info.locked == (index == 0) && info.listed == (index < 5));
  char *_Owned _Nullable __null_terminated name = npdf_document_layer_name(doc, index);
  CHECK(name && strcmp(name, want) == 0);
  free(name);
}

static void test_switch(npdf_document *doc) {
  CHECK(npdf_document_layer_count(doc) == 6);
  check_layer(doc, 0, "Base", 0, 1);
  check_layer(doc, 1, "\u56f3", 1, 0);
  check_layer(doc, 2, "Lang\u00e9", 0, 1);
  check_layer(doc, 3, "English", 1, 1);
  check_layer(doc, 4, "German", 1, 0);
  check_layer(doc, 5, "Unlisted", 0, 1);
  CHECK(!npdf_document_set_layer_visible(doc, 2, 0)); /* a heading */
  CHECK(!npdf_document_set_layer_visible(doc, 6, 0));

  image im = {0};
  check_text(doc, "All Hello end");
  render(doc, 0, &im);
  CHECK(at(&im, 20, 50) == WHITE);
  CHECK(at(&im, 150, 20) == RED);
  CHECK(at(&im, 180, 20) == BLUE);

  CHECK(npdf_document_set_layer_visible(doc, 1, 1));
  CHECK(npdf_document_set_layer_visible(doc, 4, 1)); /* instead of English */
  check_layer(doc, 3, "English", 1, 0);
  check_text(doc, "All Hallo end\nForm");
  render(doc, 0, &im);
  CHECK(at(&im, 20, 50) == RED);
  CHECK(npdf_document_set_layer_visible(doc, 4, 0)); /* now neither */
  check_text(doc, "All end");

  npdf_document_reset_layers(doc);
  npdf_document_hide_annotations(doc, NPDF_ANNOTATIONS_MARKUP);
  render(doc, 0, &im);
  CHECK(at(&im, 20, 50) == WHITE);
  CHECK(at(&im, 150, 20) == WHITE);
  CHECK(at(&im, 180, 20) == BLUE);
  npdf_document_hide_annotations(doc, NPDF_ANNOTATIONS_FIELDS);
  render(doc, 0, &im);
  CHECK(at(&im, 150, 20) == RED);
  CHECK(at(&im, 180, 20) == WHITE);
  npdf_document_hide_annotations(doc, NPDF_ANNOTATIONS_ALL);
  render(doc, 0, &im);
  CHECK(at(&im, 150, 20) == WHITE);
  CHECK(at(&im, 180, 20) == WHITE);
  npdf_document_hide_annotations(doc, 0);
  render(doc, 0, &im);
  CHECK(at(&im, 150, 20) == RED);
  check_text(doc, "All Hello end");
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
  with("tests/fixtures/visual/test_softmask_groups.pdf", test_masks);
  with("tests/fixtures/visual/test_layers.pdf", test_layers);
  with("tests/fixtures/visual/test_layers_base_off.pdf", test_layers);
  with("tests/fixtures/visual/test_layers_switch.pdf", test_switch);
  if (failures) return 1;
  printf("soft masks and layers: OK\n");
  return 0;
}
