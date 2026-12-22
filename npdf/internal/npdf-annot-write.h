/* SPDX-License-Identifier: Apache-2.0
 * npdf-annot-write.h — add and remove page annotations through an
 * incremental update (C11 port of the PdfWriter annotation CRUD core).
 *
 * New annotations carry /Type /Annot, /Subtype, /Rect, /P, /F 4 (print), an
 * optional /C colour and /Contents, plus what their subtype needs:
 * /QuadPoints from the rect for text-markup subtypes, /Name /Note for Text,
 * /DA for FreeText. No /AP streams are written: viewers, npdf-render
 * included, draw these subtypes from their properties.
 */
#ifndef NPDF_INTERNAL_ANNOT_WRITE_H_
#define NPDF_INTERNAL_ANNOT_WRITE_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-safec.h"
#include "npdf-writer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Subtypes accepted by npdf_writer_add_annotation. */
#define NPDF_ANNOT_WRITE_SUBTYPES \
  "Text Square Circle Highlight Underline StrikeOut Squiggly FreeText"

/* Add an annotation to page `page_index` of the writer's document.
 * rect = {x0, y0, x1, y1} in default user space; rgb may be NULL; contents
 * (UTF-8) may be NULL. Returns the new object number, or 0 on failure
 * (unknown subtype, missing page). */
uint32_t npdf_writer_add_annotation(npdf_writer *w, uint32_t page_index,
                                    const char *__null_terminated _Noescape subtype,
                                    const double rect[4],
                                    const double *_Nullable __counted_by_or_null(3) rgb,
                                    const char *_Nullable __null_terminated _Noescape contents);

/* Append a reference to existing/new object `annot_num` to the /Annots of
 * page `page_index`, reading the page from `doc` (the writer's current
 * state). Returns 1 on success. */
int npdf_writer_append_page_annot(npdf_writer *w, npdf_document *doc, uint32_t page_index,
                                  uint32_t annot_num);

/* Remove entry `annot_index` of the page's /Annots (the annotation object
 * itself is left unreferenced). Returns 1 on success. */
int npdf_writer_remove_annotation(npdf_writer *w, uint32_t page_index, uint32_t annot_index);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_INTERNAL_ANNOT_WRITE_H_ */
