/* SPDX-License-Identifier: Apache-2.0
 * npdf-filter.h — Pure C11 PDF filter interface and simple filters
 */
#ifndef NANOPDF_FILTER_H_
#define NANOPDF_FILTER_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-flate.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Decode parameters extracted from PDF stream dictionary. */
typedef struct {
  int predictor;             /* 2 = TIFF horizontal diff, 10-15 = PNG row filters */
  int colors;                /* 1-32 */
  int bits_per_component;    /* 1-32 */
  int columns;               /* 1-65535 */
  int early_change;          /* LZW: 1 if early_change is set */
  /* CCITTFaxDecode */
  int k;
  int end_of_line;
  int encoded_byte_align;
  int end_of_block;
  int black_is_1;
  int rows;
  int damaged_rows_before_error;
  size_t expected_output_size; /* optional bounded Flate allocation hint */
  npdf_flate_context *flate_context; /* optional reusable decoder state */
} npdf_decode_params;

/* Result of decoding a stream. */
typedef struct {
  uint8_t *data;       /* decoded output (caller frees with npdf_free) */
  size_t length;       /* length of decoded output */
  int success;         /* 1 = success, 0 = error */
  const char *error;   /* error message (only when success == 0) */
} npdf_decode_result;

/* Free a decode result (caller must call this on every result). */
void npdf_free(npdf_decode_result *result);

/* --- Filter dispatch --- */

/* Decode a stream through one or more filters. filter_chain is a
 * NUL-terminated array of filter names (e.g. {"FlateDecode", "Predictor",
 * NULL}).  params supplies decode parameters. */
npdf_decode_result npdf_decode_filter(const uint8_t *input, size_t input_len,
                                      const char **filter_chain,
                                      const npdf_decode_params *params);

/* --- Individual filter implementations --- */

/* ASCII85Decode / A85 */
npdf_decode_result npdf_decode_ascii85(const uint8_t *data, size_t size,
                                       const npdf_decode_params *params);

/* ASCIIHexDecode / AHx */
npdf_decode_result npdf_decode_asciihex(const uint8_t *data, size_t size,
                                        const npdf_decode_params *params);

/* RunLengthDecode / RL */
npdf_decode_result npdf_decode_runlength(const uint8_t *data, size_t size,
                                         const npdf_decode_params *params);

/* LZWDecode / LZW */
npdf_decode_result npdf_decode_lzw(const uint8_t *data, size_t size,
                                   const npdf_decode_params *params);

/* FlateDecode / Fl */
npdf_decode_result npdf_decode_flate(const uint8_t *data, size_t size,
                                     const npdf_decode_params *params);

/* PNG predictor (filter 10-15) */
npdf_decode_result npdf_decode_predictor_png(const uint8_t *data, size_t size,
                                             const npdf_decode_params *params);

/* TIFF predictor (filter 2) */
npdf_decode_result npdf_decode_predictor_tiff(const uint8_t *data, size_t size,
                                              const npdf_decode_params *params);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_FILTER_H_ */
