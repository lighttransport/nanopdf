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

static int failures = 0;
#define CHECK(cond, ...)                                            \
  do {                                                              \
    if (!(cond)) {                                                  \
      failures++;                                                   \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                               \
  } while (0)

int main(void) {
  npdf_writer *w = npdf_writer_create();
  CHECK(w != NULL);
  if (!w) return 1;
  npdf_writer_set_title(w, "Writer Test");
  npdf_writer_set_author(w, "npdf");

  /* content: a red rectangle and a black rectangle */
  const char *content =
      "0.8 0.1 0.1 rg 50 50 200 100 re f\n"
      "0 0 0 rg 300 300 150 150 re f\n";
  CHECK(npdf_writer_add_page(w, 500, 500, (const uint8_t *)content,
                             strlen(content)));

  uint8_t *pdf = NULL;
  size_t pdf_size = 0;
  CHECK(npdf_writer_write(w, &pdf, &pdf_size));
  printf("wrote %zu-byte PDF\n", pdf_size);
  if (!pdf) { npdf_writer_destroy(w); return 1; }

  /* round-trip through the reader */
  npdf_document *doc = NULL;
  CHECK(npdf_document_open(pdf, pdf_size, &doc));
  if (doc) {
    CHECK(npdf_document_page_count(doc) == 1);
    CHECK(npdf_document_size(doc) == 6);

    npdf_value info;
    npdf_value_init(&info);
    if (npdf_document_get_info(doc, &info)) {
      const npdf_value *t = npdf_value_dict_get_const(&info, "Title");
      CHECK(t != NULL && t->kind == NPDF_VALUE_STRING);
      if (t && t->kind == NPDF_VALUE_STRING) {
        printf("info title: %.*s\n", (int)npdf_value_string_size(t),
               (const char *)npdf_value_string_data(t));
        CHECK(npdf_value_string_size(t) == 11 &&
              memcmp(npdf_value_string_data(t), "Writer Test", 11) == 0);
      }
      npdf_value_destroy(&info);
    }

    /* render and verify geometry */
    npdf_value page;
    npdf_value_init(&page);
    CHECK(npdf_document_get_page(doc, 0, &page));
    uint8_t *px = NULL;
    uint32_t wpx = 0, hpx = 0;
    size_t px_size = 0;
    CHECK(npdf_page_render(doc, &page, 1.0, &px, &wpx, &hpx, &px_size));
    if (px) {
      printf("rendered %ux%u\n", wpx, hpx);
      /* red rect at device x[50,250], y[350,450] */
      size_t o_red = ((size_t)400 * wpx + 100) * 3;
      /* black rect at device x[300,450], y[50,200] */
      size_t o_black = ((size_t)100 * wpx + 350) * 3;
      size_t o_white = ((size_t)250 * wpx + 250) * 3;
      printf("red=%d,%d,%d black=%d,%d,%d white=%d,%d,%d\n", px[o_red],
             px[o_red + 1], px[o_red + 2], px[o_black], px[o_black + 1],
             px[o_black + 2], px[o_white], px[o_white + 1], px[o_white + 2]);
      CHECK(px[o_red] > 150 && px[o_red + 1] < 60 && px[o_red + 2] < 60,
            "red rect should be red");
      CHECK(px[o_black] < 32 && px[o_black + 1] < 32 && px[o_black + 2] < 32,
            "black rect should be black");
      CHECK(px[o_white] > 200, "background should be white");
      free(px);
    }
    npdf_value_destroy(&page);
    npdf_document_close(doc);
  }
  free(pdf);
  npdf_writer_destroy(w);

  printf(failures == 0 ? "writer round-trip: OK\n"
                       : "writer round-trip: %d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}
