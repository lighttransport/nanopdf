/* SPDX-License-Identifier: Apache-2.0
 * fuzz_sfnt.c — libFuzzer harness for the checks in front of stb_truetype:
 * an embedded TrueType font, as given and with a synthesized cmap, is loaded
 * and its first glyphs are drawn the way the renderer does it.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-sfnt.h"
#include "../src/third_party/stb_truetype.h"

#define SCALE 0.02f

__unsafe static void draw_glyphs(uint8_t *__counted_by(size) data, size_t size) {
  stbtt_fontinfo font;
  if (!npdf_sfnt_prepare(data, size) ||
      !stbtt_InitFont(&font,
                      __unsafe_forge_null_terminated(const unsigned char *, data),
                      0) ||
      !font.glyf)
    return; /* CFF outlines are not covered by the checks */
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
  free(copy);
  return 0;
}
