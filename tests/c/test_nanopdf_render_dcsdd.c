/* SPDX-License-Identifier: Apache-2.0
 * Real-world C11 raster regression: dcsdd.pdf uses embedded raw Type 1 fonts
 * with indirect /Encoding dictionaries and /Differences arrays. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "npdf.h"
#include "npdf-render.h"

static int read_file(const char *path, uint8_t **out, size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
  long n = ftell(f);
  if (n <= 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 0; }
  uint8_t *p = (uint8_t *)malloc((size_t)n);
  if (!p) { fclose(f); return 0; }
  size_t got = fread(p, 1, (size_t)n, f);
  fclose(f);
  if (got != (size_t)n) { free(p); return 0; }
  *out = p; *out_size = got;
  return 1;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "data/dcsdd.pdf";
  uint8_t *pdf = NULL, *rgba = NULL;
  size_t pdf_size = 0, rgba_size = 0;
  uint32_t w = 0, h = 0;
  npdf_document *doc = NULL;
  npdf_value page;
  npdf_value_init(&page);
  int ok = read_file(path, &pdf, &pdf_size) &&
           npdf_document_open(pdf, pdf_size, &doc) &&
           npdf_document_page_count(doc) == 14 &&
           npdf_document_get_page(doc, 0, &page) &&
           npdf_page_render_ex(doc, &page, 0.5, NPDF_PIXEL_FORMAT_RGBA,
                               &rgba, &w, &h, &rgba_size);
  size_t dark = 0;
  if (ok && rgba_size == (size_t)w * h * 4) {
    for (size_t i = 0; i < (size_t)w * h; ++i) {
      if (rgba[i * 4] < 128 && rgba[i * 4 + 1] < 128 &&
          rgba[i * 4 + 2] < 128) dark++;
      if (rgba[i * 4 + 3] != 255) ok = 0;
    }
    /* Destination-driven image sampling avoids the black overlap artifacts
     * produced by the old source-pixel rectangles. The stable page is about
     * 1,390 dark pixels, including its embedded raw Type1 text. */
    if (dark < 1250 || dark > 1600) ok = 0;
  } else {
    ok = 0;
  }
  printf("dcsdd C11 render: %ux%u dark=%zu %s\n", w, h, dark,
         ok ? "OK" : "FAIL");
  free(rgba);
  rgba = NULL;
  npdf_value_destroy(&page);
  npdf_value_init(&page);

  /* Page 8 contains dozens of 1080x1080 print-resolution JPEGs with soft
   * masks. It exercises reduced DCT decoding, independent mask coordinates,
   * and the no-stream-cache memory path. */
  w = h = 0;
  rgba_size = 0;
  size_t image_dark = 0;
  ok = ok && npdf_document_get_page(doc, 7, &page) &&
       npdf_page_render_ex(doc, &page, 0.5, NPDF_PIXEL_FORMAT_RGBA, &rgba, &w,
                           &h, &rgba_size);
  if (ok && w == 306 && h == 396 && rgba_size == (size_t)w * h * 4) {
    for (size_t i = 0; i < (size_t)w * h; ++i) {
      if (rgba[i * 4] < 128 && rgba[i * 4 + 1] < 128 &&
          rgba[i * 4 + 2] < 128) {
        image_dark++;
      }
      if (rgba[i * 4 + 3] != 255) ok = 0;
    }
    if (image_dark < 4500 || image_dark > 5200) ok = 0;
  } else {
    ok = 0;
  }
  printf("dcsdd reduced-image render: %ux%u dark=%zu %s\n", w, h,
         image_dark, ok ? "OK" : "FAIL");
  free(rgba);
  npdf_value_destroy(&page);
  if (doc) npdf_document_close(doc);
  free(pdf);
  return ok ? 0 : 1;
}
