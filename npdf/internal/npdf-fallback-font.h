/* SPDX-License-Identifier: Apache-2.0
 * npdf-fallback-font.h — substitute fonts for text whose font is not embedded
 *
 * A face comes from memory (npdf_fallback_font_set) or, failing that, from a
 * file below the font directory (npdf_fallback_font_set_dir). Builds default
 * the directory to the source tree's fonts/ (CMake: NANOPDF_FONT_DIR); there
 * is no default under Emscripten.
 *
 * The settings belong to a document. Change them before rendering it: a render
 * context keeps the fonts it has already loaded.
 */
#ifndef NPDF_FALLBACK_FONT_H_
#define NPDF_FALLBACK_FONT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* In each text family: +1 is bold, +2 is italic. */
typedef enum {
  NPDF_FACE_SANS = 0,
  NPDF_FACE_SERIF = 4,
  NPDF_FACE_MONO = 8,
  NPDF_FACE_SYMBOL = 12,
  NPDF_FACE_DINGBATS = 13,
  NPDF_FACE_CJK_SANS = 14,
  NPDF_FACE_CJK_SERIF = 15,
  NPDF_FACE_COUNT = 16
} npdf_fallback_face;

typedef struct {
  size_t size;
  uint8_t *_Owned _Nullable __counted_by_or_null(size) data;
} npdf_font_blob;

#define NPDF_FONT_DIR_MAX 1024

/* A document's settings; use the functions below. The stored faces are a type
 * of their own: Safe C's link-time type check fails for npdf_font_blob when it
 * is also reachable through npdf_document. */
typedef struct {
  size_t size;
  uint8_t *_Owned _Nullable __counted_by_or_null(size) data;
} npdf_stored_face;

typedef struct npdf_fallback_fonts {
  npdf_stored_face faces[NPDF_FACE_COUNT];
  int has_dir; /* `dir` replaces the default, even when empty */
  char dir[NPDF_FONT_DIR_MAX];
} npdf_fallback_fonts;

/* Copy a TrueType/OpenType font for `face`. size 0 removes it. Returns 0 if
 * the data is not a font or memory runs out. */
int npdf_fallback_font_set(npdf_document *doc, int face,
                           const uint8_t *_Nullable __counted_by_or_null(size) data,
                           size_t size);

/* Directory holding arimo/, tinos/, ... as in the source tree's fonts/. An
 * empty string disables font files. Returns 0 if the path is too long or
 * memory runs out. */
int npdf_fallback_font_set_dir(npdf_document *doc,
                               const char *__null_terminated dir);

/* Pick a face from a PDF /BaseFont name and /FontDescriptor /Flags. */
int npdf_fallback_font_match(const char *__null_terminated base_font,
                             uint32_t flags, int weight, int cjk);

/* Give the caller its own copy of the face. Returns 0 if there is none. */
int npdf_fallback_font_load(const npdf_document *doc, int face,
                            npdf_font_blob *out);

/* The faces that visible text needed but that could not be used, so that it was
 * not drawn: a bit (1 << npdf_fallback_face) each. Covers what was rendered
 * since the last call. */
uint32_t npdf_fallback_font_take_missing(npdf_document *doc);

/* For the renderer: add to them. */
void npdf_fallback_font_note_missing(npdf_document *doc, uint32_t faces);

/* Called by npdf_document_close. */
void npdf_fallback_fonts_destroy(npdf_fallback_fonts *_Owned _Nullable fonts);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_FALLBACK_FONT_H_ */
