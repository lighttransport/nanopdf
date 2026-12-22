/* SPDX-License-Identifier: Apache-2.0
 * Regression test: render pages of data/dcsdd.pdf with the pure-C11 core.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-render.h"

static _Atomic int failures = 0;
#define CHECK(cond) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); } } while (0)

__unsafe static uint8_t *__bidi_indexable bytes_view(uint8_t *p, size_t n) {
  return NPDF_VIEW(uint8_t *, p, n ? n : 1);
}

static int read_file(const char *path, uint8_t *_Owned _Nullable *out,
                     size_t *sz) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long s = ftell(f);
  rewind(f);
  uint8_t *b = malloc(s ? (size_t)s : 1);
  if (!b) { fclose(f); return 0; }
  size_t got = fread(b, 1, (size_t)s, f);
  fclose(f);
  if (got != (size_t)s) { free(b); return 0; }
  free(_Take(*out));
  *out = b;
  *sz = (size_t)s;
  return 1;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "data/dcsdd.pdf";
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  CHECK(read_file(path, &data, &size));
  if (!data) return 1;
  npdf_document_out _doc_out = {0};
  npdf_document *_Owned doc = NULL;
  int opened = 0;
  opened = npdf_document_open(npdf_bytes_view(data, size), size, &_doc_out);
  CHECK(opened);
  doc = _Take(_doc_out.doc);
  if (!doc) { free(_Take(data)); return 1; }
  CHECK(npdf_document_page_count(doc) == 14);
  int pages[] = {0, 4, 6, 7, 13};
  for (int i = 0; i < 5; i++) {
    npdf_value page;
    npdf_value_init(&page);
    CHECK(npdf_document_get_page(doc, (uint32_t)pages[i], &page));
    uint8_t *__single _Owned _Nullable px = NULL;
    uint32_t w = 0, h = 0;
    size_t psz = 0;
    CHECK(npdf_page_render(doc, &page, 1.0, &px, &w, &h, &psz));
    CHECK(px && w > 0 && h > 0 && psz == (size_t)w * h * 3);
    if (px && w > 0 && h > 0) {
      uint8_t *__bidi_indexable pv = bytes_view(px, psz);
      size_t dark = 0;
      for (size_t i = 0; i < psz; i += 3) {
        if ((pv[i] + pv[i + 1] + pv[i + 2]) / 3 < 128) dark++;
      }
      double frac = (double)dark / ((double)w * h);
      CHECK(frac > 0.001 && frac < 0.5);
    }
    free(_Take(px));
    npdf_value_destroy(&page);
  }
  npdf_document_close(doc);
  free(_Take(data));
  if (failures == 0) {
    printf("dcsdd render regression: OK\n");
  } else {
    printf("dcsdd render regression: %d failure(s)\n", (int)failures);
  }
  return failures == 0 ? 0 : 1;
}
