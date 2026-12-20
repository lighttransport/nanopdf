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

static int failures = 0;
#define CHECK(cond, ...)                                            \
  do {                                                              \
    if (!(cond)) {                                                  \
      failures++;                                                   \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                               \
  } while (0)

static int read_file(const char *path, uint8_t **out, size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  uint8_t *b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
  if (!b) { fclose(f); return 0; }
  fread(b, 1, (size_t)sz, f);
  fclose(f);
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] :
      "tests/fixtures/visual/test_image_transform.pdf";
  uint8_t *data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    return 1;
  }
  npdf_document_out _doc_out = {0};
  npdf_document *doc = NULL;
  CHECK(npdf_document_open(data, size, &_doc_out));
  doc = _doc_out.doc;
  if (!doc) { free(data); return 1; }

  npdf_value page;
  npdf_value_init(&page);
  CHECK(npdf_document_get_page(doc, 0, &page));

  npdf_image *imgs = NULL;
  uint32_t n = 0;
  CHECK(npdf_page_collect_images(doc, &page, &imgs, &n));
  printf("images on page 0: %u\n", n);
  CHECK(n == 4);
  if (n >= 1) {
    npdf_image *im = &imgs[0];
    printf("first image: %ux%u bpc=%d cs=%s pixels=%zu\n", im->width,
           im->height, im->bits_per_component, im->colorspace ? im->colorspace : "-",
           im->pixel_size);
    CHECK(im->width == 4 && im->height == 4);
    CHECK(im->pixel_size == 4u * 4u * 3u);
    if (im->pixel_size >= 6) {
      CHECK(im->pixels[0] == 255 && im->pixels[1] == 0 && im->pixels[2] == 0,
            "expected red first pixel");
      CHECK(im->pixels[3] == 0 && im->pixels[4] == 255 && im->pixels[5] == 0,
            "expected green second pixel");
    }
    for (uint32_t i = 0; i < n; ++i) {
      npdf_image_destroy(&imgs[i]);
    }
    free(imgs);
  }
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  free(data);

  printf(failures == 0 ? "image smoke: OK\n" : "image smoke: %d failure(s)\n",
         failures);
  return failures == 0 ? 0 : 1;
}
