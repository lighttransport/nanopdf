/* SPDX-License-Identifier: Apache-2.0
 * Embedded TrueType fonts without a Unicode cmap (none, Mac or Symbol only)
 * must draw their own glyphs. Fixture: scripts/gen-sfnt-cmap-fixture.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                                 \
  } while (0)

static int read_file(const char *path, npdf_font_blob *out) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long end = ftell(f);
  rewind(f);
  size_t size = end > 0 ? (size_t)end : 0;
  uint8_t *b = (uint8_t *)malloc(size ? size : 1);
  size_t got = b ? fread(b, 1, size, f) : 0;
  fclose(f);
  if (!b || got != size || !size) {
    free(b);
    return 0;
  }
  free(_Take(out->data));
  out->size = size;
  out->data = b;
  return 1;
}

typedef struct {
  int ok;
  size_t dark;       /* pixels darker than mid-gray */
  uint32_t x0, x1;   /* horizontal extent of the ink, x1 exclusive */
  uint64_t hash;
} page_ink;

static page_ink render(npdf_document *doc, uint32_t page) {
  page_ink ink = {0, 0, 0xffffffffu, 0, 1469598103934665603ull};
  npdf_render_context *ctx = npdf_render_context_create(doc, 8u << 20);
  if (!ctx) return ink;
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  size_t size = 0;
  ink.ok = npdf_render_context_page(ctx, page, 2.0, 0, NPDF_PIXEL_FORMAT_RGB,
                                    &px, &w, &h, &size);
  if (px) {
    const uint8_t *__bidi_indexable v = npdf_bytes_view(px, size);
    for (size_t i = 0; i < size; i += 3) {
      ink.hash = (ink.hash ^ v[i]) * 1099511628211ull;
      if (v[i] >= 128) continue;
      uint32_t x = (uint32_t)(i / 3 % w);
      ink.dark++;
      if (x < ink.x0) ink.x0 = x;
      if (x >= ink.x1) ink.x1 = x + 1;
    }
  }
  free(px);
  npdf_render_context_destroy(ctx);
  return ink;
}

int main(void) {
  npdf_font_blob pdf = {0};
  npdf_document_out opened = {0};
  if (!read_file("tests/fixtures/visual/test_sfnt_cmap.pdf", &pdf) ||
      !pdf.data) {
    fprintf(stderr, "cannot read the fixture\n");
    free(_Take(pdf.data));
    return 1;
  }
  int ok = npdf_document_open(npdf_bytes_view(pdf.data, pdf.size), pdf.size,
                              &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  CHECK(ok && doc);
  if (doc) {
    /* No substitutes: a page can only match with its embedded glyphs. */
    CHECK(npdf_fallback_font_set_dir(doc, ""));
    page_ink want = render(doc, 0);
    CHECK(want.ok && want.dark > 1000);
    CHECK(render(doc, 1).hash == want.hash); /* CID font, no cmap */
    CHECK(render(doc, 2).hash == want.hash); /* (1,0), WinAnsi */
    CHECK(render(doc, 3).hash == want.hash); /* (1,0), symbolic */
    CHECK(render(doc, 4).hash == want.hash); /* (3,0), symbolic */
    npdf_document_close(doc);
  }
  free(_Take(pdf.data));
  if (failures) return 1;
  printf("sfnt cmap: OK\n");
  return 0;
}
