/* SPDX-License-Identifier: Apache-2.0
 * npdf-color-profile.h — ICC profiles as the source of colors: gray, RGB and
 * CMYK, by curves and matrix or by the tables of versions 2 and 4.
 */
#ifndef NPDF_COLOR_PROFILE_H_
#define NPDF_COLOR_PROFILE_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct npdf_color_profile npdf_color_profile;

/* Read a profile for colors with `components` (1, 3 or 4). NULL if it cannot be
 * used, or if gray or RGB colors look the same without it. */
npdf_color_profile *_Owned _Nullable npdf_color_profile_load(
    const uint8_t *__counted_by(size) data, size_t size, int components);
void npdf_color_profile_destroy(npdf_color_profile *_Owned _Nullable profile);

/* Components in 0..1 to sRGB, relative to the white of the paper and with the
 * darkest color made black. */
void npdf_color_profile_to_rgb(const npdf_color_profile *profile,
                               const double *__counted_by(count) components, int count,
                               double *r, double *g, double *b);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_COLOR_PROFILE_H_ */
