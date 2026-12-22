/* SPDX-License-Identifier: Apache-2.0
 * fuzz_sfnt.c — libFuzzer harness for the checks in front of stb_truetype:
 * an embedded TrueType or CFF font, as given and with a synthesized cmap, is loaded
 * and its first glyphs are drawn the way the renderer does it. The writer then
 * embeds a subset, which must load again.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-font-subset.h"
#include "npdf-sfnt.h"
#include "npdf-writer.h"
#include "../src/third_party/stb_truetype.h"

#define SCALE 0.02f

__unsafe static void draw_glyphs(uint8_t *__counted_by(size) data, size_t size) {
  stbtt_fontinfo font;
  if (!npdf_sfnt_prepare(data, size) ||
      !stbtt_InitFont(&font,
                      __unsafe_forge_null_terminated(const unsigned char *, data),
                      0))
    return;
  for (int glyph = 0; glyph < font.numGlyphs && glyph < 40; ++glyph) {
    int advance, bearing, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetGlyphHMetrics(&font, glyph, &advance, &bearing);
    if (!npdf_sfnt_glyph_ok(data, size, glyph)) continue;
    stbtt_GetGlyphBitmapBox(&font, glyph, SCALE, SCALE, &x0, &y0, &x1, &y1);
    int w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0 || w >= 4096 || h >= 4096 || w * h > 65536) continue;
    unsigned char *pixels = (unsigned char *)malloc((size_t)w * (size_t)h);
    if (!pixels) return;
    stbtt_MakeGlyphBitmap(&font, pixels, w, h, w, SCALE, SCALE, glyph);
    free(pixels);
  }
  for (uint32_t code = 0; code < 256; ++code) {
    npdf_sfnt_glyph_index(data, size, code);
    npdf_sfnt_glyph_index(data, size, NPDF_SFNT_RAW_CODE_BASE + code);
  }
}

/* A subset of the first glyphs, with and without a cmap. */
static void cut(uint8_t *__counted_by(size) data, size_t size) {
  npdf_font_metrics metrics;
  if (!npdf_sfnt_prepare(data, size) ||
      !npdf_font_read_metrics(data, size, &metrics))
    return;
  uint16_t glyphs[40], chars[40];
  size_t count = 0;
  for (uint16_t glyph = 0; glyph < 40; ++glyph) {
    if (!npdf_font_can_subset(data, size, glyph)) continue;
    glyphs[count] = glyph;
    chars[count] = (uint16_t)(glyph * 7);
    ++count;
  }
  npdf_sfnt_blob subset = {0};
  int ok = npdf_font_subset(data, size, glyphs, chars, count, &subset);
  if (ok && subset.data && !metrics.is_cff) draw_glyphs(subset.data, subset.size);
  free(_Take(subset.data));
}

static void embed(const uint8_t *__counted_by(size) data, size_t size) {
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (!w) return;
  int fonts = npdf_writer_add_unicode_font(w, "A", data, size);
  if (fonts) {
    free(npdf_writer_font_text(w, fonts, "Az\xc3\xa9\xe6\x97\xa5 fi", NULL));
    npdf_writer_add_font(w, "B", data, size);
    static const uint8_t content[1] = {' '};
    npdf_writer_add_page(w, 10, 10, content, 1);
    uint8_t *__single _Owned _Nullable pdf = NULL;
    size_t pdf_size = 0;
    npdf_writer_write(w, &pdf, &pdf_size);
    free(pdf);
  }
  npdf_writer_destroy(w);
}

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  if (size == 0) return 0;
  npdf_sfnt_blob fixed = {0};
  if (npdf_sfnt_add_cmap(data, size, &fixed) && fixed.data)
    draw_glyphs(fixed.data, fixed.size);
  free(_Take(fixed.data));
  uint8_t *copy = (uint8_t *)malloc(size);
  if (!copy) return 0;
  npdf_memcpy_bytes(copy, data, size);
  draw_glyphs(copy, size);
  cut(copy, size);
  free(copy);
  embed(data, size);
  return 0;
}
