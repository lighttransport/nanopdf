/* SPDX-License-Identifier: Apache-2.0
 * npdf-function.h — Pure C11 PDF Function objects.
 *
 * Implements the four PDF function types used as tint transforms
 * (Separation/DeviceN), lookup tables (Indexed) and shading color ramps:
 *   0 Sampled, 2 Exponential, 3 Stitching, 4 PostScript calculator.
 */
#ifndef NANOPDF_FUNCTION_H_
#define NANOPDF_FUNCTION_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-object.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct npdf_document npdf_document;
typedef struct npdf_function npdf_function;

/* Parse a function object (stream or dict). Returns NULL on failure.
 * The returned object is owned by the caller (npdf_function_destroy). */
npdf_function *_Nullable _Owned npdf_function_parse(npdf_document *_Nullable doc,
                                            const npdf_value *fn);

void npdf_function_destroy(npdf_function *_Owned fn);

/* Number of input / output components. */
int npdf_function_input_count(const npdf_function *fn);
int npdf_function_output_count(const npdf_function *fn);

/* Evaluate: `in` has n_in values, `out` receives n_out values. */
void npdf_function_eval(const npdf_function *fn, const double *in, double *out);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_FUNCTION_H_ */
