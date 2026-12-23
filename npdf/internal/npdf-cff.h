/* SPDX-License-Identifier: Apache-2.0
 * npdf-cff.h — minimal CFF parser + OpenType wrapper for the pure-C11 core.
 */
#ifndef NPDF_CFF_H_
#define NPDF_CFF_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  const char *_Nullable _Unchecked ptr;
  int own; /* nonzero if ptr was malloc'd and must be freed */
} npdf_cff_str;

typedef struct {
  /* Top DICT operands (last operator's operands retained while scanning) */
  double operands[32];
  int n_operands;

  /* FontMatrix (scaled by 1000 in this struct? no - raw values) */
  double font_matrix[6];
  int font_matrix_count;

  int is_cid;

  /* offsets into the CFF blob */
  size_t charset_offset;
  size_t encoding_offset;

  /* number of glyphs (from CharStrings INDEX count) */
  int num_glyphs;

  /* charset: glyph index -> glyph name string */
  npdf_cff_str *_Nullable _Owned charset;
  int charset_count;
  int charset_cap;

  /* String INDEX (for SIDs >= 391) */
  npdf_cff_str *_Nullable _Owned _Unchecked strings;
  int string_count;
} npdf_cff_info;

void npdf_cff_info_init(npdf_cff_info *info);
void npdf_cff_info_destroy(npdf_cff_info *_Empties info);

/* True if the blob looks like raw CFF (major version 1). */
int npdf_cff_is_raw_cff(const uint8_t *__counted_by(size) data, size_t size);

/* Parse raw CFF. Returns 1 on success; fills `info`. Caller must destroy. */
int npdf_cff_parse(const uint8_t *__counted_by(size) data, size_t size, npdf_cff_info *info);

/* Build a big-endian CID->GID table (the /CIDToGIDMap format) from the charset
 * of a CID-keyed CFF font. Returns the table's size in bytes, 0 if the font
 * has no usable charset; writes it only when `map_size` is large enough. */
size_t npdf_cff_cid_to_gid(const uint8_t *__counted_by(size) data, size_t size,
                           const npdf_cff_info *info,
                           uint8_t *_Nullable __counted_by_or_null(map_size) map,
                           size_t map_size);

/* Locate the 'CFF ' table of an OpenType font. Returns its length, or 0. */
size_t npdf_cff_find_in_sfnt(const uint8_t *__counted_by(size) data, size_t size,
                             size_t *offset);

/* Name of a standard string, NULL if `sid` is not one (they end at 390). */
const char *_Nullable _Static __null_terminated npdf_cff_standard_string(int sid);

/* String number of a glyph's name in predefined charset 0 to 2, or -1. */
int npdf_cff_predefined_sid(size_t charset, size_t glyph);

/* Map a glyph name (AGL or uniXXXX / G<hex>) to a Unicode code point. */
uint32_t npdf_cff_glyph_name_to_unicode(const char *__null_terminated _Noescape name);

/* Minimal "OTTO" wrapper with a single CFF table (not fully loadable by
 * stb_truetype, which needs metric tables). Used as last resort. */
uint8_t *_Nullable _Unchecked npdf_cff_wrap_opentype(const uint8_t *cff_data, size_t cff_size,
                                size_t *out_size);

typedef struct {
  uint32_t unicode;
  uint16_t gid;
} npdf_uni_gid;

/* Synthesize a fully loadable OpenType-CFF sfnt (head/hhea/maxp/hmtx/cmap
 * format-12 + CFF). Returns malloc'd buffer; caller frees. */
uint8_t *_Nullable _Unchecked npdf_cff_build_simple_opentype(const uint8_t *cff_data,
                                        size_t cff_size,
                                        const npdf_uni_gid *uni_to_gid,
                                        size_t uni_count, uint16_t num_glyphs,
                                        uint16_t units_per_em,
                                        size_t *out_size);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_CFF_H_ */
