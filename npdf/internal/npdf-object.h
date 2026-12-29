/* SPDX-License-Identifier: Apache-2.0
 * npdf-object.h — Pure C11 PDF object model (tagged union)
 *
 * This is the C11 replacement for the polymorphic `Value` class in the C++
 * core (src/nanopdf.hh). Every PDF object type maps to one member of the
 * `npdf_value` union, tagged by `kind`.
 *
 * Ownership model: a npdf_value owns everything reachable from it. Callers
 * must call npdf_value_destroy() exactly once on every value they own.
 * `npdf_value_move()` transfers ownership and zeroes the source. Inserting a
 * value into an array/dict MOVES it (deep copies are never made implicitly).
 */
#ifndef NANOPDF_OBJECT_H_
#define NANOPDF_OBJECT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  NPDF_VALUE_UNDEFINED = 0,
  NPDF_VALUE_NULL,
  NPDF_VALUE_BOOL,
  NPDF_VALUE_NUMBER, /* integer vs real distinguished by `is_integer` */
  NPDF_VALUE_STRING,
  NPDF_VALUE_NAME,
  NPDF_VALUE_ARRAY,
  NPDF_VALUE_DICT,
  NPDF_VALUE_STREAM,
  NPDF_VALUE_REFERENCE,
  NPDF_VALUE_KIND_COUNT
} npdf_value_kind;

typedef struct npdf_value npdf_value;
typedef struct npdf_dict_entry npdf_dict_entry;

typedef struct {
  size_t capacity;
  npdf_dict_entry *_Nullable _Owned __counted_by_or_null(capacity) entries;
  size_t count;
} npdf_dict;

struct npdf_value {
  npdf_value_kind kind;
  int is_integer; /* NPDF_VALUE_NUMBER: 1 => `as.integer` valid, 0 => `as.real` */
  /* Indirect object identity when this value was parsed from "N G obj".
   * Mirrors the C++ Value::ref_object_number/ref_generation_number. */
  uint32_t object_number;
  uint16_t generation;
  uint16_t flags;
  /* Safe-C: no union with owning pointers; inactive members are left zeroed. */
  int64_t integer;
  double real;
  int boolean;
  struct {
    size_t alloc_size;
    uint8_t *_Nullable _Owned __counted_by_or_null(alloc_size) data;
    size_t size; /* owned (manual), NUL-terminated */
  } str; /* STRING */
  char *_Nullable _Owned __null_terminated name; /* owned */
  struct {
    size_t capacity;
    npdf_value *_Nullable _Owned __counted_by_or_null(capacity) items;
    size_t count;
  } array;
  npdf_dict dict; /* DICT */
  struct {
    uint8_t *_Nullable _Unchecked __counted_by(size) data; /* owned (manual) raw stream bytes */
    size_t size;
    npdf_value *_Nullable _Owned dict; /* owned, kind == NPDF_VALUE_DICT */
  } stream; /* STREAM */
  struct {
    uint32_t object_number;
    uint16_t generation;
  } ref; /* REFERENCE */
};

#define NPDF_VALUE_FLAG_BORROWED_STREAM_DATA 0x0001u

struct npdf_dict_entry {
  char *_Nullable _Owned __null_terminated key;       /* owned */
  uint32_t key_hash; /* cached hash; strcmp is only needed on collisions */
  npdf_value value; /* owned */
};

/* --- lifecycle --- */

void npdf_value_init(npdf_value *_Empties v);
void npdf_value_destroy(npdf_value *_Empties v);
/* Move ownership from src to dst; src is left empty. */
void npdf_value_move(npdf_value *dst, npdf_value *_Empties src);
/* Deep copy src into dst (dst must be uninitialized/empty). Returns 1 on
 * success, 0 on OOM. */
int npdf_value_copy(npdf_value *dst, const npdf_value *src);

/* --- setters (initialize a value) --- */

