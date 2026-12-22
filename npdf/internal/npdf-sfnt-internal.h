/* SPDX-License-Identifier: Apache-2.0
 * npdf-sfnt-internal.h — bounds-checked font table access shared by the font
 * checks (npdf-sfnt.c) and the subsetter (npdf-font-subset.c)
 */
#ifndef NPDF_SFNT_INTERNAL_H_
#define NPDF_SFNT_INTERNAL_H_

#include "npdf-sfnt.h"

typedef struct {
  size_t at, len;
} npdf_sfnt_span;

typedef struct {
  npdf_sfnt_span charstrings, gsubrs, subrs, fontdicts, top;
  size_t fdselect; /* 0 = not a CID font */
} npdf_sfnt_cff;

/* Offset of a table's data, 0 if it is missing. */
size_t npdf_sfnt_table(const uint8_t *__counted_by(size) data, size_t size,
                       uint32_t tag);

/* Look a code up in a format 0, 4, 6, 12 or 13 cmap subtable; `n` is what
 * remains of the data from the subtable on. Returns 0 if it is not there. */
uint32_t npdf_sfnt_cmap_lookup(const uint8_t *__counted_by(n) t, size_t n,
                               uint32_t code);

/* CFF access; `n` is the length of the data from the CFF table on. */
int npdf_sfnt_cff_index(const uint8_t *__counted_by(n) c, size_t n, size_t at,
                        npdf_sfnt_span *out);
size_t npdf_sfnt_cff_count(const uint8_t *__counted_by(n) c, size_t n,
                           npdf_sfnt_span index);
npdf_sfnt_span npdf_sfnt_cff_element(const uint8_t *__counted_by(n) c, size_t n,
                                     npdf_sfnt_span index, size_t i);
int npdf_sfnt_cff_dict_ints(const uint8_t *__counted_by(n) c, size_t n,
                            npdf_sfnt_span dict, uint32_t key, size_t count,
                            uint32_t *__counted_by(count) out);
int npdf_sfnt_cff_subrs(const uint8_t *__counted_by(n) c, size_t n,
                        npdf_sfnt_span dict, npdf_sfnt_span *out);
int npdf_sfnt_cff_open(const uint8_t *__counted_by(n) c, size_t n,
                       npdf_sfnt_cff *f);
int npdf_sfnt_cff_fd(const uint8_t *__counted_by(n) c, size_t n, size_t at,
                     uint32_t glyph);

/* Check a charstring by running it. With `marks` (NPDF_SFNT_MARKS bytes), set
 * the byte of each subroutine it calls, global ones first, local ones from
 * 65536 on, and refuse accents built from two other glyphs. */
#define NPDF_SFNT_MARKS 131072
int npdf_sfnt_cff_walk(const uint8_t *__counted_by(n) c, size_t n,
                       uint32_t glyph,
                       uint8_t *_Nullable __counted_by_or_null(mark_count) marks,
                       size_t mark_count);

#endif /* NPDF_SFNT_INTERNAL_H_ */
