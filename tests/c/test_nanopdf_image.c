/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_image.c — image XObject extraction smoke test.
 *
 * Extracts the transformed image XObjects from the tracked synthetic visual
 * fixture and verifies their decoded dimensions and representative pixels.
 */
#include <stdio.h>
#include <stdlib.h>

#include "npdf.h"
#include "npdf-image.h"

static _Atomic int failures = 0;
#define CHECK(cond, ...)                                            \
  do {                                                              \
    if (!(cond)) {                                                  \
      failures++;                                                   \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                               \
  } while (0)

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
static int read_file(const char *path, uint8_t *_Owned _Nullable *out,
                     size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  uint8_t *b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
  if (!b) { fclose(f); return 0; }
  size_t got = fread(b, 1, (size_t)sz, f);
  fclose(f);
  if (got != (size_t)sz) { free(b); return 0; }
  if (*out) free(_Take(*out));
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] :
      "tests/fixtures/visual/test_image_transform.pdf";
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    if (data) free(_Take(data));
    return 1;
  }
  if (!data) return 1;
  npdf_document_out _doc_out = {0};
  npdf_document *__single _Owned _Nullable doc = NULL;
  const uint8_t *__bidi_indexable data_v = npdf_bytes_view(data, size);
  CHECK(npdf_document_open(data_v, size, &_doc_out));
  doc = _Take(_doc_out.doc);
  if (!doc) { free(data); return 1; }

  npdf_value page;
  npdf_value_init(&page);
  CHECK(npdf_document_get_page(doc, 0, &page));

  uint32_t n = 0;
  npdf_image *__single _Owned _Nullable imgs = npdf_page_collect_images(doc, &page, &n);
  CHECK(imgs != NULL);
  printf("images on page 0: %u\n", n);
  CHECK(n == 4);
  if (imgs) {
    npdf_image *__bidi_indexable imgs_v = image_view(imgs, n ? n : 1);
    if (n >= 1) {
      npdf_image *im = &imgs_v[0];
      printf("first image: %ux%u bpc=%d cs=%s pixels=%zu\n", im->width,
             im->height, im->bits_per_component, im->colorspace,
             im->pixel_size);
      CHECK(im->width == 4 && im->height == 4);
      CHECK(im->pixel_size == 4u * 4u * 3u);
      if (im->pixel_size >= 6 && im->pixels) {
        CHECK(im->pixels[0] == 255 && im->pixels[1] == 0 && im->pixels[2] == 0,
              "expected red first pixel");
        CHECK(im->pixels[3] == 0 && im->pixels[4] == 255 && im->pixels[5] == 0,
              "expected green second pixel");
      }
    }
    destroy_images(_Take(imgs), n);
  }
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  free(data);

  if (failures == 0) {
    printf("image smoke: OK\n");
  } else {
    printf("image smoke: %d failure(s)\n", failures);
  }
  return failures == 0 ? 0 : 1;
}
