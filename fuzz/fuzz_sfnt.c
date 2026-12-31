/* SPDX-License-Identifier: Apache-2.0
 * fuzz_sfnt.c — libFuzzer harness for the checks in front of stb_truetype:
 * an embedded TrueType or CFF font, as given and with a synthesized cmap, is loaded
 * and its first glyphs are drawn the way the renderer does it. The writer then
 * embeds a subset, which must load again. Fonts with glyph names, CFF and
 * Type 1, are cut down to a few names; what follows "eexec" is then taken as
 * plain text and encrypted first, so that changes to it stay local.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-font-subset.h"
#include "npdf-sfnt.h"
#include "npdf-type1.h"
#include "npdf-writer.h"
#include "../third_party/npdf/stb_truetype.h"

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

__unsafe static void load_type1(const uint8_t *__counted_by(size) data, size_t size) {
  npdf_type1 *font = npdf_type1_load(data, size);
  npdf_t1_outline outline;
  if (!font) return;
  if (npdf_type1_glyph_outline_for_code(font, 65, &outline) == 0) npdf_t1_outline_free(&outline);
  npdf_type1_destroy(font);
}

/* Cut down to what one code shows, by the font's encoding or by name. */
static void trim(const uint8_t *__counted_by(size) data, size_t size) {
  npdf_simple_text *text = (npdf_simple_text *)calloc(1, sizeof(npdf_simple_text));
  uint8_t map[512];
  if (!text) return;
  text->shown[65] = 1;
  for (int named = 0; named < 2; ++named) {
    npdf_sfnt_blob out = {0}, list = {0};
    size_t lengths[3];
    if (named) npdf_glyph_name_set(&text->names[65], "Aacute");
    if (npdf_font_trim_names(data, size, text, 1, &out, &list, lengths) && out.data) {
      if (lengths[0]) {
        load_type1(out.data, out.size);
      } else {
        npdf_font_map_codes(out.data, out.size, text->names, 1, map);
      }
    }
    free(_Take(out.data));
    free(_Take(list.data));
  }
  npdf_font_map_codes(data, size, text->names, 0, map);
  free(text);
}

static void encrypt_eexec(uint8_t *__counted_by(size) data, size_t size) {
  static const uint8_t word[6] = {'e', 'e', 'x', 'e', 'c', '\n'};
  size_t at = 0;
  while (at + 6 <= size && npdf_memcmp_bytes(data + at, word, 6) != 0) ++at;
  uint32_t key = 55665;
  for (size_t i = at + 6; i < size; ++i) {
    data[i] = (uint8_t)(data[i] ^ (key >> 8));
    key = ((data[i] + key) * 52845u + 22719u) & 0xffff;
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
  cut(copy, size);
  trim(data, size);
  npdf_memcpy_bytes(copy, data, size);
  encrypt_eexec(copy, size);
  trim(copy, size);
  free(copy);
  embed(data, size);
  return 0;
}
