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

#include "npdf-render.h"
#include "npdf-writer.h"
#include "npdf.h"

static _Atomic int failures = 0;
#define CHECK(cond, ...)                                              \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                                 \
  } while (0)

__unsafe static uint8_t *__bidi_indexable bytes_view(uint8_t *p, size_t n) {
  return NPDF_VIEW(uint8_t *, p, n ? n : 1);
}

__unsafe static int bytes_equal_at(const uint8_t *_Unchecked a, size_t a_off,
                                   const uint8_t *_Unchecked b, size_t b_off,
                                   size_t n) {
  uint8_t *__bidi_indexable av =
      NPDF_VIEW(uint8_t *, a, a_off + n);
  uint8_t *__bidi_indexable bv =
      NPDF_VIEW(uint8_t *, b, b_off + n);
  return npdf_memcmp_bytes(&av[a_off], &bv[b_off], n) == 0;
}

static int read_file(const char* path, uint8_t* _Owned _Nullable * out,
                     size_t* out_size) {
  FILE* f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  uint8_t* b = (uint8_t*)malloc(sz ? (size_t)sz : 1);
  if (!b) {
    fclose(f);
    return 0;
  }
  if (fread(b, 1, (size_t)sz, f) != (size_t)sz) {
    free(b);
    fclose(f);
    return 0;
  }
  fclose(f);
  free(_Take(*out));
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

int main(int argc, char** argv) {
  const char* font_path = argc > 1 ? argv[1] : "fonts/tinos/Tinos-Regular.ttf";
  uint8_t* __single _Owned _Nullable font = NULL;
  size_t font_size = 0;
  if (!read_file(font_path, &font, &font_size)) {
    fprintf(stderr, "cannot open font %s\n", font_path);
    free(_Take(font));
    return 1;
  }
  if (!font) {
    free(_Take(font));
    return 1;
  }

  npdf_writer* _Owned _Nullable w = npdf_writer_create();
  CHECK(w != NULL);
  if (!w) {
    free(_Take(font));
    return 1;
  }
  int font_ok = 0;
  {
    font_ok = npdf_writer_add_font(w, "Tinos",
                                   npdf_bytes_view(font, font_size), font_size);
  }
  CHECK(font_ok == 1);

  static const uint8_t content[] =
      "0 0 0 rg BT /F1 24 Tf 50 400 Td (Hello PDF) Tj ET\n"
      "0.6 0 0.4 rg BT /F1 16 Tf 50 360 Td (text rendering) Tj ET\n";
  CHECK(npdf_writer_add_page(w, 500, 500, content, sizeof(content) - 1));

  uint8_t* __single _Owned _Nullable pdf = NULL;
  size_t pdf_size = 0;
  CHECK(npdf_writer_write(w, &pdf, &pdf_size));
  printf("wrote %zu-byte PDF\n", pdf_size);
  if (!pdf) {
    npdf_writer_destroy(w);
    free(_Take(font));
    return 1;
  }

  npdf_document_out _doc_out = {0};
  npdf_document *_Owned doc = NULL;
  int opened = 0;
  opened = npdf_document_open(npdf_bytes_view(pdf, pdf_size), pdf_size, &_doc_out);
  CHECK(opened);
  doc = _Take(_doc_out.doc);
  if (doc) {
    CHECK(npdf_document_page_count(doc) == 1);
    npdf_value page;
    npdf_value_init(&page);
    CHECK(npdf_document_get_page(doc, 0, &page));
    uint8_t* __single _Owned _Nullable px = NULL;
    uint32_t wpx = 0, hpx = 0;
    size_t px_size = 0;
    CHECK(npdf_page_render(doc, &page, 1.0, &px, &wpx, &hpx, &px_size));
    if (px) {
      uint8_t *__bidi_indexable pv = bytes_view(px, px_size);
      /* text is drawn at user (50,400) baseline; device y = 500-400 = 100.
       * Glyph ink sits above the baseline, so scan rows 70..105. */
      size_t dark = 0;
      for (int y = 70; y < 105 && y < (int)hpx; ++y) {
        for (uint32_t x = 0; x < wpx; ++x) {
          size_t off = ((size_t)y * wpx + x) * 3;
          if (pv[off] < 128 && pv[off + 1] < 128 && pv[off + 2] < 128) {
            dark++;
          }
        }
      }
      printf("dark text pixels in band: %zu\n", dark);
      CHECK(dark > 50, "expected text glyphs to render");
      /* also verify a purple pixel exists (the colored line at baseline 360,
       * device y = 500-360 = 140, ink above -> rows 110..150) */
      int purple = 0;
      for (int y = 110; y < 150 && y < (int)hpx; ++y) {
        for (uint32_t x = 0; x < wpx; ++x) {
          size_t off = ((size_t)y * wpx + x) * 3;
          if (pv[off] > 80 && pv[off + 1] < 50 && pv[off + 2] > 50) {
            purple++;
          }
        }
      }
      printf("purple text pixels: %d\n", purple);
      CHECK(purple > 20, "expected the colored text line to render");
      npdf_render_context* _Owned _Nullable context =
          npdf_render_context_create(doc, 1024 * 1024);
      CHECK(context != NULL);
      if (context) {
        for (int pass = 0; pass < 2; pass++) {
          uint8_t* __single _Owned _Nullable cached = NULL;
          uint32_t cw = 0, ch = 0;
          size_t cn = 0;
          CHECK(npdf_render_context_page(
              context, 0, 1, 0, NPDF_PIXEL_FORMAT_RGB, &cached, &cw, &ch, &cn));
          CHECK(cw == wpx && ch == hpx && cn == px_size);
          if (!cached) {
            CHECK(0 && "expected cached render pixels");
          } else {
            CHECK(cn == px_size);
            if (cn == px_size) CHECK(bytes_equal_at(cached, 0, px, 0, cn));
          }
          free(_Take(cached));
          CHECK(npdf_render_context_cache_bytes(context) <= 1024 * 1024);
        }
        uint8_t* __single _Owned _Nullable small = NULL;
        uint32_t sw = 0, sh = 0;
        size_t sn = 0;
        CHECK(npdf_render_context_page(
            context, 0, 1, 128, NPDF_PIXEL_FORMAT_RGB, &small, &sw, &sh, &sn));
        CHECK(sw == 128 && sh == 128);
        free(_Take(small));
        const double crop[4] = {25, 50, 200, 120};
        uint8_t* __single _Owned _Nullable region = NULL;
        uint32_t rw = 0, rh = 0;
        size_t rn = 0;
        CHECK(npdf_render_context_region(context, 0, crop, 1, 0,
                                         NPDF_PIXEL_FORMAT_RGB, &region, &rw,
                                         &rh, &rn));
        CHECK(rw == 200 && rh == 120);
        if (!region) {
          CHECK(0 && "expected region pixels");
        } else if (rw == 200 && rh == 120) {
          for (uint32_t row = 0; row < rh; row++) {
            CHECK(bytes_equal_at(region, (size_t)row * rw * 3, px,
                                 ((size_t)(row + 50) * wpx + 25) * 3,
                                 (size_t)rw * 3));
          }
        }
        free(_Take(region));
        npdf_render_context_destroy(context);
      }
      free(_Take(px));
    }
    npdf_value_destroy(&page);
    npdf_document_close(doc);
  }
  free(_Take(pdf));
  npdf_writer_destroy(w);
  free(_Take(font));

  if (failures == 0) {
    printf("text render: OK\n");
  } else {
    printf("text render: %d failure(s)\n", (int)failures);
  }
  return failures == 0 ? 0 : 1;
}
