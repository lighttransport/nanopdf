/* SPDX-License-Identifier: Apache-2.0
 * npdf-writer.h — Pure C11 minimal PDF writer (Phase 5)
 *
 * Creates simple single/multi-page PDFs from caller-provided content
 * streams, producing a valid file (objects, classic xref, trailer) that the
 * npdf reader and external tools can open.
 */
#ifndef NANOPDF_WRITER_H_
#define NANOPDF_WRITER_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct npdf_writer npdf_writer;

npdf_writer *_Nullable _Owned npdf_writer_create(void);
void npdf_writer_destroy(npdf_writer *_Owned w);

/* Add a page. `content` is the raw (already-encoded) content stream bytes;
 * it is copied. Returns 1 on success. */
int npdf_writer_add_page(npdf_writer *w, double width, double height,
                         const uint8_t *__counted_by(content_len) content, size_t content_len);

/* Register an embedded TrueType font program; pages may reference it as
 * /F1, /F2, ... in their content. `name` is the /BaseFont name. Returns the
 * font resource number (1-based) or 0 on failure. */
int npdf_writer_add_font(npdf_writer *w, const char *__null_terminated name,
                         const uint8_t *__counted_by(font_size) font_data, size_t font_size);

/* Set the document title (Info /Title). */
void npdf_writer_set_title(npdf_writer *w, const char *__null_terminated _Nullable title);
void npdf_writer_set_author(npdf_writer *w, const char *__null_terminated _Nullable author);

/* Write the PDF to a malloc'd buffer. Caller frees. Returns 1 on success. */
int npdf_writer_write(npdf_writer *w, uint8_t *_Owned _Nullable *out_data, size_t *out_size);
/* Write the PDF to a file. Returns 1 on success. */
int npdf_writer_write_file(npdf_writer *w, const char *__null_terminated path);

/* --- incremental updates --- */

/* Load an existing PDF (bytes are copied) so subsequent writes can append an
 * incremental update instead of rewriting the whole file. The writer must be
 * otherwise empty (no pages added yet). Returns 1 on success. */
int npdf_writer_load_existing(npdf_writer *w, const uint8_t *__counted_by(size) data,
                              size_t size);

/* Append a revision to the loaded PDF: the current set of added pages is
 * appended (via a new xref section + trailer carrying /Prev and /ID) after
 * the original bytes. Caller frees *out_data. Returns 1 on success. */
int npdf_writer_write_incremental(npdf_writer *w, uint8_t *_Owned _Nullable *out_data,
                                  size_t *out_size);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_WRITER_H_ */
