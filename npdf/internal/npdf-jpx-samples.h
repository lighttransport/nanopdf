/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NPDF_JPX_SAMPLES_H_
#define NPDF_JPX_SAMPLES_H_
#include "npdf-object.h"

/* PDF /SMaskInData is meaningful for gray+alpha, RGB+alpha or CMYK+alpha.
 * Ignore invalid declarations rather than consuming a color component. */
static inline int npdf_jpx_alpha_mode(const npdf_value *dict, int channels) {
  if (channels != 2 && channels != 4 && channels != 5) return 0;
  const npdf_value *v = npdf_value_dict_get_const(dict, "SMaskInData");
  if (!v || v->kind != NPDF_VALUE_NUMBER) return 0;
  int64_t mode = npdf_value_as_integer(v);
  return mode == 1 || mode == 2 ? (int)mode : 0;
}

static inline uint8_t npdf_jpx_straight(uint8_t v, uint8_t alpha) {
  if (!alpha) return 0;
  if (v >= alpha) return 255;
  return (uint8_t)(((unsigned)v * 255u + alpha / 2u) / alpha);
}
#endif
