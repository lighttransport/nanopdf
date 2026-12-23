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

/* What a PDF shows with a simple font whose glyphs have names. */
#define NPDF_GLYPH_NAME 64
#define NPDF_CODE_CHARS 6
typedef struct {
  char text[NPDF_GLYPH_NAME];
} npdf_glyph_name;
/* Returns 0, and sets no name, if the text is too long. */
int npdf_glyph_name_set(npdf_glyph_name *to, const char *__null_terminated _Noescape from);
typedef struct {
  uint8_t shown[256];
  /* Unicode it may stand for, 0 = none: two for what it should be, then others
   * that some readers may take it for */
  uint32_t chars[256][NPDF_CODE_CHARS];
  npdf_glyph_name names[256];           /* from /Differences, or empty */
} npdf_simple_text;

/* Mark in `keep` the glyphs that `texts` may show: by name, by character, and
 * by the font's own encoding `builtin` (glyph numbers, -1 = none). Glyph 0 is
 * .notdef and always kept. Returns 0 if a code shows no glyph we know of; one
 * known only from `builtin` does if `sure` is set. */
int npdf_font_mark_names(const npdf_simple_text *__counted_by(text_count) texts,
                         size_t text_count,
                         const npdf_glyph_name *__counted_by(count) glyphs,
                         size_t count, const int builtin[256], int sure,
                         uint8_t *__counted_by(count) keep);

/* The glyph with that name, or `count`. */
size_t npdf_font_find_name(const npdf_glyph_name *__counted_by(count) glyphs,
                           size_t count,
                           const char *__null_terminated _Noescape name);

/* The glyph (two bytes, 0 = not known) of each code of a simple font whose
 * program is bare CFF: the one named in `wanted`, or else the one that the
 * font's own encoding gives. If the PDF has a base encoding (`own` is 0), the
 * latter is marked as unsure: characters go first then. */
#define NPDF_GLYPH_UNSURE 0x8000
int npdf_font_map_codes(const uint8_t *__counted_by(size) data, size_t size,
                        const npdf_glyph_name wanted[256], int own,
                        uint8_t map[512]);

/* Remove the glyphs that `texts` does not show from a Type 1 font, or from a
 * CFF font with glyph names, bare or in an OpenType font; the latter gives a
 * bare CFF font. `list` gets the names of the glyphs left, as for /CharSet.
 * `lengths` gets /Length1 to /Length3 of a Type 1 font, else zeros. Returns 0
 * if the font is damaged, or if it is not clear which glyphs the text shows. */
int npdf_font_trim_names(const uint8_t *__counted_by(size) data, size_t size,
                         const npdf_simple_text *__counted_by(text_count) texts,
                         size_t text_count, npdf_sfnt_blob *out,
                         npdf_sfnt_blob *list, size_t lengths[3]);

/* The Type 1 part of it. */
int npdf_type1_trim(const uint8_t *__counted_by(size) data, size_t size,
                    const npdf_simple_text *__counted_by(text_count) texts,
                    size_t text_count, npdf_sfnt_blob *out,
                    npdf_sfnt_blob *list, size_t lengths[3]);

/* "/a/b/c" for the marked glyphs but the first. */
int npdf_font_list_names(const npdf_glyph_name *__counted_by(count) glyphs,
                         const uint8_t *__counted_by(count) keep, size_t count,
                         npdf_sfnt_blob *list);

#endif /* NPDF_FONT_SUBSET_H_ */
