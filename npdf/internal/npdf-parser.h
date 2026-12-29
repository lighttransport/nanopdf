/* SPDX-License-Identifier: Apache-2.0
 * npdf-parser.h — Pure C11 PDF lexer/parser (position-based, no heap reader)
 *
 * Faithful port of the recursive-descent parser in src/nanopdf.cc.
 * The parser walks a contiguous byte buffer with an explicit position; there
 * is no buffered StreamReader — the input is the whole file or stream.
 */
#ifndef NANOPDF_PARSER_H_
#define NANOPDF_PARSER_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"
#include "npdf-object.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  const uint8_t *_Nullable _Unchecked __counted_by_or_null(size) data;
  size_t size;
  size_t pos;
  /* Recursion depth guard for nested arrays/dictionaries (DoS defense). */
  unsigned depth;
  /* Stream payloads may borrow `data` when its owner outlives parsed values. */
  int borrow_stream_data;
  size_t stream_start; /* where the data of the last stream parsed begins */
} npdf_parser;

#define NPDF_MAX_PARSE_DEPTH 64

void npdf_parser_init(npdf_parser *p, const uint8_t *__counted_by(size) data, size_t size);

/* Read one byte; returns 0 on EOF. */
int npdf_parser_read(npdf_parser *p, uint8_t *ch);
/* Peek one byte without advancing; returns 0 on EOF. */
int npdf_parser_peek(npdf_parser *p, uint8_t *ch);
const uint8_t *__bidi_indexable npdf_parser_bytes(const npdf_parser *p);
/* Rewind `n` bytes (must not underflow). */
void npdf_parser_unread(npdf_parser *p, size_t n);
int npdf_parser_eof(npdf_parser *p);

/* Read a uint32, skipping leading whitespace; stops at first non-digit.
 * Returns 1 if at least one digit was read. */
int npdf_parser_read_uint32_ws(npdf_parser *p, uint32_t *out);

/* Skip whitespace and %-comments. Returns 1 on success. */
int npdf_parser_skip_whitespace(npdf_parser *p);
/* Consume `keyword` bytes verbatim. Returns 1 if matched. */
int npdf_parser_consume_keyword(npdf_parser *p, const char *__null_terminated keyword);
/* Consume up to and including the next newline (as Parser::SkipUntilNewline). */
int npdf_parser_skip_until_newline(npdf_parser *p);

/* --- object grammar --- */

/* Parse any PDF object into `out` (owns result). */
int npdf_parse_object(npdf_parser *p, npdf_value *out);
/* Parse a dictionary body (after "<<"). `out` must be a DICT value. */
int npdf_parse_dictionary(npdf_parser *p, npdf_value *out);
/* Parse an array body (after "["). `out` must be an ARRAY value. */
int npdf_parse_array(npdf_parser *p, npdf_value *out);
typedef struct { char *_Nullable _Owned __null_terminated name; } npdf_name_out;
/* Parse a name (after "/"); returns malloc'd name via `out->name`. */
int npdf_parse_name(npdf_parser *p, npdf_name_out *out);
/* Parse a literal or hex string into `out` (kind STRING). */
int npdf_parse_string(npdf_parser *p, npdf_value *out);
/* Parse a number into `out` (kind NUMBER). */
int npdf_parse_number(npdf_parser *p, npdf_value *out);
/* Parse the same grammar directly into scalar fields. This is used by the
 * content-stream tokenizer to avoid constructing a temporary object. */
int npdf_parse_number_scalar(npdf_parser *p, double *value, int *is_integer,
                             int64_t *integer);
/* Parse "N G R" into `out` (kind REFERENCE). Caller restores pos on failure. */
int npdf_parse_reference(npdf_parser *p, npdf_value *out);
/* Parse stream data. `out` must be a DICT value; converted to STREAM. */
int npdf_parse_stream(npdf_parser *p, npdf_value *out);
/* Parse "N G obj ... endobj"; `out` owns the parsed object. */
int npdf_parse_indirect_object(npdf_parser *p, npdf_value *out);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_PARSER_H_ */
