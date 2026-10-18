/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NPDF_FONT_H
#define NPDF_FONT_H
#include "npdf-text-util.h"
typedef struct {
  uint32_t code;
  unsigned len;
  char* text;
} npdf_unicode_entry;
typedef struct {
  uint32_t lo, hi;
  unsigned len;
} npdf_codespace;
typedef struct {
  npdf_value dictionary, widths;
  npdf_unicode_entry* map;
  size_t map_count, map_cap;
  npdf_codespace spaces[64];
  size_t space_count;
  uint32_t encoding[256];
  uint8_t encoding_known[256];
  double simple_widths[256], default_width, ascent, descent;
  int composite, vertical, has_widths;
  uint32_t object_number;
  uint16_t generation;
} npdf_font;
int npdf_font_load(npdf_document* doc, const npdf_value* resources,
                   const char* name, npdf_font* font);
void npdf_font_destroy(npdf_font* font);
/* Returns consumed source bytes; text is borrowed or placed in scratch. */
size_t npdf_font_decode(const npdf_font* font, const uint8_t* data, size_t size,
                        uint32_t* code, const char** text, char scratch[8],
                        int* unmapped);
double npdf_font_width(const npdf_font* font, uint32_t code);
#endif
