/* SPDX-License-Identifier: Apache-2.0
 * npdf-redact.h — remove what is in parts of pages, for good
 */
#ifndef NPDF_REDACT_H_
#define NPDF_REDACT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint32_t page;   /* 0-based */
  double rect[4];  /* two opposite corners, in the page's own coordinates */
  int no_box;      /* do not cover the place */
  double color[3]; /* of the box over it, RGB from 0 to 1 */
  int refused;     /* output: the page was left as it is; see npdf_redact */
} npdf_redact_area;

typedef struct {
  size_t glyphs;      /* characters taken out */
  size_t images;      /* images blanked or taken out */
  size_t shapes;      /* lines and areas cut or taken out */
  size_t annotations; /* including form fields */
  size_t refused;     /* pages */
  const char *_Nullable _Unchecked __null_terminated error; /* static */
} npdf_redact_report;

/* Write a copy of a PDF without what is in `areas`: characters (also invisible ones, as
 * under a scan), the pixels of images, the parts of lines and filled shapes, links,
 * comments and form fields with their values, and replacement texts for screen readers.
 * The rest of the pages stays text that can be searched, and pictures of the same quality.
 *
 * A character goes if a tenth of its width and a quarter of its height is in an area. Nothing of earlier
 * revisions is in the output. Outside of the pages nothing is removed: bookmarks, titles
 * and attached files may still say what was in an area, and the embedded fonts which
 * characters the document had.
 *
 * A page is refused if it is not certain what is in its areas: broken content, fonts
 * without widths, images that cannot be decoded, patterns made of text or pictures, meshes
 * of colors. If `allow_refusal`, its areas are marked and the page is left as it is, for
 * the caller to deal with; otherwise the call fails.
 *
 * `password` is "" if the file opens without one; the output needs the same. Signatures do
 * not hold for it. Returns 1 on success; the caller frees *out. `report` may be NULL. */
int npdf_redact(const uint8_t *__counted_by(size) data, size_t size,
                const char *__null_terminated password,
                npdf_redact_area *__counted_by(count) areas, size_t count, int allow_refusal,
                uint8_t *_Owned _Nullable *out, size_t *out_size,
                npdf_redact_report *_Nullable report);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_REDACT_H_ */
