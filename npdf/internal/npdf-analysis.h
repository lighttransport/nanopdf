/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NPDF_ANALYSIS_H
#define NPDF_ANALYSIS_H
#include "npdf-text.h"
typedef struct {
  char* _Nullable _Owned __null_terminated text;
  double quad[8], x, y, advance_x, advance_y, size;
  uint32_t font_id, source_index;
  int vertical, unmapped;
} npdf_text_glyph;
typedef struct {
  double x0, y0, x1, y1;
} npdf_rule;
typedef struct {
  npdf_text_glyph* _Nullable _Owned __counted_by_or_null(capacity) glyphs;
  size_t count, capacity;
  npdf_rule* _Nullable _Owned __counted_by_or_null(rule_capacity) rules;
  size_t rule_count, rule_capacity;
  uint32_t unmapped, warnings;
} npdf_text_page_data;
int npdf_text_collect(npdf_document* doc, const npdf_value* page,
                      npdf_text_page_data* out);
void npdf_text_page_data_destroy(npdf_text_page_data* _Empties data);
#endif
