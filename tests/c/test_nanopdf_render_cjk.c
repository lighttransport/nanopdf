/* SPDX-License-Identifier: Apache-2.0
 * CJK Type0/CIDFontType2 raster regression using the Excel invoice corpus. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
  *out = p;
  *out_size = got;
  return 1;
}

static size_t dark_in_rect(const uint8_t *rgba, uint32_t width,
                           uint32_t height, uint32_t x0, uint32_t y0,
                           uint32_t x1, uint32_t y1) {
  if (x1 > width) x1 = width;
  if (y1 > height) y1 = height;
  size_t dark = 0;
  for (uint32_t y = y0; y < y1; ++y) {
    for (uint32_t x = x0; x < x1; ++x) {
      const uint8_t *p = rgba + ((size_t)y * width + x) * 4;
      if ((unsigned)p[0] + p[1] + p[2] < 650u) dark++;
    }
  }
  return dark;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] :
      "data/7392(ライトトランスポートエンタテインメント様).pdf";
  uint8_t *pdf = NULL, *rgba = NULL;
  size_t pdf_size = 0, rgba_size = 0, text_size = 0;
  uint32_t width = 0, height = 0;
  char *text = NULL;
  npdf_document *doc = NULL;
  npdf_value page;
  npdf_value_init(&page);
  int ok = read_file(path, &pdf, &pdf_size) &&
           npdf_document_open(pdf, pdf_size, &doc) &&
           npdf_document_page_count(doc) == 2 &&
           npdf_document_extract_page_text(doc, 0, &text, &text_size) &&
           text && strstr(text, "ライトトランスポート") != NULL &&
           npdf_document_get_page(doc, 0, &page) &&
           npdf_page_render_ex(doc, &page, 0.5, NPDF_PIXEL_FORMAT_RGBA,
                               &rgba, &width, &height, &rgba_size);
  size_t title_dark = 0, footer_dark = 0;
  if (ok && width == 298 && height == 421 &&
      rgba_size == (size_t)width * height * 4) {
    /* These areas contain only Type0/CID text. They were blank when the
     * rasterizer incorrectly treated each byte as a Latin character. */
    title_dark = dark_in_rect(rgba, width, height, 120, 15, 200, 35);
    footer_dark = dark_in_rect(rgba, width, height, 35, 145, 285, 180);
    if (title_dark < 10 || footer_dark < 200) ok = 0;
    for (size_t i = 3; i < rgba_size; i += 4)
      if (rgba[i] != 255) ok = 0;
  } else {
    ok = 0;
  }
  printf("CJK CID render: %ux%u title=%zu footer=%zu %s\n",
         width, height, title_dark, footer_dark, ok ? "OK" : "FAIL");
  free(text);
  free(rgba);
  npdf_value_destroy(&page);
  if (doc) npdf_document_close(doc);
  free(pdf);
  return ok ? 0 : 1;
}
