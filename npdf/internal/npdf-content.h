/* SPDX-License-Identifier: Apache-2.0
 * npdf-content.h — Pure C11 PDF content stream tokenizer
 *
 * Tokenizes a decoded content stream into numbers, names, strings, arrays
 * (of numbers and strings) and operators, following the PDF content stream
 * syntax (ISO 32000-1 §7.8.2). Built on top of npdf_parser.
 */
#ifndef NANOPDF_CONTENT_H_
#define NANOPDF_CONTENT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"
#include "npdf-parser.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  NPDF_CTOK_EOF = 0,
  NPDF_CTOK_NUMBER, /* number: use `number` (or `integer` when is_integer) */
  NPDF_CTOK_NAME,   /* decoded, NUL-terminated name */
  NPDF_CTOK_STRING, /* raw bytes, owned */
  NPDF_CTOK_ARRAY,  /* array of numbers and strings, owned */
  NPDF_CTOK_DICT,   /* dictionary (marked-content properties); consumed, no
                     * payload — the text state machine ignores its contents */
  NPDF_CTOK_OPERATOR /* keyword (BT, Tj, ...) */
} npdf_ctok_kind;

typedef struct {
  npdf_ctok_kind kind;
  double number;
  size_t str_len;
  uint8_t *_Owned _Nullable __counted_by_or_null(str_len) str;
} npdf_content_element;

typedef struct {
  npdf_ctok_kind kind;
  double number;
  int is_integer;
  int64_t integer;
  char *_Nullable _Unchecked __null_terminated name; /* NAME; normally points to the inline buffer below */
  char name_inline[64];
  int name_owned;
  /* STRING raw bytes */
  size_t str_len;
  uint8_t *_Owned _Nullable __counted_by_or_null(str_len) str;
  /* ARRAY elements (owned; string payloads are owned individually). */
  size_t elem_cap;
  npdf_content_element *_Owned _Nullable __counted_by_or_null(elem_cap) elements;
  size_t elem_count;
  const char *_Nullable _Unchecked op; /* OPERATOR text, NUL-terminated view into the input */
  size_t op_len;
  const uint8_t *_Nullable _Unchecked dict_data; /* borrowed, includes << >> */
  size_t dict_size;
} npdf_content_token;

void npdf_content_token_destroy(npdf_content_token *_Empties t);

/* Read the next token from `p`. Returns 1 on success, 0 on error/EOF.
 * On EOF the token kind is NPDF_CTOK_EOF. */
int npdf_content_next(npdf_parser *p, npdf_content_token *out);

/* Read an inline image, after its BI operator, up to and including EI. On
 * success `out` is a stream value like an image XObject's, with abbreviated
 * keys, filters and color spaces spelled out. On failure `out` is empty; `p`
 * has still moved past the image as far as it could be recognized. */
int npdf_content_inline_image(npdf_parser *p, npdf_value *out);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_CONTENT_H_ */
