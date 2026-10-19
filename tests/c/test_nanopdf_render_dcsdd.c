/* SPDX-License-Identifier: Apache-2.0
 * Regression test: render pages of data/dcsdd.pdf with the pure-C11 core.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-render.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { failures++; fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); } } while (0)

static int read_file(const char *path, uint8_t **out, size_t *sz) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long s = ftell(f);
  rewind(f);
  uint8_t *b = malloc(s ? (size_t)s : 1);
  if (!b) { fclose(f); return 0; }
  fread(b, 1, (size_t)s, f);
  fclose(f);
  *out = b;
  *sz = (size_t)s;
  return 1;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "data/dcsdd.pdf";
  uint8_t *data = NULL;
  size_t size = 0;
  CHECK(read_file(path, &data, &size));
  if (!data) return 1;
  npdf_document *doc = NULL;
  CHECK(npdf_document_open(data, size, &doc));
  CHECK(npdf_document_page_count(doc) == 14);
  int pages[] = {0, 4, 6, 7, 13};
  for (int i = 0; i < 5; i++) {
    npdf_value page;
    npdf_value_init(&page);
    CHECK(npdf_document_get_page(doc, (uint32_t)pages[i], &page));
    uint8_t *px = NULL;
    uint32_t w = 0, h = 0;
    size_t psz = 0;
    CHECK(npdf_page_render(doc, &page, 1.0, &px, &w, &h, &psz));
    CHECK(px && w > 0 && h > 0 && psz == (size_t)w * h * 3);
    if (px && w > 0 && h > 0) {
      size_t dark = 0;
      for (size_t i = 0; i < psz; i += 3) {
        if ((px[i] + px[i + 1] + px[i + 2]) / 3 < 128) dark++;
      }
      double frac = (double)dark / ((double)w * h);
      CHECK(frac > 0.001 && frac < 0.5);
    }
    free(px);
    npdf_value_destroy(&page);
  }
  npdf_document_close(doc);
  free(data);
  printf(failures == 0 ? "dcsdd render regression: OK\n" : "dcsdd render regression: %d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}
