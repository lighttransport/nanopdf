/* SPDX-License-Identifier: Apache-2.0
 * npdf-structure.h — tagged-PDF logical structure tree (ISO 32000-1 14.7,
 * 14.8). C11 port of the C++ parse_structure_tree / is_tagged_pdf.
 *
 * The tree is loaded once into an owned handle and exposed flattened in
 * document (pre-) order: every element records its parent's index and depth,
 * so callers rebuild the hierarchy without pointers. String fields are
 * offsets into the handle's text arena; npdf_struct_tree_text turns one into
 * a string that lives as long as the handle (offset 0 is "").
 */
#ifndef NPDF_INTERNAL_STRUCTURE_H_
#define NPDF_INTERNAL_STRUCTURE_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NPDF_STRUCT_NONE 0xFFFFFFFFu

typedef struct {
  uint32_t parent;      /* NPDF_STRUCT_NONE: a child of the StructTreeRoot */
  uint32_t depth;       /* 0 for the root's children */
  uint32_t child_count; /* structure-element children */
  uint32_t page_index;  /* /Pg, inherited from ancestors; NPDF_STRUCT_NONE */
  uint32_t object_number; /* 0 when the element is a direct object */
  uint32_t mcid_count;  /* marked-content items (/K integers and MCR dicts) */
  int32_t first_mcid;   /* -1 when there is none */
  uint32_t objr_count;  /* object references (/Type /OBJR, e.g. annotations) */
  /* Text-arena offsets (see npdf_struct_tree_text). */
  uint32_t type;          /* /S as written */
  uint32_t standard_type; /* /S mapped through /RoleMap to a standard type, or "" */
  uint32_t id, title, lang, alt_text, actual_text, expansion; /* /ID /T /Lang /Alt
                                                                 /ActualText /E */
} npdf_struct_element;

typedef struct npdf_struct_tree npdf_struct_tree;

/* 1 when the catalog's /MarkInfo has /Marked true. */
int npdf_document_is_tagged(npdf_document *doc);

/* Load /StructTreeRoot. NULL when the document has none or memory runs out.
 * Kids are followed once each (cycle guard) to depth 256, at most
 * NPDF_STRUCT_MAX_ELEMENTS elements. */
#define NPDF_STRUCT_MAX_ELEMENTS 262144u
npdf_struct_tree *_Owned _Nullable npdf_document_load_struct_tree(npdf_document *doc);
void npdf_struct_tree_destroy(npdf_struct_tree *_Owned _Nullable tree);

size_t npdf_struct_tree_count(const npdf_struct_tree *tree);
/* Copy element `index`; returns 0 when out of range. */
int npdf_struct_tree_get(const npdf_struct_tree *tree, size_t index,
                         npdf_struct_element *out);
/* UTF-8 text for an arena offset; "" for 0 or an invalid offset. */
const char *__null_terminated npdf_struct_tree_text(const npdf_struct_tree *tree,
                                                    uint32_t offset);

/* Initialize out before calling. On success destroy the owned value with
 * npdf_value_destroy. Returns 0 on failure, including missing keys.
 * ParentTree returns a dictionary or a sparse array of references by MCID.
 * IDTree keys are exact PDF byte strings, including embedded zero bytes. */
int npdf_document_struct_parent(npdf_document *doc, uint32_t key, npdf_value *out);
int npdf_document_struct_id(npdf_document *doc, const uint8_t *__counted_by(len) id,
                            size_t len, npdf_value *out);
/* Array of attribute dictionaries from /C through /ClassMap, then /A,
 * in declaration order. Revision numbers are omitted. */
int npdf_document_struct_attributes(npdf_document *doc, const npdf_value *element,
                                    npdf_value *out);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_INTERNAL_STRUCTURE_H_ */
