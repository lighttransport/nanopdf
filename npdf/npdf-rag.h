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
  char* _Nullable _Owned __null_terminated text;
  npdf_rect bounds;
  double quad[8], font_size;
  uint32_t font_id, source_index;
  int vertical, unmapped;
} npdf_layout_span;
typedef struct {
  char* _Nullable _Owned __null_terminated text;
  npdf_rect bounds;
  npdf_block_kind kind;
  uint32_t* _Nullable _Owned __counted_by_or_null(span_count) span_indices;
  size_t span_count;
  int column;
  uint32_t table_index; /* UINT32_MAX for non-table blocks */
} npdf_layout_block;
typedef struct {
  char* _Nullable _Owned __null_terminated text;
  npdf_rect bounds;
  uint32_t row, column, row_span, column_span;
} npdf_table_cell;
typedef struct {
  npdf_rect bounds;
  uint32_t rows, columns, header_rows;
  npdf_table_cell *_Nullable _Owned __counted_by_or_null(cell_count) cells;
  size_t cell_count;
  char* _Nullable _Owned __null_terminated caption;
  uint32_t page_index, table_index;
  int continued;
  uint32_t previous_page, previous_table;
} npdf_table;
typedef struct {
  uint32_t page_index;
  double width, height;
  char *_Nullable _Owned __null_terminated raw_text;
  char *_Nullable _Owned __null_terminated text;
  npdf_layout_span* _Nullable _Owned __counted_by(span_count) spans;
  size_t span_count;
  npdf_layout_block* _Nullable _Owned __counted_by(block_count) blocks;
  size_t block_count;
  npdf_table* _Nullable _Owned __counted_by(table_count) tables;
  size_t table_count;
  uint32_t unmapped_characters, warnings;
} npdf_page_layout;
typedef struct {
  char *_Nullable _Owned __null_terminated title;
  char *_Nullable _Owned __null_terminated author;
  char *_Nullable _Owned __null_terminated subject;
  char *_Nullable _Owned __null_terminated keywords;
  char *_Nullable _Owned __null_terminated creator;
  char *_Nullable _Owned __null_terminated producer;
  char *_Nullable _Owned __null_terminated creation_date;
  char *_Nullable _Owned __null_terminated modification_date;
  char *_Nullable _Owned __null_terminated language;
  char *_Nullable _Owned __null_terminated xmp;
  char *_Nullable _Owned __null_terminated info_json;
  char document_id[65] __null_terminated;
  uint32_t page_count;
  npdf_outline_item *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(outline_count) outline;
  size_t outline_count;
  npdf_page_label *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(page_label_count) page_labels;
  size_t page_label_count;
} npdf_metadata;
typedef struct {
  size_t struct_size;
  size_t chunk_characters, overlap_characters, cache_bytes;
  int detect_tables, join_visible_hyphens;
} npdf_rag_options;
typedef struct {
  char *_Nullable _Owned __null_terminated id;
  char *_Nullable _Owned __null_terminated document_id;
  char *_Nullable _Owned __null_terminated text;
  char *_Nullable _Owned __null_terminated section;
  uint32_t page_index, block_index, table_index, row_start, row_end;
  npdf_rect bounds;
  int is_table, oversized;
} npdf_chunk;
typedef struct npdf_rag_session npdf_rag_session;
void npdf_rag_options_init(npdf_rag_options* options);
int npdf_document_get_metadata(npdf_document* doc,
                               npdf_metadata* _Owned _Nullable *out);
/* Borrowed until metadata is destroyed. Missing entries and invalid indexes
 * return NULL. Metadata outline titles are decoded UTF-8. */
const npdf_outline_item *_Nullable npdf_metadata_outline_at(
    const npdf_metadata *_Nullable metadata, size_t index);
const npdf_page_label *_Nullable npdf_metadata_page_label_at(
    const npdf_metadata *_Nullable metadata, size_t index);
void npdf_metadata_destroy(npdf_metadata* _Owned metadata);
int npdf_document_extract_page_layout(npdf_document* doc, uint32_t page,
                                      const npdf_rag_options* _Nullable options,
                                      npdf_page_layout* _Owned _Nullable *out);
void npdf_page_layout_destroy(npdf_page_layout* _Owned page);
/* Session borrows doc; destroy it before closing doc. Pages must be visited
 * through next_page for repeated-margin and table-continuation analysis. */
int npdf_rag_session_create(npdf_document* doc,
                            const npdf_rag_options* _Nullable options,
                            npdf_rag_session* _Owned _Nullable *out);
/* Initialize *out to NULL. With the original document, advancing releases
 * the previous page in this slot. A different document leaves it unchanged.
 * 1 = page returned, 0 = end of document, -1 = error. */
int npdf_rag_next_page_for_document(npdf_rag_session* session, npdf_document* doc,
                       npdf_page_layout* _Owned _Nullable *out);
void npdf_rag_session_destroy(npdf_rag_session* _Owned session);
typedef struct {
  size_t count;
  npdf_chunk *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(count) items;
} npdf_chunks;
int npdf_page_make_chunk_list(const npdf_page_layout* page,
                          const npdf_metadata* metadata,
                          const npdf_rag_options* _Nullable options,
                          npdf_chunks *_Owned _Nullable *out);
void npdf_chunk_list_destroy(npdf_chunks *_Owned chunks);
/* Compatibility API. The returned contiguous array owns its strings.
 * New code can use the counted list interface above. */
int npdf_rag_next_page(npdf_rag_session* session,
                       npdf_page_layout* _Owned _Nullable *out);
int npdf_page_make_chunks(const npdf_page_layout* page,
                          const npdf_metadata* metadata,
                          const npdf_rag_options* _Nullable options,
                          npdf_chunk* _Owned _Nullable *out, size_t* count);
void npdf_chunks_destroy(npdf_chunk *_Owned __counted_by(count) chunks, size_t count);
/* Serialized strings are malloc-owned; release with npdf_rag_free(). */
char* _Nullable _Owned __null_terminated npdf_metadata_to_json(const npdf_metadata* metadata);
char* _Nullable _Owned __null_terminated npdf_page_layout_to_json(const npdf_page_layout* page);
char* _Nullable _Owned __null_terminated npdf_page_layout_to_markdown(const npdf_page_layout* page);
char* _Nullable _Owned __null_terminated npdf_chunk_to_json(const npdf_chunk* chunk);
/* One detected table (npdf_page_layout.tables) as CSV (RFC 4180, CRLF rows;
 * a spanned cell's text in its top-left position), HTML (<th> for header
 * rows, rowspan/colspan), JSON (the layout's table object) or Markdown
 * (HTML table when cells are merged). Free with npdf_rag_free. */
char* _Nullable _Owned __null_terminated npdf_table_to_csv(const npdf_table* table);
char* _Nullable _Owned __null_terminated npdf_table_to_html(const npdf_table* table);
char* _Nullable _Owned __null_terminated npdf_table_to_json(const npdf_table* table);
char* _Nullable _Owned __null_terminated npdf_table_to_markdown(const npdf_table* table);
void npdf_rag_free(void *_Owned _Nullable allocation);
#ifdef __cplusplus
}
#endif
#endif
