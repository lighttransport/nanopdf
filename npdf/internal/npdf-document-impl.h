/* SPDX-License-Identifier: Apache-2.0
 * npdf-document-impl.h — private npdf_document layout shared by internal TUs.
 *
 * Safe C checks cross-TU layout tags against the struct definition, so every
 * internal TU that calls a function taking npdf_document* must see the same
 * complete definition. Public headers keep npdf_document opaque.
 */
#ifndef NPDF_DOCUMENT_IMPL_H_
#define NPDF_DOCUMENT_IMPL_H_

#include "npdf-color-profile.h"
#include "npdf-document.h"
#include "npdf-fallback-font.h"
#include "npdf-flate.h"
#include "npdf-imap.h"
#include "npdf-object.h"
#include "npdf-security.h"

typedef struct {
  uint8_t *_Nullable _Unchecked data;
  size_t size;
  uint32_t stream_num;
} npdf_osc_entry;

typedef struct {
  uint32_t number; /* 0 for a heading */
  int depth;
  int listed; /* in /Order */
  int on;
  int initial;
  int locked;
  char *_Owned _Nullable __null_terminated heading;
} npdf_layer;

typedef struct {
  uint32_t number;
  uint16_t generation;
  uint32_t node; /* index of its parent in page_nodes */
} npdf_page_ref;

/* A color profile that was looked at; kept until the document is closed. */
typedef struct npdf_known_profile {
  uint32_t number; /* of its stream */
  int components;
  npdf_color_profile *_Owned _Nullable profile; /* NULL if there is no use for it */
  struct npdf_known_profile *_Owned _Nullable next;
} npdf_known_profile;

struct npdf_document {
  const uint8_t *_Unchecked __counted_by_or_null(data_size) data; /* borrowed from the caller */
  size_t data_size;

  /* Current object-resolution depth (cycle guard). */
  unsigned resolve_depth;

  int version_major;
  int version_minor;

  npdf_error_kind last_error_kind;
  char last_error[256];

  /* xref state */
  int xref_built;
  int xref_damaged; /* some of the xref sections cannot be trusted */
  int scanned;      /* the file was searched: what is not in the maps is missing */
  int repaired;     /* the maps and the trailer were made without the xref sections */
  npdf_imap object_offsets;         /* (obj<<32|gen) -> (body_offset, NPDF_OFFSET_VOID or 0) */
  npdf_imap object_stream_entries;  /* (obj<<32) -> (stream_obj_num, index) */
  size_t cached_cap;
  npdf_value *_Nullable _Owned __counted_by_or_null(cached_cap) cached_values;
  size_t cached_count;
  npdf_value trailer;               /* owned DICT */
  uint32_t size;
  uint32_t root;
  uint32_t info;
  uint32_t encrypt;
  uint32_t prev;

  npdf_security security; /* encryption state (standard security handler) */
  npdf_flate_context *_Nullable _Owned flate_context; /* reused across stream decodes */

  npdf_fallback_fonts *_Nullable _Owned fallback_fonts; /* renderer settings */
  uint32_t missing_faces; /* see npdf_fallback_font_take_missing */

  /* optional content, lazily built (npdf-layers.c) */
  int layers_built;
  int layers_present;
  int layers_base_off; /* a group is off unless known otherwise */
  size_t layer_cap;
  npdf_layer *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(layer_cap) layers;
  size_t layer_total;
  size_t layer_count;   /* without groups that are only in /ON or /OFF */
  npdf_imap layer_index; /* object number -> index */

  npdf_known_profile *_Owned _Nullable color_profiles;

  unsigned hidden_annotations; /* npdf_annotation_kinds */

  /* document outline (bookmarks), lazily built */
  uint32_t outline_cap;
  npdf_outline_item *_Nullable _Owned __counted_by_or_null(outline_cap) outline_items;
  uint32_t outline_count;
  int outline_built;

  /* page object-number index (obj num -> 0-based page), lazily built */
  uint32_t page_obj_cap;
  uint32_t *_Nullable _Owned __counted_by_or_null(page_obj_cap) page_obj_numbers;
  /* The pages in order, and the attributes they inherit. Built by the first
   * call that needs the whole page tree. */
  int page_index_built;
  size_t page_ref_cap;
  npdf_page_ref *_Nullable _Owned __counted_by_or_null(page_ref_cap) page_refs;
  size_t page_ref_count;
  size_t page_node_cap;
  npdf_value *_Nullable _Owned __counted_by_or_null(page_node_cap) page_nodes;
  size_t page_node_count;
  uint32_t page_obj_count;
  int page_obj_built;

  /* named destinations (catalog /Names/Dests name tree), lazily built */
  uint32_t named_dest_cap;
  npdf_named_destination *_Nullable _Owned __counted_by_or_null(named_dest_cap) named_dests;
  uint32_t named_dest_count;
  int named_dest_built;
  npdf_imap named_dest_pages; /* hash of the name -> 0-based page */

  /* page labels (catalog /PageLabels number tree), lazily built */
  uint32_t page_label_cap;
  npdf_page_label *_Nullable _Owned __counted_by_or_null(page_label_cap) page_labels;
  uint32_t page_label_count;
  int page_label_built;

  /* object cache */
  npdf_imap object_cache; /* (obj<<32|gen) -> cache index */

  /* object stream cache (LRU of decoded object streams) */
  npdf_imap object_stream_cache; /* stream_obj_num -> cache index */
  size_t osc_capacity;
  npdf_osc_entry *_Nullable _Owned __counted_by_or_null(osc_capacity) osc_entries;
  size_t *_Nullable _Owned __counted_by_or_null(osc_capacity) osc_order; /* cache indexes, LRU-first */
  size_t osc_order_count;
  size_t osc_count;
};

#endif /* NPDF_DOCUMENT_IMPL_H_ */
