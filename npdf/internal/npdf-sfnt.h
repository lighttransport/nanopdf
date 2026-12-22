/* SPDX-License-Identifier: Apache-2.0
 * npdf-sfnt.h — make embedded TrueType fonts loadable by stb_truetype
 *
 * stb_truetype trusts font data, and fonts in a PDF are untrusted: call
 * npdf_sfnt_prepare before stbtt_InitFont and npdf_sfnt_glyph_ok before drawing
 * a glyph, and use npdf_sfnt_glyph_index instead of stbtt_FindGlyphIndex.
 */
#ifndef NPDF_SFNT_H_
#define NPDF_SFNT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

/* Character codes of the font's own (1,0) or (3,0) cmap appear here. */
#define NPDF_SFNT_RAW_CODE_BASE 0xf000

typedef struct {
  size_t size;
  uint8_t *_Owned _Nullable __counted_by_or_null(size) data;
} npdf_sfnt_blob;

/* stb_truetype only loads fonts with a Unicode cmap, which PDF does not
 * require: CIDFontType2 programs need none, and symbolic fonts have a (3,0) or
 * (1,0) one. Copy the font and add a Unicode cmap that holds
 *   - each one-byte code c of the (3,0), else (1,0), subtable as
 *     NPDF_SFNT_RAW_CODE_BASE + c, and
 *   - the (1,0) subtable's characters under their MacRoman Unicode values.
 * Returns 0 if the data is not a well-formed single font. */
int npdf_sfnt_add_cmap(const uint8_t *__counted_by(size) data, size_t size,
                       npdf_sfnt_blob *out);

/* Check everything stbtt_InitFont and stbtt_GetGlyphHMetrics read, lowering the
 * glyph and metric counts to what the data holds. Returns 0 if the font must
 * not be loaded, also when it has no Unicode cmap. */
int npdf_sfnt_prepare(uint8_t *__counted_by(size) data, size_t size);

/* Glyph for a Unicode character, 0 if there is none. */
int npdf_sfnt_glyph_index(const uint8_t *__counted_by(size) data, size_t size,
                          uint32_t code);

/* Whether stb_truetype can draw the glyph: a TrueType outline, with its
 * components, or a CFF charstring, with its subroutines, stays inside the data
 * and is of reasonable length. */
int npdf_sfnt_glyph_ok(const uint8_t *__counted_by(size) data, size_t size,
                       int glyph);

#endif /* NPDF_SFNT_H_ */
