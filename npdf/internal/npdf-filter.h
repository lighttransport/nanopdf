/* SPDX-License-Identifier: Apache-2.0
 * npdf-filter.h — Pure C11 PDF filter interface and simple filters
 */
#ifndef NANOPDF_FILTER_H_
#define NANOPDF_FILTER_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"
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
  npdf_flate_context *_Nullable _Unchecked flate_context; /* optional reusable decoder state */
  /* JBIG2Decode: decoded /JBIG2Globals bytes, borrowed for the decode call. */
  const uint8_t *_Nullable _Unchecked jbig2_globals;
  size_t jbig2_globals_size;
} npdf_decode_params;

/* Result of decoding a stream. */
typedef struct {
  uint8_t *_Owned _Nullable __counted_by_or_null(length) data; /* decoded output (caller frees with npdf_free) */
  size_t length;               /* length of decoded output */
  int success;                 /* 1 = success, 0 = error */
  const char *_Nullable _Unchecked error; /* static string (only when success == 0) */
} npdf_decode_result;

/* Free a decode result (caller must call this on every result). */
void npdf_free(npdf_decode_result *result);

/* --- Filter dispatch --- */

/* Decode a stream through one or more filters. filter_chain is a
 * NUL-terminated array of filter names (e.g. {"FlateDecode", "Predictor",
 * NULL}).  params supplies decode parameters. */
typedef struct {
  const char *_Nullable _Unchecked names[16];
  size_t count;
} npdf_filter_chain;

int npdf_decode_filter(const uint8_t *__counted_by(input_len) input,
                       size_t input_len,
                       const npdf_filter_chain *_Nullable filter_chain,
                       const npdf_decode_params *_Nullable params,
                       npdf_decode_result *out);

/* --- Individual filter implementations --- */

/* ASCII85Decode / A85 */
int npdf_decode_ascii85(const uint8_t *__counted_by(size) data, size_t size,
                                       const npdf_decode_params *_Nullable params, npdf_decode_result *out);

/* ASCIIHexDecode / AHx */
int npdf_decode_asciihex(const uint8_t *__counted_by(size) data, size_t size,
                                        const npdf_decode_params *_Nullable params, npdf_decode_result *out);

/* RunLengthDecode / RL */
int npdf_decode_runlength(const uint8_t *__counted_by(size) data, size_t size,
                                         const npdf_decode_params *_Nullable params, npdf_decode_result *out);

/* LZWDecode / LZW */
int npdf_decode_lzw(const uint8_t *__counted_by(size) data, size_t size,
                                   const npdf_decode_params *_Nullable params, npdf_decode_result *out);

/* FlateDecode / Fl */
int npdf_decode_flate(const uint8_t *__counted_by(size) data, size_t size,
                                     const npdf_decode_params *_Nullable params, npdf_decode_result *out);

/* PNG predictor (filter 10-15) */
int npdf_decode_predictor_png(const uint8_t *__counted_by(size) data, size_t size,
                                             const npdf_decode_params *_Nullable params, npdf_decode_result *out);

/* TIFF predictor (filter 2) */
int npdf_decode_predictor_tiff(const uint8_t *__counted_by(size) data, size_t size,
                                              const npdf_decode_params *_Nullable params, npdf_decode_result *out);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_FILTER_H_ */
