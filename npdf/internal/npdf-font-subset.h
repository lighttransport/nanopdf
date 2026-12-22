/* SPDX-License-Identifier: Apache-2.0
 * npdf-font-subset.h — cut a font down to the glyphs a PDF uses
 *
 * All functions take a font that npdf_sfnt_prepare accepted.
 */
#ifndef NPDF_FONT_SUBSET_H_
#define NPDF_FONT_SUBSET_H_

#include "npdf-sfnt.h"

typedef struct {
  int is_cff;
  int units_per_em;
  /* in 1/1000 em */
  int bbox[4], ascent, descent, cap_height;
  double italic_angle;
} npdf_font_metrics;

/* Returns 0 if a table reaches past the end of the data. */
int npdf_font_read_metrics(const uint8_t *__counted_by(size) data, size_t size,
                           npdf_font_metrics *out);

/* Advance width of a glyph in font units. */
int npdf_font_advance(const uint8_t *__counted_by(size) data, size_t size,
                      uint32_t glyph);

/* Whether npdf_font_subset can take the glyph along. */
int npdf_font_can_subset(const uint8_t *__counted_by(size) data, size_t size,
                         uint32_t glyph);

/* Build a font whose glyph i is glyphs[i]; glyphs[0] should be 0 (.notdef).
 * Parts of composite glyphs follow after the requested ones.
 *   TrueType outlines give a TrueType font (/FontFile2). `chars`, if given,
 *   holds the Unicode character of each glyph (0 = none), ascending, and
 *   becomes its cmap.
 *   CFF outlines give a bare CID-keyed CFF font with CID = glyph number
 *   (/FontFile3 /CIDFontType0C). `chars` is not used.
 * Returns 0 if a glyph is damaged or memory runs out. */
int npdf_font_subset(const uint8_t *__counted_by(size) data, size_t size,
                     const uint16_t *__counted_by(count) glyphs,
                     const uint16_t *_Nullable __counted_by_or_null(count) chars,
                     size_t count, npdf_sfnt_blob *out);

#define NPDF_FONT_MARKS 65536

/* Mark the glyphs a TrueType font may show for a character code of a simple
 * font: `code` itself and the Unicode character `unicode` it stands for, by
 * all of the font's cmaps. Returns how many there are. */
size_t npdf_font_mark_code(const uint8_t *__counted_by(size) data, size_t size,
                           uint32_t code, uint32_t unicode,
                           uint8_t *__counted_by(NPDF_FONT_MARKS) used);

/* Empty all glyphs that are not marked in `used`; glyph numbers and what CIDs
 * stand for stay the same. The font is TrueType (`cmap` keeps its cmap, which
 * simple fonts need) or CFF, bare or in an OpenType font, which gives a bare
 * CID-keyed font. It need not have been checked. Returns 0 if it is damaged. */
int npdf_font_trim(const uint8_t *__counted_by(size) data, size_t size,
                   const uint8_t *__counted_by(NPDF_FONT_MARKS) used, int cmap,
                   npdf_sfnt_blob *out);

#endif /* NPDF_FONT_SUBSET_H_ */
