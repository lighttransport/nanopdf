/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NPDF_FONT_H
#define NPDF_FONT_H
#include "npdf-cmap.h"
#include "npdf-safec.h"
#include "npdf-text-util.h"
typedef struct {
  uint32_t code;
  unsigned len;
  char *_Nullable _Owned __null_terminated text;
} npdf_unicode_entry;
typedef struct {
  npdf_value dictionary, widths, vertical_widths;
  size_t map_count, map_cap;
  npdf_unicode_entry *_Nullable _Owned __counted_by_or_null(map_cap) map;
  npdf_codespace spaces[64];
  size_t space_count;
  uint32_t encoding[256];
  uint8_t encoding_known[256];
  double simple_widths[256], default_width, ascent, descent;
  double vertical_y, vertical_advance; /* DW2 */
  int composite, vertical, has_widths;
  int no_metrics; /* composite, and the CIDFont with the widths is missing */
  int code_is_unicode; /* composite with a Uni*-UCS2/UTF16 CMap */
  int has_cmap;        /* composite, and codes are not just CIDs of two bytes: use `cmap` */
  npdf_cmap cmap;
  npdf_collection_text characters; /* of the CIDs, if they are of a known collection */
  uint32_t object_number;
  uint16_t generation;
} npdf_font;
int npdf_font_load(npdf_document* doc, const npdf_value* resources,
                   const char* __null_terminated name, npdf_font* font);
void npdf_font_destroy(npdf_font *_Empties font);
/* Decoded character: `text` is borrowed or placed in `scratch`, counted by `text_len`.
 * `code` is what the font numbers its widths and glyphs with: the CID of a composite font. */
typedef struct _View {
  uint32_t code;
  size_t used;
  size_t text_len;
  const char* _Nullable __counted_by_or_null(text_len) text;
  int unmapped;
} npdf_decoded_char;
npdf_decoded_char npdf_font_decode_view(const npdf_font* font,
                                        const uint8_t *__counted_by(n) s, size_t n,
                                        char scratch[64]);
/* Returns consumed source bytes; text is borrowed or placed in scratch. */
size_t npdf_font_decode(const npdf_font* font, const uint8_t *__counted_by(n) s, size_t n,
                        uint32_t* code, const char *_Nullable _Unchecked *text, char scratch[64],
                        int* unmapped, size_t *_Nullable text_len);
double npdf_font_width(const npdf_font* font, uint32_t code);
/* For vertical text, in thousandths: from the point where a glyph is placed at the top
 * of its column to the glyph's own origin (x, y), and how far the text goes on, which is
 * negative for down. */
void npdf_font_vertical_metrics(const npdf_font* font, uint32_t code, double* x, double* y,
                                double* advance);
#endif
