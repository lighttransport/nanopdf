/* SPDX-License-Identifier: Apache-2.0
 * npdf-icc.h — an sRGB profile for output intents
 */
#ifndef NPDF_ICC_H_
#define NPDF_ICC_H_

#include "npdf-text-util.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Append an ICC version 2 display profile for sRGB. Returns 0 if out of
 * memory. */
int npdf_icc_srgb(npdf_buffer *out);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_ICC_H_ */
