/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_text_render.c — text glyph rendering round-trip test.
 *
 * Writes a page with an embedded TrueType font and a text content stream via
 * npdf-writer, re-opens it, renders it, and verifies the text glyphs appear
 * in the framebuffer.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-render.h"
#include "npdf-writer.h"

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
  if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { free(b); fclose(f); return 0; }
  fclose(f);
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

int main(int argc, char **argv) {
  const char *font_path = argc > 1 ? argv[1] : "fonts/tinos/Tinos-Regular.ttf";
  uint8_t *font = NULL;
  size_t font_size = 0;
  if (!read_file(font_path, &font, &font_size)) {
    fprintf(stderr, "cannot open font %s\n", font_path);
    return 1;
  }

  npdf_writer *w = npdf_writer_create();
  CHECK(npdf_writer_add_font(w, "Tinos", font, font_size) == 1);

  const char *content =
      "0 0 0 rg BT /F1 24 Tf 50 400 Td (Hello PDF) Tj ET\n"
      "0.6 0 0.4 rg BT /F1 16 Tf 50 360 Td (text rendering) Tj ET\n";
  CHECK(npdf_writer_add_page(w, 500, 500, (const uint8_t *)content,
                             strlen(content)));

  uint8_t *pdf = NULL;
  size_t pdf_size = 0;
  CHECK(npdf_writer_write(w, &pdf, &pdf_size));
  printf("wrote %zu-byte PDF\n", pdf_size);

  npdf_document *doc = NULL;
  CHECK(npdf_document_open(pdf, pdf_size, &doc));
  if (doc) {
    CHECK(npdf_document_page_count(doc) == 1);
    npdf_value page;
    npdf_value_init(&page);
    CHECK(npdf_document_get_page(doc, 0, &page));
    uint8_t *px = NULL;
    uint32_t wpx = 0, hpx = 0;
    size_t px_size = 0;
    CHECK(npdf_page_render(doc, &page, 1.0, &px, &wpx, &hpx, &px_size));
    if (px) {
      /* text is drawn at user (50,400) baseline; device y = 500-400 = 100.
       * Glyph ink sits above the baseline, so scan rows 70..105. */
      size_t dark = 0;
      for (int y = 70; y < 105 && y < (int)hpx; ++y) {
        for (uint32_t x = 0; x < wpx; ++x) {
          size_t off = ((size_t)y * wpx + x) * 3;
          if (px[off] < 128 && px[off + 1] < 128 && px[off + 2] < 128) {
            dark++;
          }
        }
      }
      printf("dark text pixels in band: %zu\n", dark);
      CHECK(dark > 50, "expected text glyphs to render");
      /* also verify a purple pixel exists (the colored line at baseline 360,
       * device y = 500-360 = 140, ink above → rows 110..150) */
      int purple = 0;
      for (int y = 110; y < 150 && y < (int)hpx; ++y) {
        for (uint32_t x = 0; x < wpx; ++x) {
          size_t off = ((size_t)y * wpx + x) * 3;
          if (px[off] > 80 && px[off + 1] < 50 && px[off + 2] > 50) {
            purple++;
          }
        }
      }
      printf("purple text pixels: %d\n", purple);
      CHECK(purple > 20, "expected the colored text line to render");
      free(px);
    }
    npdf_value_destroy(&page);
    npdf_document_close(doc);
  }
  free(pdf);
  npdf_writer_destroy(w);
  free(font);

  printf(failures == 0 ? "text render: OK\n" : "text render: %d failure(s)\n",
         failures);
  return failures == 0 ? 0 : 1;
}
