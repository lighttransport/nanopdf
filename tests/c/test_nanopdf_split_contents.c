/* SPDX-License-Identifier: Apache-2.0
 * A page whose content streams are split between operands and operators.
 * Fixture: scripts/gen-split-contents-fixture.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-image.h"
#include "npdf-text.h"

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

__unsafe static npdf_image *__bidi_indexable image_view(npdf_image *p,
                                                        size_t n) {
  return NPDF_VIEW(npdf_image *, p, n ? n : 1);
}
__unsafe static void destroy_images(npdf_image *_Owned _Nullable imgs,
                                    size_t n) {
  if (!imgs) return;
  npdf_image *__bidi_indexable v = image_view(imgs, n);
  for (size_t i = 0; i < n; i++) {
    if (v[i].pixels) free(v[i].pixels);
  }
  free(imgs);
}

__unsafe static int starts_with_split(const char *__single _Noescape text,
                                      size_t len) {
  const char *__bidi_indexable t = NPDF_VIEW(const char *, text, len + 1);
  return len >= 5 && t[0] == 'S' && t[1] == 'p' && t[2] == 'l' && t[3] == 'i' &&
         t[4] == 't';
}

static void check(npdf_document *doc) {
  image im = {0};
  render(doc, 0, &im);
  int ink = 0;
  for (int x = 0; x < 100; ++x)
    for (int y = 45; y < 90; ++y) ink += at(&im, x, y) == 0;
  CHECK(ink > 200);                      /* [...] | TJ */
  CHECK(at(&im, 120, 25) == 0xff0000);   /* x y | w h re | f */
  CHECK(at(&im, 170, 20) == 0x0000ff);   /* /I | Do */
  CHECK(at(&im, 20, 20) == 0);           /* q ... | ... Q */
  free(_Take(im.rgb));

  char *__single _Owned _Nullable text = NULL;
  size_t len = 0;
  CHECK(npdf_document_extract_page_text(doc, 0, &text, &len));
  int same = 0;
  if (text) {
    same = starts_with_split(text, len);
    free(text);
  }
  CHECK(same);

  npdf_value page;
  npdf_value_init(&page);
  CHECK(npdf_document_get_page(doc, 0, &page));
  uint32_t count = 0;
  npdf_image *__single _Owned _Nullable images = npdf_page_collect_images(doc, &page, &count);
  CHECK(images != NULL);
  CHECK(count == 1);
  if (images) destroy_images(images, count);
  npdf_value_destroy(&page);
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
  with("tests/fixtures/visual/test_split_contents.pdf", check);
  if (failures) return 1;
  printf("split contents: OK\n");
  return 0;
}