void npdf_value_set_null(npdf_value *v);
void npdf_value_set_bool(npdf_value *v, int b);
void npdf_value_set_integer(npdf_value *v, int64_t i);
void npdf_value_set_real(npdf_value *v, double d);
/* Sets a number value. is_integer selects integer vs real storage. */
void npdf_value_set_number(npdf_value *v, double d, int is_integer);
int npdf_value_set_string(npdf_value *v, const uint8_t *__counted_by_or_null(size) data, size_t size);
int npdf_value_set_string_literal(npdf_value *v, const char *__null_terminated _Noescape str);
int npdf_value_set_name(npdf_value *v, const char *__null_terminated _Noescape name);
/* Transfer an already-allocated NUL-terminated name into `v`. On failure the
 * caller retains ownership. */
int npdf_value_set_name_owned(npdf_value *v, char *_Nullable _Owned __null_terminated name);
/* Sets v to an ARRAY; `capacity` is a hint (0 = default). */
void npdf_value_set_array(npdf_value *v);
void npdf_value_set_dict(npdf_value *v);
/* Sets v to a STREAM. Moves `dict` (must be a DICT value, may be NULL) into
 * the stream and takes ownership of `data` (may be NULL). */
void npdf_value_set_stream(npdf_value *v, npdf_value *_Nullable dict, uint8_t *_Nullable _Owned data,
                           size_t size);
void npdf_value_set_reference(npdf_value *v, uint32_t object_number,
                              uint16_t generation);

/* --- array operations (v must be an ARRAY) --- */

/* Push `item` (moved) onto the array. Returns 1 on success. */
int npdf_value_array_push(npdf_value *v, npdf_value *item);
npdf_value *_Nullable npdf_value_array_get(npdf_value *v, size_t index);
const npdf_value *_Nullable npdf_value_array_get_const(const npdf_value *v, size_t index);
size_t npdf_value_array_length(const npdf_value *v);

/* --- dictionary operations (v must be a DICT) --- */

/* Insert or overwrite `key` with `value` (moved). Key is copied. Returns 1 on
 * success. */
int npdf_value_dict_set(npdf_value *v, const char *__null_terminated _Noescape key, npdf_value *value);
/* Insert or overwrite using a caller-owned key. On success, ownership of
 * `key` and `value` moves into `v` (a duplicate key is freed after its value
 * is replaced). On failure both remain caller-owned. */
int npdf_value_dict_set_owned(npdf_value *v, char *_Owned __null_terminated key, npdf_value *value);
/* Append a caller-owned key known not to exist in the dictionary. On success,
 * ownership of both `key` and `value` moves into `v`; on failure both remain
 * caller-owned. Intended for parsers that maintain their own duplicate index. */
int npdf_value_dict_append_owned(npdf_value *v, char *_Owned __null_terminated key,
                                 npdf_value *value);
npdf_value *_Nullable npdf_value_dict_get(npdf_value *v, const char *__null_terminated key);
const npdf_value *_Nullable npdf_value_dict_get_const(const npdf_value *v,
                                            const char *__null_terminated _Noescape key);
size_t npdf_value_dict_length(const npdf_value *v);
const npdf_dict_entry *_Nullable __bidi_indexable npdf_value_dict_entries(
    const npdf_value *v);

/* --- number accessors --- */

int64_t npdf_value_as_integer(const npdf_value *v);
double npdf_value_as_real(const npdf_value *v);

/* --- helpers --- */

/* String bytes (for STRING values). NULL-terminated, valid size. */
const uint8_t *_Nullable npdf_value_string_data(const npdf_value *v);
const uint8_t *_Nullable __counted_by_or_null(*out_size)
npdf_value_string_bytes(const npdf_value *v, size_t *out_size);
size_t npdf_value_string_size(const npdf_value *v);
const char *_Nullable __null_terminated npdf_value_name(const npdf_value *v);

/* Stream raw bytes / length / dictionary. */
const uint8_t *_Nullable npdf_value_stream_data(const npdf_value *v);
size_t npdf_value_stream_size(const npdf_value *v);
npdf_value *_Nullable npdf_value_stream_dict(npdf_value *v);
const npdf_value *_Nullable npdf_value_stream_dict_const(const npdf_value *v);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_OBJECT_H_ */
