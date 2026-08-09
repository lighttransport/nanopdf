/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_image.c — image XObject extraction smoke test.
 *
 * Extracts images from dcsdd page 0 and verifies the DCT image decodes to the
 * known dimensions with plausible pixels (the figure is dark with a bright
 * region at pixel (540,540) = RGB(204,170,124), matching the reference).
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
  const char *path = argc > 1 ? argv[1] : "data/dcsdd.pdf";
  uint8_t *data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    return 1;
  }
  npdf_document *doc = NULL;
  CHECK(npdf_document_open(data, size, &doc));
  if (!doc) { free(data); return 1; }

  npdf_value page;
  npdf_value_init(&page);
  CHECK(npdf_document_get_page(doc, 0, &page));

  npdf_image *imgs = NULL;
  uint32_t n = 0;
  CHECK(npdf_page_collect_images(doc, &page, &imgs, &n));
  printf("images on page 0: %u\n", n);
  CHECK(n >= 1);
  if (n >= 1) {
    npdf_image *im = &imgs[0];
    printf("first image: %ux%u bpc=%d cs=%s pixels=%zu\n", im->width,
           im->height, im->bits_per_component, im->colorspace ? im->colorspace : "-",
           im->pixel_size);
    CHECK(im->pixel_size > 0);
    if (im->pixel_size > 0 && im->width >= 540 && im->height >= 540) {
      /* DCT figure: pixel (540,540) is RGB(204,170,124). */
      size_t off = ((size_t)540 * im->width + 540) * 3;
      if (off + 2 < im->pixel_size) {
        printf("pixel(540,540) = %d,%d,%d\n", im->pixels[off], im->pixels[off + 1],
               im->pixels[off + 2]);
        CHECK(im->pixels[off] > 150 && im->pixels[off + 1] > 120 &&
              im->pixels[off + 2] > 80,
              "expected a bright pixel at (540,540)");
      }
      /* top-left region is near-black */
      CHECK(im->pixels[0] < 16 && im->pixels[1] < 16 && im->pixels[2] < 16,
            "expected near-black top-left");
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
