/* SPDX-License-Identifier: Apache-2.0
 * npdf-export — a page as SVG, or as JavaScript drawing on an HTML canvas
 *
 * Pages are interpreted by the renderer (npdf-render.c), so fonts, colors,
 * layers, annotations and form fields come out as they do there, but as
 * vectors: they stay sharp at any size.
 */
#ifndef NPDF_EXPORT_H_
#define NPDF_EXPORT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-flate.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  NPDF_EXPORT_SVG = 0,
  /* A script defining `async function drawPage(canvas, scale)`, which sizes
   * the canvas and draws the page on it. */
  NPDF_EXPORT_CANVAS_JS,
  /* An HTML page that shows itself with that script. */
  NPDF_EXPORT_CANVAS_HTML
} npdf_export_format;

/* Zero it for the defaults. */
typedef struct {
  npdf_export_format format;
  /* Start of all ids in SVG, and the name of the function in JavaScript; for
   * several pages in one document. A letter, then letters, digits and "_". */
  const char *_Nullable _Unchecked __null_terminated name;
  /* Leave out the invisible text over the glyphs that makes SVG searchable
   * and lets text be selected. */
  int no_text;
  /* Give up when the result gets larger (0: 256 MB). */
  size_t max_size;
} npdf_export_options;

/* Export page `index` (from 0). 1 point becomes 1 unit. The result, UTF-8 text
 * without a terminator, replaces what `out` holds; free(out->data). Returns 0
 * if the page cannot be read, a name is not valid, or the result is too large. */
int npdf_export_page(npdf_document *doc, uint32_t index,
                     const npdf_export_options *_Nullable options, npdf_flate_out *out);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_EXPORT_H_ */
