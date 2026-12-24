/* SPDX-License-Identifier: Apache-2.0
 * npdf-annot-write.h — add and remove page annotations through an
 * incremental update (C11 port of the PdfWriter annotation CRUD core).
 *
 * New annotations carry /Type /Annot, /Subtype, /Rect, /P, /F 4 (print), an
 * optional /C colour and /Contents, plus what their subtype needs:
 * /QuadPoints from the rect for text-markup subtypes, /Name /Note for Text,
 * /DA for FreeText. npdf_writer_add_annotation writes no /AP: viewers, npdf-render
 * included, draw these subtypes from their properties. npdf_writer_add_marks does.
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

typedef enum {
  NPDF_MARK_SQUARE, /* a rectangle */
  NPDF_MARK_CIRCLE,
  NPDF_MARK_LINE, /* points: its two ends */
  NPDF_MARK_ARROW,
  NPDF_MARK_INK,       /* points: one stroke of a pen */
  NPDF_MARK_HIGHLIGHT, /* points: the corners of each piece of text, top left, top right, */
  NPDF_MARK_UNDERLINE, /* bottom left, bottom right; or the rect */
  NPDF_MARK_SQUIGGLY,
  NPDF_MARK_STRIKEOUT,
  NPDF_MARK_TEXT,  /* text on the page */
  NPDF_MARK_NOTE,  /* an icon that opens a text */
  NPDF_MARK_IMAGE, /* a stamp */
  NPDF_MARK_LINK
} npdf_mark_kind;

/* A mark to add to a page. All coordinates are in default user space. */
typedef struct _View {
  npdf_mark_kind kind;
  uint32_t page;  /* 0-based */
  double rect[4]; /* two opposite corners; not used for lines, ink and pieces of text */
  size_t point_count;
  const double *_Nullable __counted_by_or_null(2 * point_count) points; /* x, y */
  double color[3];
  int filled;    /* squares and circles */
  double width;  /* of lines; 0 = 1 */
  double dash[2]; /* on and off; 0, 0 = solid */
  double opacity; /* 0 = 1 */
  const char *_Nullable __null_terminated text; /* UTF-8 */
  double font_size;                             /* 0 = 12 */
  uint32_t image_width, image_height;           /* RGBA, rows from the top */
  size_t image_size;                            /* 4 * width * height */
  const uint8_t *_Nullable __counted_by_or_null(image_size) image;
  size_t jpeg_size; /* or, in place of all that, a JPEG file, which is stored as it is */
  const uint8_t *_Nullable __counted_by_or_null(jpeg_size) jpeg;
  uint32_t target; /* page a link goes to */
} npdf_mark;

/* Add marks as annotations that programs can move, change and delete. Each has its picture
 * stored, so that all programs show it alike; text and images are upright on turned pages.
 * For text beyond Latin letters see npdf_writer_set_form_font; `missing` (nullable) receives
 * how many characters no font has. Nothing is added if one of the marks cannot be. */
int npdf_writer_add_marks(npdf_writer *w, const npdf_mark *__counted_by(count) marks, size_t count,
                          size_t *_Nullable missing);

/* The same, but the marks become part of the pages and cannot be taken off again.
 * Notes and links stay annotations, as they would lose what they are for. */
int npdf_writer_draw_marks(npdf_writer *w, const npdf_mark *__counted_by(count) marks,
                           size_t count, size_t *_Nullable missing);

/* The size of a JPEG that a mark can show. Returns 0 if it cannot. */
int npdf_jpeg_size(const uint8_t *__counted_by(size) data, size_t size, uint32_t *width,
                   uint32_t *height);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_INTERNAL_ANNOT_WRITE_H_ */
