/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_writer.c — PDF writer round-trip test.
 *
 * Writes a one-page PDF with the pure-C11 writer, re-opens it with the
 * reader, renders it, and verifies the geometry + metadata survived.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-render.h"
#include "npdf-writer.h"

static _Atomic int failures = 0;
#define CHECK(cond, ...)                                            \
  do {                                                              \
    if (!(cond)) {                                                  \
      failures++;                                                   \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                               \
  } while (0)

__unsafe static uint8_t *__bidi_indexable bytes_view(uint8_t *p, size_t n) {
  return NPDF_VIEW(uint8_t *, p, n ? n : 1);
}

int main(void) {
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  CHECK(w != NULL);
  if (!w) return 1;
  npdf_writer_set_title(w, "Writer Test");
  npdf_writer_set_author(w, "npdf");

  /* content: a red rectangle and a black rectangle */
  static const uint8_t content[] =
      "0.8 0.1 0.1 rg 50 50 200 100 re f\n"
      "0 0 0 rg 300 300 150 150 re f\n";
  CHECK(npdf_writer_add_page(w, 500, 500, content, sizeof(content) - 1));

  uint8_t *__single _Owned _Nullable pdf = NULL;
  size_t pdf_size = 0;
  CHECK(npdf_writer_write(w, &pdf, &pdf_size));
  printf("wrote %zu-byte PDF\n", pdf_size);
  if (!pdf) { npdf_writer_destroy(w); return 1; }

  /* round-trip through the reader */
  npdf_document_out _doc_out = {0};
  npdf_document *_Owned doc = NULL;
  int opened = 0;
  opened = npdf_document_open(npdf_bytes_view(pdf, pdf_size), pdf_size, &_doc_out);
  CHECK(opened);
  doc = _Take(_doc_out.doc);
  if (doc) {
    CHECK(npdf_document_page_count(doc) == 1);
    CHECK(npdf_document_size(doc) == 6);

    npdf_value info;
    npdf_value_init(&info);
    if (npdf_document_get_info(doc, &info)) {
      const npdf_value *t = npdf_value_dict_get_const(&info, "Title");
      CHECK(t != NULL && t->kind == NPDF_VALUE_STRING);
      if (t && t->kind == NPDF_VALUE_STRING) {
        const uint8_t *tdata = npdf_value_string_data(t);
        if (tdata) {
          printf("info title: ");
          size_t tsize = npdf_value_string_size(t);
          fwrite(npdf_bytes_view(tdata, tsize), 1, tsize, stdout);
          printf("\n");
          CHECK(npdf_value_string_size(t) == 11);
          CHECK(tsize == 11 &&
                npdf_memcmp_bytes(npdf_bytes_view(tdata, tsize), "Writer Test", 11) == 0);
        }
      }
    }
    npdf_value_destroy(&info);

    /* render and verify geometry */
    npdf_value page;
    npdf_value_init(&page);
    CHECK(npdf_document_get_page(doc, 0, &page));
    uint8_t *__single _Owned _Nullable px = NULL;
    uint32_t wpx = 0, hpx = 0;
    size_t px_size = 0;
    CHECK(npdf_page_render(doc, &page, 1.0, &px, &wpx, &hpx, &px_size));
    if (px) {
      uint8_t *__bidi_indexable pv = bytes_view(px, px_size);
      printf("rendered %ux%u\n", wpx, hpx);
      /* red rect at device x[50,250], y[350,450] */
      size_t o_red = ((size_t)400 * wpx + 100) * 3;
      /* black rect at device x[300,450], y[50,200] */
      size_t o_black = ((size_t)100 * wpx + 350) * 3;
      size_t o_white = ((size_t)250 * wpx + 250) * 3;
      printf("red=%d,%d,%d black=%d,%d,%d white=%d,%d,%d\n", pv[o_red],
             pv[o_red + 1], pv[o_red + 2], pv[o_black], pv[o_black + 1],
             pv[o_black + 2], pv[o_white], pv[o_white + 1], pv[o_white + 2]);
      CHECK(pv[o_red] > 150 && pv[o_red + 1] < 60 && pv[o_red + 2] < 60,
            "red rect should be red");
      CHECK(pv[o_black] < 32 && pv[o_black + 1] < 32 && pv[o_black + 2] < 32,
            "black rect should be black");
      CHECK(pv[o_white] > 200, "background should be white");
      free(_Take(px));
    }
    npdf_value_destroy(&page);
    npdf_document_close(doc);
  }
  free(_Take(pdf));
  npdf_writer_destroy(w);

  /* Incremental update: build a 1-page PDF, then load it and append a second
   * page via write_incremental. The result must reopen with 2 pages and both
   * must render (blue square on page 0, red square on page 1). */
  {
    npdf_writer *_Owned _Nullable w1 = npdf_writer_create();
    CHECK(w1 != NULL);
    if (w1) {
      static const uint8_t c1[] = "0 0 1 rg 0 0 100 100 re f\n";
      npdf_writer_add_page(w1, 200, 200, c1, sizeof(c1) - 1);
      uint8_t *__single _Owned _Nullable base = NULL;
      size_t base_size = 0;
      CHECK(npdf_writer_write(w1, &base, &base_size));
      if (base) {
        npdf_writer *_Owned _Nullable w2 = npdf_writer_create();
        CHECK(w2 != NULL);
        if (w2) {
          CHECK(npdf_writer_load_existing(
              w2, npdf_bytes_view(base, base_size), base_size));
          static const uint8_t c2[] = "1 0 0 rg 50 50 100 100 re f\n";
          CHECK(npdf_writer_add_page(w2, 200, 200, c2, sizeof(c2) - 1));
          uint8_t *__single _Owned _Nullable upd = NULL;
          size_t upd_size = 0;
          CHECK(npdf_writer_write_incremental(w2, &upd, &upd_size));
          if (upd) {
            CHECK(upd_size > base_size, "incremental appends bytes");
            npdf_document_out _doc_out = {0};
            npdf_document *_Owned doc = NULL;
            int opened2 = 0;
            opened2 = npdf_document_open(npdf_bytes_view(upd, upd_size), upd_size, &_doc_out);
            CHECK(opened2);
            doc = _Take(_doc_out.doc);
            if (doc) {
              CHECK(npdf_document_page_count(doc) == 2, "2 pages after update");
              for (uint32_t i = 0; i < npdf_document_page_count(doc); ++i) {
                npdf_value page;
                npdf_value_init(&page);
                CHECK(npdf_document_get_page(doc, i, &page));
                uint8_t *__single _Owned _Nullable px = NULL;
                uint32_t wpx = 0, hpx = 0;
                size_t px_size = 0;
                CHECK(npdf_page_render(doc, &page, 1.0, &px, &wpx, &hpx,
                                       &px_size));
                if (px) {
                  uint8_t *__bidi_indexable pv = bytes_view(px, px_size);
                  /* Sample strictly inside both rectangles. (100,100) lies on
                   * page 0's upper-right edge, whose coverage is intentionally
                   * excluded by half-open scanline fill rules.) */
                  size_t o = ((size_t)125 * wpx + 75) * 3;
                  if (i == 0) {
                    CHECK(pv[o] < 32 && pv[o + 1] < 32 && pv[o + 2] > 200,
                          "page 0 is blue");
                  } else {
                    CHECK(pv[o] > 200 && pv[o + 1] < 32 && pv[o + 2] < 32,
                          "page 1 is red");
                  }
                  free(_Take(px));
                }
                npdf_value_destroy(&page);
              }
              npdf_document_close(doc);
            }
            free(_Take(upd));
          }
          npdf_writer_destroy(w2);
        }
        free(_Take(base));
      }
      npdf_writer_destroy(w1);
    }
  }

  if (failures == 0) {
    printf("writer round-trip: OK\n");
  } else {
    printf("writer round-trip: %d failure(s)\n", (int)failures);
  }
  return failures == 0 ? 0 : 1;
}
