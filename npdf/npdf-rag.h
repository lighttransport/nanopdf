/* SPDX-License-Identifier: Apache-2.0
 * Owned C11 extraction results. All strings are UTF-8; all page indexes are
 * zero based. Bounds use displayed CropBox points, top-left origin, including
 * Rotate and UserUnit. Destroy results with the matching function, not free().
 */
#ifndef NPDF_RAG_H
#define NPDF_RAG_H
#include "internal/npdf-document.h"
#ifdef __cplusplus
extern "C" {
#endif
#define NPDF_RAG_SCHEMA_VERSION 1

typedef struct {
  double x0, y0, x1, y1;
} npdf_rect;
typedef enum {
  NPDF_BLOCK_PARAGRAPH,
  NPDF_BLOCK_HEADING,
  NPDF_BLOCK_LIST,
  NPDF_BLOCK_CAPTION,
  NPDF_BLOCK_HEADER,
  NPDF_BLOCK_FOOTER,
  NPDF_BLOCK_TABLE
} npdf_block_kind;
typedef struct {
  char* text;
  npdf_rect bounds;
  double quad[8], font_size;
  uint32_t font_id, source_index;
  int vertical, unmapped;
} npdf_layout_span;
typedef struct {
  char* text;
  npdf_rect bounds;
  npdf_block_kind kind;
  uint32_t* span_indices;
  size_t span_count;
  int column;
  uint32_t table_index; /* UINT32_MAX for non-table blocks */
} npdf_layout_block;
typedef struct {
  char* text;
  npdf_rect bounds;
  uint32_t row, column, row_span, column_span;
} npdf_table_cell;
typedef struct {
  npdf_rect bounds;
  uint32_t rows, columns, header_rows;
  npdf_table_cell* cells;
  size_t cell_count;
  char* caption;
  uint32_t page_index, table_index;
  int continued;
  uint32_t previous_page, previous_table;
} npdf_table;
typedef struct {
  uint32_t page_index;
  double width, height;
  char *raw_text, *text;
  npdf_layout_span* spans;
  size_t span_count;
  npdf_layout_block* blocks;
  size_t block_count;
  npdf_table* tables;
  size_t table_count;
  uint32_t unmapped_characters, warnings;
} npdf_page_layout;
typedef struct {
  char *title, *author, *subject, *keywords, *creator, *producer;
  char *creation_date, *modification_date, *language, *xmp, *info_json;
  char document_id[65];
  uint32_t page_count;
  npdf_outline_item* outline;
  size_t outline_count;
  npdf_page_label* page_labels;
  size_t page_label_count;
} npdf_metadata;
typedef struct {
  size_t struct_size;
  size_t chunk_characters, overlap_characters, cache_bytes;
  int detect_tables, join_visible_hyphens;
} npdf_rag_options;
typedef struct {
  char *id, *document_id, *text, *section;
  uint32_t page_index, block_index, table_index, row_start, row_end;
  npdf_rect bounds;
  int is_table, oversized;
} npdf_chunk;
typedef struct npdf_rag_session npdf_rag_session;
void npdf_rag_options_init(npdf_rag_options* options);
int npdf_document_get_metadata(npdf_document* doc, npdf_metadata** out);
void npdf_metadata_destroy(npdf_metadata* metadata);
int npdf_document_extract_page_layout(npdf_document* doc, uint32_t page,
                                      const npdf_rag_options* options,
                                      npdf_page_layout** out);
void npdf_page_layout_destroy(npdf_page_layout* page);
/* Session borrows doc; destroy it before closing doc. Pages must be visited
 * through next_page for repeated-margin and table-continuation analysis. */
int npdf_rag_session_create(npdf_document* doc, const npdf_rag_options* options,
                            npdf_rag_session** out);
/* 1 = page returned, 0 = end of document, -1 = error. */
int npdf_rag_next_page(npdf_rag_session* session, npdf_page_layout** out);
void npdf_rag_session_destroy(npdf_rag_session* session);
int npdf_page_make_chunks(const npdf_page_layout* page,
                          const npdf_metadata* metadata,
                          const npdf_rag_options* options, npdf_chunk** out,
                          size_t* count);
void npdf_chunks_destroy(npdf_chunk* chunks, size_t count);
/* Serialized strings are malloc-owned; release with npdf_rag_free(). */
char* npdf_metadata_to_json(const npdf_metadata* metadata);
char* npdf_page_layout_to_json(const npdf_page_layout* page);
char* npdf_page_layout_to_markdown(const npdf_page_layout* page);
char* npdf_chunk_to_json(const npdf_chunk* chunk);
void npdf_rag_free(void* allocation);
#ifdef __cplusplus
}
#endif
#endif
