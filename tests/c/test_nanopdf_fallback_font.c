/* SPDX-License-Identifier: Apache-2.0
 * Text whose font is not embedded is drawn with a substitute face. Fixture:
 * scripts/gen-fallback-font-fixture.py. Runs from the source root (fonts/).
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
  if (!read_file("tests/fixtures/visual/test_fallback_fonts.pdf", &pdf) ||
      !pdf.data) {
    fprintf(stderr, "cannot read the fixture\n");
    free(_Take(pdf.data));
    return 1;
  }
  int ok = npdf_document_open(npdf_bytes_view(pdf.data, pdf.size), pdf.size,
                              &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  CHECK(ok && doc);
  if (!doc) {
    free(_Take(pdf.data));
    return 1;
  }

  /* Without fonts nothing is drawn, and nothing fails. */
  CHECK(npdf_fallback_font_set_dir(doc, ""));
  page_ink none = render(doc, 0);
  CHECK(none.ok && none.dark == 0);
  /* What was missing is reported, once, unless the text is invisible. */
  CHECK(npdf_fallback_font_take_missing(doc) == 0xfff);
  CHECK(npdf_fallback_font_take_missing(doc) == 0);
  CHECK(render(doc, 1).ok && npdf_fallback_font_take_missing(doc) == 0);
  CHECK(render(doc, 7).ok &&
        npdf_fallback_font_take_missing(doc) == 1u << NPDF_FACE_CJK_SANS);

  CHECK(npdf_fallback_font_set_dir(doc, "fonts"));
  page_ink std14 = render(doc, 0);
  CHECK(std14.ok && std14.dark > 4000);
  page_ink hidden = render(doc, 1);
  CHECK(hidden.ok && hidden.dark == 0); /* Tr 3 */
  page_ink seen = render(doc, 2);
  CHECK(seen.dark > 500); /* Q restores Tr */
  CHECK(render(doc, 3).dark > 1500); /* Symbol, ZapfDingbats */
  page_ink mac = render(doc, 4), win = render(doc, 5);
  CHECK(mac.dark > 500 && mac.hash == win.hash);
  /* Four glyphs of 0.42 em at 40 pt, drawn at 2x from x = 10. */
  page_ink narrow = render(doc, 6);
  CHECK(narrow.dark > 500 && narrow.x1 <= 20 + 4 * 34 + 2);
  /* Three full-width characters. */
  page_ink cjk = render(doc, 7);
  CHECK(cjk.dark > 2000 && cjk.x1 > 20 + 200 && cjk.x1 <= 20 + 242);

  CHECK(npdf_fallback_font_take_missing(doc) == 0);

  /* A font from memory wins over the directory. */
  npdf_font_blob mono = {0};
  CHECK(read_file("fonts/cousine/Cousine-Regular.ttf", &mono));
  if (mono.data) {
    CHECK(npdf_fallback_font_set(doc, NPDF_FACE_SANS,
                                 npdf_bytes_view(mono.data, mono.size),
                                 mono.size));
    CHECK(render(doc, 2).hash != seen.hash);
    CHECK(npdf_fallback_font_set(doc, NPDF_FACE_SANS, NULL, 0));
    CHECK(render(doc, 2).hash == seen.hash);
  }
  static const uint8_t junk[] = "<!DOCTYPE html>";
  CHECK(!npdf_fallback_font_set(doc, NPDF_FACE_SANS, junk, sizeof(junk)));
  CHECK(!npdf_fallback_font_set(doc, NPDF_FACE_COUNT, NULL, 0));

  CHECK(npdf_fallback_font_match("ABCDEF+Arial,BoldItalic", 32, 400, 0) ==
        NPDF_FACE_SANS + 3);
  CHECK(npdf_fallback_font_match("TimesNewRomanPSMT", 34, 400, 0) ==
        NPDF_FACE_SERIF);
  CHECK(npdf_fallback_font_match("Unknown", 1 | 64, 700, 0) ==
        NPDF_FACE_MONO + 3);
  CHECK(npdf_fallback_font_match("Ryumin-Light", 2, 400, 1) ==
        NPDF_FACE_CJK_SERIF);

  free(_Take(mono.data));
  npdf_document_close(doc);
  free(_Take(pdf.data));
  if (failures) return 1;
  printf("fallback font: OK\n");
  return 0;
}
