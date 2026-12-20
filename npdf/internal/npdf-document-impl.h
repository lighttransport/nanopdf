/* SPDX-License-Identifier: Apache-2.0
 * npdf-document-impl.h — private npdf_document layout shared by internal TUs.
 *
 * Safe C checks cross-TU layout tags against the struct definition, so every
 * internal TU that calls a function taking npdf_document* must see the same
 * complete definition. Public headers keep npdf_document opaque.
 */
#ifndef NPDF_DOCUMENT_IMPL_H_
#define NPDF_DOCUMENT_IMPL_H_

#include "npdf-document.h"
#include "npdf-flate.h"
#include "npdf-imap.h"
#include "npdf-object.h"
#include "npdf-security.h"

typedef struct {
  uint8_t *_Nullable _Unchecked data;
  size_t size;
  uint32_t stream_num;
} npdf_osc_entry;

struct npdf_document {
  const uint8_t *_Unchecked data; /* borrowed from the caller */
  size_t data_size;

  /* Current object-resolution depth (cycle guard). */
  unsigned resolve_depth;

  int version_major;
  int version_minor;

  npdf_error_kind last_error_kind;
  char last_error[256];

  /* xref state */
  int xref_built;
  npdf_imap object_offsets;         /* (obj<<32|gen) -> (body_offset, 0) */
  npdf_imap object_stream_entries;  /* (obj<<32) -> (stream_obj_num, index) */
  npdf_value *_Nullable _Owned cached_values;
  size_t cached_count;
  size_t cached_cap;
  npdf_value trailer;               /* owned DICT */
  uint32_t size;
  uint32_t root;
  uint32_t info;
  uint32_t encrypt;
  uint32_t prev;

  npdf_security security; /* encryption state (standard security handler) */
  npdf_flate_context *_Nullable _Owned flate_context; /* reused across stream decodes */

  /* document outline (bookmarks), lazily built */
  npdf_outline_item *_Nullable _Owned outline_items;
  uint32_t outline_count;
  uint32_t outline_cap;
  int outline_built;

  /* page object-number index (obj num -> 0-based page), lazily built */
  uint32_t *_Nullable _Owned page_obj_numbers;
  uint32_t page_obj_count;
  uint32_t page_obj_cap;
  int page_obj_built;

  /* named destinations (catalog /Names/Dests name tree), lazily built */
  npdf_named_destination *_Nullable _Owned named_dests;
  uint32_t named_dest_count;
  uint32_t named_dest_cap;
  int named_dest_built;

  /* page labels (catalog /PageLabels number tree), lazily built */
  npdf_page_label *_Nullable _Owned page_labels;
  uint32_t page_label_count;
  uint32_t page_label_cap;
  int page_label_built;

  /* object cache */
  npdf_imap object_cache; /* (obj<<32|gen) -> cache index */

  /* object stream cache (LRU of decoded object streams) */
  npdf_imap object_stream_cache; /* stream_obj_num -> cache index */
  npdf_osc_entry *_Nullable _Owned osc_entries;
  size_t *_Nullable _Owned osc_order; /* cache indexes, LRU-first */
  size_t osc_order_count;
  size_t osc_count;
  size_t osc_capacity;
};

#endif /* NPDF_DOCUMENT_IMPL_H_ */
