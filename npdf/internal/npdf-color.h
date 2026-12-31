/* SPDX-License-Identifier: Apache-2.0
 * npdf-color.h — Pure C11 PDF color space resolution & conversion.
 *
 * Resolves a PDF color space object (name, inline array, or reference) into a
 * `npdf_color_space` and converts component values to 0..1 sRGB for the
 * software rasterizer. Covers DeviceGray/RGB/CMYK, CalGray, CalRGB, Lab,
 * Indexed, Separation, DeviceN and ICCBased (via its /Alternate space).
 */
#ifndef NANOPDF_COLOR_H_
#define NANOPDF_COLOR_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"
#include "npdf-object.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct npdf_document npdf_document;

typedef enum {
  NPDF_CS_GRAY = 0,
  NPDF_CS_RGB,
  NPDF_CS_CMYK,
  NPDF_CS_CALGRAY,
  NPDF_CS_CALRGB,
  NPDF_CS_LAB,
  NPDF_CS_INDEXED,
  NPDF_CS_SEPARATION,
  NPDF_CS_DEVICEN,
  NPDF_CS_ICCBASED,
  NPDF_CS_PATTERN,
  NPDF_CS_UNKNOWN
} npdf_cs_kind;

typedef struct npdf_color_space npdf_color_space;

struct npdf_color_space {
  npdf_cs_kind kind;
  int n_comps; /* components in THIS space */

  /* CalGray / CalRGB */
  double white_point[3];
  double black_point[3];
  double gamma[3]; /* CalGray: gamma[0]; CalRGB: 3 */
  double matrix[9];
  double lab_range[4]; /* amin, amax, bmin, bmax */

  /* Indexed */
  npdf_color_space *_Nullable _Owned indexed_base; /* owned (NULL = DeviceRGB) */
  int hival;
  size_t lookup_size;
  uint8_t *_Nullable _Owned __counted_by_or_null(lookup_size) lookup; /* owned, (hival+1)*base_n bytes */
  int base_n;

  /* Separation / DeviceN */
  npdf_color_space *_Nullable _Owned alt; /* owned alternate space */
  struct npdf_function *_Nullable _Owned tint; /* owned tint transform (NULL = identity) */
  int n_seps;

  /* ICCBased */
  npdf_color_space *_Nullable _Owned icc_alt; /* owned alternate */
  const struct npdf_color_profile *_Nullable _Unchecked profile; /* of the document; NULL: as icc_alt */
};

/* Resolve a color space object into an owned npdf_color_space. `resources`
 * (may be NULL) is consulted for named color spaces. Returns NULL on failure.
 * The caller owns the result and must free it with npdf_color_space_destroy. */
npdf_color_space *_Owned _Nullable npdf_color_resolve(npdf_document *_Nullable doc,
                                     const npdf_value *cs_obj,
                                     const npdf_value *_Nullable resources);

/* Convenience: resolve a standard name (DeviceGray/RGB/CMYK/Pattern). */
npdf_color_space *_Owned _Nullable npdf_color_resolve_name(npdf_document *_Nullable doc, const char *name);

void npdf_color_space_destroy(npdf_color_space *_Owned cs);

/* The profile in `stream` for colors with `components`, or NULL if it is of no
 * use or changes nothing. It belongs to the document. */
const struct npdf_color_profile *_Nullable _Unchecked npdf_document_color_profile(
    npdf_document *doc, const npdf_value *stream, int components);

/* DeviceCMYK, 0..1, to sRGB as printed ink looks. */
void npdf_cmyk_to_rgb(double c, double m, double y, double k, double *r, double *g, double *b);

/* Convert `n` component values in `cs` to 0..1 sRGB, written to *r,*g,*b. */
void npdf_color_to_rgb(const npdf_color_space *cs, const double *__counted_by(n) comps, int n,
                       double *r, double *g, double *b);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_COLOR_H */
