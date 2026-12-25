/* SPDX-License-Identifier: Apache 2.0 */
/* Pure-C11 Type1 (PostScript) font program decoder + charstring interpreter.
 * Produces glyph outlines (contours of on/off-curve points) so the renderer
 * can fill them with its existing scanline path machinery (or rasterize to an
 * alpha bitmap). Ports the algorithm from src/type1-parser.cc. */

#ifndef NPDF_TYPE1_H
#define NPDF_TYPE1_H

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  int16_t x, y;
  int on_curve; /* 1 = on-curve, 2 = cubic control point */
} npdf_t1_point;

typedef struct {
  npdf_t1_point* _Owned _Nullable __counted_by_or_null(num_pts) pts;
  int num_pts;
  int* _Owned _Nullable __counted_by_or_null(num_contours) contour_ends;
  int num_contours;
  int advance; /* glyph advance width in font units (1000 em) */
} npdf_t1_outline;

typedef struct npdf_type1 npdf_type1;

/* Load a Type1 font program (raw PFA or PFB bytes, as found in /FontFile).
 * Returns NULL on failure. Caller owns the returned object (free with
 * npdf_type1_destroy). */
npdf_type1* _Nullable _Owned npdf_type1_load(const uint8_t* data,
                                            size_t size);

void npdf_type1_destroy(npdf_type1* t1);
size_t npdf_type1_memory_size(const npdf_type1* t1);

/* Map a character code to its glyph name via the font's Encoding.
 * Returns 1 and sets *name (borrowed pointer, valid until t1 destroyed) on
 * success, 0 if the code is unmapped (> .notdef). */
int npdf_type1_glyph_name(const npdf_type1* t1, int code,
                          const char* _Unchecked *name);

/* Glyph name of a code in Adobe StandardEncoding, NULL if it has none. */
const char *_Nullable _Static __null_terminated npdf_type1_standard_name(int code);

/* Override one code-to-name mapping (used for a PDF font dictionary's
 * /Encoding /Differences). The name is copied. */
int npdf_type1_set_glyph_name(npdf_type1* t1, int code, const char* name);

/* First FontMatrix scale, normally 0.001 for a 1000-unit em. */
double npdf_type1_font_scale(const npdf_type1* t1);

/* Produce the outline for a glyph name (e.g. "A", "space"). Returns 0 on
 * success. The outline's pts/ends are owned by the caller and must be freed
 * with npdf_t1_outline_free. */
int npdf_type1_glyph_outline(const npdf_type1* t1,
                             const char *_Nullable _Unchecked name,
                             npdf_t1_outline* out);
int npdf_type1_glyph_outline_for_code(const npdf_type1* t1, int code,
                                      npdf_t1_outline* out);

void npdf_t1_outline_free(npdf_t1_outline* out);

/* Rasterize a glyph outline into an 8-bit alpha bitmap (0..255 coverage),
 * mirroring stb_truetype's box + bitmap convention so the renderer can
 * composite it identically to TrueType glyphs. `s` is the pixel-per-fontunit
 * scale (may be negative to flip Y). Caller supplies bw*bh buffer. */
__unsafe void npdf_t1_rasterize(const npdf_t1_outline* out, double s,
                                int* gx0, int* gy0, int* gx1, int* gy1,
                                uint8_t* _Nullable __counted_by_or_null(buf_size) buf,
                                size_t buf_size, int bw, int bh);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_TYPE1_H */
