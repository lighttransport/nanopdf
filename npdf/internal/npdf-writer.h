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

#include "npdf-document.h"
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

/* Add a font for text in WinAnsi encoding: pages show it as /F1, /F2, ... with
 * one-byte strings. `name` is the /BaseFont name. A TrueType font is cut down to
 * the 224 WinAnsi characters; an OpenType font with CFF outlines is embedded
 * whole. Font collections (.ttc) are not supported. Whether a font may be
 * embedded is up to its license; this is not checked. Returns the font number
 * (1-based), 0 if the font is damaged. */
int npdf_writer_add_font(npdf_writer *w, const char *__null_terminated name,
                         const uint8_t *__counted_by(font_size) font_data, size_t font_size);

/* Add a TrueType or OpenType font for any text it has glyphs for. Only the
 * characters passed to npdf_writer_font_text are embedded, and the text stays
 * searchable. Font numbers are shared with npdf_writer_add_font. */
int npdf_writer_add_unicode_font(npdf_writer *w, const char *__null_terminated name,
                                 const uint8_t *__counted_by(font_size) font_data,
                                 size_t font_size);

/* The string operand that shows UTF-8 text in a font from
 * npdf_writer_add_unicode_font, e.g. "<00010002>" for "<00010002> Tj". There is
 * no line breaking or shaping. Characters without a glyph show the font's
 * .notdef box; `missing`, if given, receives their number. Caller frees. */
char *_Nullable _Owned __null_terminated npdf_writer_font_text(
    npdf_writer *w, int font, const char *__null_terminated utf8,
    size_t *_Nullable missing);

/* Width of UTF-8 text in either kind of font at size 1; multiply by the font
 * size. Returns 0 for an unknown font. */
double npdf_writer_font_text_width(npdf_writer *w, int font,
                                   const char *__null_terminated utf8);

/* The font from npdf_writer_add_unicode_font that filled form fields show characters in
 * which their own font does not have. 0, the default, is none. Returns 0 if there is no
 * such font. */
int npdf_writer_set_form_font(npdf_writer *w, int font);
int npdf_writer_form_font(const npdf_writer *w);

/* Set the document title (Info /Title). */
void npdf_writer_set_title(npdf_writer *w, const char *__null_terminated _Nullable title);
void npdf_writer_set_author(npdf_writer *w, const char *__null_terminated _Nullable author);

/* Make a new file a PDF/A: part 2 or 3 (ISO 19005), conformance 'B', or 'U'
 * when all text comes from npdf_writer_font_text or is WinAnsi; or part 4 (PDF 2.0) and
 * conformance 0. Adds the XMP
 * metadata, an sRGB output intent and a file ID. What the pages contain is up
 * to the caller: all text in added fonts, and no DeviceCMYK colors. Check the
 * result with npdf_pdfa_check. Returns 0 for other levels and for a writer
 * with a loaded document. */
int npdf_writer_set_pdfa(npdf_writer *w, int part, char conformance);

/* Write the PDF to a malloc'd buffer. Caller frees. Returns 1 on success. */
int npdf_writer_write(npdf_writer *w, uint8_t *_Owned _Nullable *out_data, size_t *out_size);
/* Write the PDF to a file. Returns 1 on success. */
int npdf_writer_write_file(npdf_writer *w, const char *__null_terminated path);

/* Object number of a font, for /Font resources of objects added with
 * npdf_writer_add_object. Needs a loaded document; 0 on failure. */
uint32_t npdf_writer_font_object(npdf_writer *w, int font);

/* --- incremental updates --- */

/* Load an existing PDF (bytes are copied) so subsequent writes can append an
 * incremental update instead of rewriting the whole file. The writer must be
 * otherwise empty (no pages added yet). Returns 1 on success.
 *
 * A damaged file whose index had to be made anew is rewritten first, as an update could
 * not refer to that; npdf_writer_is_rewritten() tells. Its objects have other numbers
 * then: take those for npdf_writer_replace_object() from npdf_writer_existing_data().
 * What cannot be read is left out. Damaged files that are signed are refused. */
int npdf_writer_load_existing(npdf_writer *w, const uint8_t *__counted_by(size) data,
                              size_t size);

/* The same for an encrypted PDF, with the user's or the owner's password (UTF-8), or
 * "" if it opens without. Updates are encrypted as the file is. Whether
 * npdf_document_permissions() allows them is for the caller to check. */
int npdf_writer_load_existing_password(npdf_writer *w, const uint8_t *__counted_by(size) data,
                                       size_t size, const char *__null_terminated password);

int npdf_writer_is_rewritten(const npdf_writer *w);

/* Append a revision to the loaded PDF: the current set of added pages is
 * appended (via a new xref section + trailer carrying /Prev and /ID) after
 * the original bytes. Caller frees *out_data. Returns 1 on success. */
int npdf_writer_write_incremental(npdf_writer *w, uint8_t *_Owned _Nullable *out_data,
                                  size_t *out_size);

/* --- arbitrary objects in an incremental update (after load_existing) ---
 * `body` is the object's serialized value (the bytes between "N G obj" and
 * "endobj", e.g. from npdf_value_serialize); it is copied. */

/* Add a new object; returns its object number (0 on failure). */
uint32_t npdf_writer_add_object(npdf_writer *w, const uint8_t *__counted_by(len) body,
                                size_t len);
/* Replace existing object `num` in the next revision. Returns 1 on success. */
int npdf_writer_replace_object(npdf_writer *w, uint32_t num, uint16_t gen,
                               const uint8_t *__counted_by(len) body, size_t len);
/* The document as it would be written now: the loaded bytes plus any
 * pending update (a fresh copy; caller frees). Readers use it so a second
 * change to an object starts from the pending version. Returns 1 on success. */
int npdf_writer_current_bytes(npdf_writer *w, uint8_t *_Owned _Nullable *out, size_t *out_size);
/* Open bytes from npdf_writer_current_bytes(), encrypted or not. */
int npdf_writer_open_revision(npdf_writer *w, const uint8_t *__counted_by(size) data, size_t size,
                              npdf_document_out *out);
/* The loaded document bytes (borrowed; valid while `w` lives), or NULL. */
const uint8_t *_Nullable __counted_by_or_null(*size) npdf_writer_existing_data(npdf_writer *w,
                                                                      size_t *size);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_WRITER_H_ */
