/* SPDX-License-Identifier: Apache-2.0
 * npdf-object — Pure C11 PDF object model implementation
 */
#include "npdf-object.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"
#include "npdf-text-util.h"

/* Checked views of the counted value-tree arrays (bounds = capacity). */
static npdf_value *_Nullable __bidi_indexable npdf_array_items(npdf_value *v) {
  return v->array.items;
}
static const npdf_value *_Nullable __bidi_indexable npdf_array_items_const(const npdf_value *v) {
  return v->array.items;
}
static npdf_dict_entry *_Nullable __bidi_indexable npdf_dict_entries_ptr(npdf_value *v) {
  return v->dict.entries;
}
static const npdf_dict_entry *_Nullable __bidi_indexable npdf_dict_entries_const_ptr(const npdf_value *v) {
  return v->dict.entries;
}

static uint32_t npdf_dict_key_hash(const char *__null_terminated key) {
  uint32_t hash = 2166136261u;
  const unsigned char *p = (const unsigned char *)key;
  while (*p) {
    hash ^= *p++;
    hash *= 16777619u;
  }
  return hash;
}

__unsafe static int npdf_dict_reserve(npdf_dict *d, size_t extra) {
  size_t need;
  if (!npdf_size_add(d->count, extra, &need)) {
    return 0;
  }
  if (need <= d->capacity) {
    return 1;
  }
  size_t new_cap = d->capacity ? d->capacity : 8;
  while (new_cap < need) {
    size_t grown;
    /* Large PDF resource dictionaries can contain many thousands of entries.
     * Doubling them leaves almost a second copy's worth of unused npdf_value
     * slots at peak. Above 64 entries, 1.5x growth keeps append amortized while
     * substantially reducing WASM heap pressure. */
    size_t increment = new_cap >= 64 ? new_cap / 2 : new_cap;
    if (!npdf_size_add(new_cap, increment, &grown)) {
      return 0;
    }
    new_cap = grown;
  }
  size_t bytes;
  if (!npdf_size_mul(new_cap, sizeof(npdf_dict_entry), &bytes)) {
    return 0;
  }
  npdf_dict_entry *tmp = (npdf_dict_entry *)calloc(new_cap, sizeof(npdf_dict_entry));
  if (!tmp) {
    return 0;
  }
  if (d->entries && d->count > 0) {
    size_t copy_bytes = d->count * sizeof(npdf_dict_entry);
    npdf_memcpy_bytes(npdf_mut_chars_view(tmp, copy_bytes),
           npdf_chars_view(d->entries, copy_bytes), copy_bytes);
  }
  free(d->entries);
  d->entries = tmp;
  d->capacity = new_cap;
  return 1;
}

/* Nesting cap for value copy/destroy recursion. The parser already limits
 * parsed nesting to NPDF_MAX_PARSE_DEPTH; this is defense-in-depth so
 * programmatically-built values cannot overflow the C stack. */
#define NPDF_MAX_VALUE_DEPTH 256

__unsafe static void npdf_value_destroy_impl(npdf_value *_Empties v, int depth) {
  switch (v->kind) {
    case NPDF_VALUE_STRING:
      free(v->str.data);
      v->str.alloc_size = 0;
      v->str.data = NULL;
      v->str.size = 0;
      break;
    case NPDF_VALUE_NAME:
      free(v->name);
      v->name = NULL;
      break;
    case NPDF_VALUE_ARRAY:
      if (v->array.items) {
        if (depth < NPDF_MAX_VALUE_DEPTH) {
          for (size_t i = 0; i < v->array.count; ++i) {
            npdf_value_destroy_impl(&npdf_array_items(v)[i], depth + 1);
          }
        }
        free(_Take(v->array.items));
      }
      v->array.count = 0;
      v->array.capacity = 0;
      v->array.items = NULL;
      break;
    case NPDF_VALUE_DICT:
      if (v->dict.entries) {
        if (depth < NPDF_MAX_VALUE_DEPTH) {
          for (size_t i = 0; i < v->dict.count; ++i) {
            free(npdf_dict_entries_ptr(v)[i].key);
            npdf_value_destroy_impl(&npdf_dict_entries_ptr(v)[i].value, depth + 1);
          }
        }
        free(_Take(v->dict.entries));
      }
      v->dict.count = 0;
      v->dict.capacity = 0;
      v->dict.entries = NULL;
      break;
    case NPDF_VALUE_STREAM:
      if (v->stream.dict) {
        npdf_value_destroy_impl(v->stream.dict, depth + 1);
        free(v->stream.dict);
      }
      v->stream.dict = NULL;
      if (!(v->flags & NPDF_VALUE_FLAG_BORROWED_STREAM_DATA)) {
        free(v->stream.data);
      }
      v->stream.data = NULL;
      v->stream.size = 0;
      break;
    default:
      break;
  }
  v->flags = 0;
}

/* Overwrites whatever *v holds (possibly uninitialized memory): the one place
 * an npdf_value is made empty without being destroyed. */
__unsafe void npdf_value_init(npdf_value *_Empties v) {
  v->kind = NPDF_VALUE_UNDEFINED;
  v->is_integer = 0;
  v->object_number = 0;
  v->generation = 0;
  v->flags = 0;
  v->integer = 0;
  v->real = 0.0;
  v->boolean = 0;
  v->str.alloc_size = 0;
  v->str.data = NULL;
  v->str.size = 0;
  v->name = NULL;
  v->array.count = 0;
  v->array.capacity = 0;
  v->array.items = NULL;
  v->dict.count = 0;
  v->dict.capacity = 0;
  v->dict.entries = NULL;
  v->stream.dict = NULL;
  v->stream.data = NULL;
  v->stream.size = 0;
  v->ref.object_number = 0;
  v->ref.generation = 0;
}

__unsafe void npdf_value_destroy(npdf_value *_Empties v) {
  if (v) {
    npdf_value_destroy_impl(v, 0);
    npdf_value_init(v);
  }
}

/* Clear any owned payload without resetting the caller's stack frame. */
static void npdf_value_destroy_payload(npdf_value *_Empties v) {
  npdf_value_destroy_impl(v, 0);
}

static int npdf_value_copy_impl(npdf_value *dst, const npdf_value *src, int depth);

__unsafe void npdf_value_move(npdf_value *dst, npdf_value *_Empties src) {
  *dst = *src;
  npdf_memset_bytes(src, 0, sizeof(*src));
  src->kind = NPDF_VALUE_UNDEFINED;
}

__unsafe static int npdf_value_copy_payload(npdf_value *dst, const npdf_value *src,
                                    int depth) {
  switch (src->kind) {
    case NPDF_VALUE_STRING:
      if (!npdf_value_set_string(dst, src->str.data, src->str.size)) {
        return 0;
      }
      break;
    case NPDF_VALUE_NAME: {
      char *name = (char *)malloc(strlen(src->name) + 1);
      if (!name) {
        return 0;
      }
      strcpy(name, src->name);
      dst->name = name;
      break;
    }
    case NPDF_VALUE_ARRAY: {
      npdf_value_set_array(dst);
      if (src->array.count > 0) {
        size_t bytes;
        if (!npdf_size_mul(src->array.count, sizeof(npdf_value), &bytes)) {
          return 0;
        }
        npdf_value *_Owned _Nullable items = calloc(1, bytes);
        if (!items) {
          return 0;
        }
        if (dst->array.items) free(_Take(dst->array.items));
        dst->array.capacity = src->array.count;
        dst->array.items = items;
        for (size_t i = 0; i < src->array.count; ++i) {
          npdf_value_init(&npdf_array_items(dst)[i]);
          if (!npdf_value_copy_impl(&npdf_array_items(dst)[i], &npdf_array_items_const(src)[i],
                                    depth + 1)) {
            return 0;
          }
        }
        dst->array.count = src->array.count;
      }
      break;
    }
    case NPDF_VALUE_DICT: {
      npdf_value_set_dict(dst);
      if (!npdf_dict_reserve(&dst->dict, src->dict.count)) {
        return 0;
      }
      for (size_t i = 0; i < src->dict.count; ++i) {
        const npdf_dict_entry *e = &npdf_dict_entries_const_ptr(src)[i];
        npdf_dict_entry *de = &npdf_dict_entries_ptr(dst)[dst->dict.count];
        size_t klen = strlen(e->key);
        de->key = (char *)malloc(klen + 1);
        if (!de->key) {
          return 0;
        }
        npdf_memcpy_bytes((void *)de->key, (const void *)e->key, klen + 1);
        de->key_hash = e->key_hash;
        npdf_value_init(&de->value);
        if (!npdf_value_copy_impl(&de->value, &e->value, depth + 1)) {
          return 0;
        }
        dst->dict.count++;
      }
      break;
    }
    case NPDF_VALUE_STREAM: {
      npdf_value *dict_copy = NULL;
      if (src->stream.dict) {
        dict_copy = (npdf_value *)malloc(sizeof(npdf_value));
        if (!dict_copy) {
          return 0;
        }
        npdf_value_init(dict_copy);
        if (!npdf_value_copy_impl(dict_copy, src->stream.dict, depth + 1)) {
          npdf_value_destroy(dict_copy);
          free(dict_copy);
          return 0;
        }
      }
      uint8_t *data = NULL;
      if (src->stream.size > 0) {
        data = (uint8_t *)malloc(src->stream.size);
        if (!data) {
          if (dict_copy) {
            npdf_value_destroy(dict_copy);
            free(dict_copy);
          }
          return 0;
        }
        npdf_memcpy_bytes(data, src->stream.data, src->stream.size);
      }
      npdf_value_set_stream(dst, dict_copy, data, src->stream.size);
      /* set_stream moves dict_copy's contents into its own heap allocation;
       * the original dict_copy struct is now empty and must be freed. */
      free(dict_copy);
      break;
    }
    default:
      break;
  }
  return 1;
}

static int npdf_value_copy_impl(npdf_value *dst, const npdf_value *src,
                                  int depth) {
  if (depth >= NPDF_MAX_VALUE_DEPTH) {
    return 0;
  }
  npdf_value_init(dst);
  dst->kind = src->kind;
  dst->is_integer = src->is_integer;
  dst->object_number = src->object_number;
  dst->generation = src->generation;
  switch (src->kind) {
    case NPDF_VALUE_BOOL:
      dst->boolean = src->boolean;
      return 1;
    case NPDF_VALUE_NUMBER:
      dst->integer = src->integer;
      dst->real = src->real;
      return 1;
    case NPDF_VALUE_REFERENCE:
      dst->ref = src->ref;
      return 1;
    default:
      break;
  }
  int ok = npdf_value_copy_payload(dst, src, depth);
  dst->object_number = src->object_number;
  dst->generation = src->generation;
  return ok;
}

int npdf_value_copy(npdf_value *dst, const npdf_value *src) {
  return npdf_value_copy_impl(dst, src, 0);
}

void npdf_value_set_null(npdf_value *v) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_NULL;
  v->is_integer = 0;
}

void npdf_value_set_bool(npdf_value *v, int b) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_BOOL;
  v->is_integer = 0;
  v->boolean = b ? 1 : 0;
}

void npdf_value_set_integer(npdf_value *v, int64_t i) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_NUMBER;
  v->is_integer = 1;
  v->integer = i;
}

void npdf_value_set_real(npdf_value *v, double d) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_NUMBER;
  v->is_integer = 0;
  v->real = d;
}

void npdf_value_set_number(npdf_value *v, double d, int is_integer) {
  if (is_integer) {
    int64_t iv;
    if (!npdf_double_to_int64(d, &iv)) {
      iv = (d < 0.0) ? INT64_MIN : INT64_MAX;
    }
    npdf_value_set_integer(v, iv);
  } else {
    npdf_value_set_real(v, d);
  }
}

int npdf_value_set_string(npdf_value *v, const uint8_t *__counted_by_or_null(size) data, size_t size) {
  npdf_value_destroy_payload(v);
  uint8_t *storage = (uint8_t *)malloc(size + 1);
  if (!storage) {
    v->kind = NPDF_VALUE_UNDEFINED;
    return 0;
  }
  v->str.alloc_size = size + 1;
  v->str.data = storage;
  v->str.size = size;
  if (size > 0 && data) {
    for (size_t i = 0; i < size; ++i) v->str.data[i] = data[i];
  }
  v->str.data[size] = '\0';
  v->kind = NPDF_VALUE_STRING;
  v->is_integer = 0;
  return 1;
}

int npdf_value_set_string_literal(npdf_value *v, const char *__null_terminated _Noescape str) {
  size_t n = strlen(str);
  return npdf_value_set_string(
      v, npdf_bytes_view((const void * _Unchecked)str, n), n);
}

int npdf_value_set_name(npdf_value *v, const char *__null_terminated _Noescape name) {
  npdf_value_destroy_payload(v);
  char *_Owned _Nullable __null_terminated copy = npdf_strdup(name);
  if (!copy) {
    v->kind = NPDF_VALUE_UNDEFINED;
    return 0;
  }
  v->name = _Take(copy);
  v->kind = NPDF_VALUE_NAME;
  v->is_integer = 0;
  return 1;
}

int npdf_value_set_name_owned(npdf_value *v, char *_Nullable _Owned __null_terminated name) {
  if (!v || !name) { free(name); return 0; }
  npdf_value_destroy_payload(v);
  v->name = name;
  v->kind = NPDF_VALUE_NAME;
  v->is_integer = 0;
  return 1;
}

void npdf_value_set_array(npdf_value *v) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_ARRAY;
  v->is_integer = 0;
  v->array.count = 0;
  v->array.capacity = 0;
  v->array.items = NULL;
}

void npdf_value_set_dict(npdf_value *v) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_DICT;
  v->is_integer = 0;
  v->dict.count = 0;
  v->dict.capacity = 0;
  v->dict.entries = NULL;
}

__unsafe void npdf_value_set_stream(npdf_value *v, npdf_value *_Nullable dict, uint8_t *_Nullable _Owned data,
                           size_t size) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_STREAM;
  v->is_integer = 0;
  v->stream.dict = NULL;
  if (dict && dict->kind == NPDF_VALUE_DICT) {
    npdf_value *d = (npdf_value *)malloc(sizeof(npdf_value));
    if (d) {
      npdf_value_init(d);
      npdf_value_move(d, dict);
      v->stream.dict = d;
    } else {
      /* Ownership of *dict is being transferred; consume it so the caller's
       * dict_val never leaks on OOM. */
      npdf_value_destroy(dict);
    }
  }
  uint8_t *__bidi_indexable data_view = NPDF_VIEW(uint8_t *, data, size);
  v->stream.size = size;
  v->stream.data = data_view;
}

void npdf_value_set_reference(npdf_value *v, uint32_t object_number,
                              uint16_t generation) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_REFERENCE;
  v->is_integer = 0;
  v->ref.object_number = object_number;
  v->ref.generation = generation;
}

__unsafe int npdf_value_array_push(npdf_value *v, npdf_value *item) {
  if (v->kind != NPDF_VALUE_ARRAY) {
    return 0;
  }
  if (v->array.count >= v->array.capacity) {
    size_t new_cap = v->array.capacity ? v->array.capacity * 2 : 8;
    size_t bytes;
    if (new_cap < v->array.capacity || /* capacity doubling overflow */
        !npdf_size_mul(new_cap, sizeof(npdf_value), &bytes)) {
      return 0;
    }
    npdf_value *tmp = (npdf_value *)realloc(v->array.items, bytes);
    if (!tmp) {
      return 0;
    }
    v->array.items = tmp;
    v->array.capacity = new_cap;
  }
  npdf_value *slot = &npdf_array_items(v)[v->array.count];
  npdf_value_init(slot);
  npdf_value_move(slot, item);
  v->array.count++;
  return 1;
}

npdf_value *_Nullable npdf_value_array_get(npdf_value *v, size_t index) {
  if (v->kind != NPDF_VALUE_ARRAY || index >= v->array.count) {
    return NULL;
  }
  npdf_value *_Nullable __bidi_indexable items = npdf_array_items(v);
  if (!items) return NULL;
  return &items[index];
}

const npdf_value *_Nullable npdf_value_array_get_const(const npdf_value *v, size_t index) {
  if (v->kind != NPDF_VALUE_ARRAY || index >= v->array.count) {
    return NULL;
  }
  const npdf_value *_Nullable __bidi_indexable items = npdf_array_items_const(v);
  if (!items) return NULL;
  return &items[index];
}

size_t npdf_value_array_length(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_ARRAY) {
    return 0;
  }
  return v->array.count;
}

int npdf_value_dict_set(npdf_value *v, const char *__null_terminated _Noescape key, npdf_value *value) {
  if (v->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  uint32_t key_hash = npdf_dict_key_hash(key);
  npdf_dict_entry *_Nullable __bidi_indexable entries = npdf_dict_entries_ptr(v);
  if (entries) {
    for (size_t i = 0; i < v->dict.count; ++i) {
      npdf_dict_entry *e = &entries[i];
      int match = 0;
      { match = (e->key && strcmp(e->key, key) == 0); }
      if (e->key_hash == key_hash && match) {
        npdf_value_destroy(&e->value);
        npdf_value_move(&e->value, value);
        return 1;
      }
    }
  }
  if (!npdf_dict_reserve(&v->dict, 1)) {
    return 0;
  }
  entries = npdf_dict_entries_ptr(v);
  if (!entries) return 0;
  npdf_dict_entry *e = &entries[v->dict.count];
  char *_Owned _Nullable __null_terminated copy = npdf_strdup(key);
  if (!copy) {
    return 0;
  }
  free(_Take(e->key));
  e->key = _Take(copy);
  e->key_hash = key_hash;
  npdf_value_init(&e->value);
  npdf_value_move(&e->value, value);
  v->dict.count++;
  return 1;
}

int npdf_value_dict_set_owned(npdf_value *v, char *_Owned __null_terminated key, npdf_value *value) {
  if (!v || v->kind != NPDF_VALUE_DICT || !key || !value) {
    if (key) free(key);
    return 0;
  }
  uint32_t key_hash = npdf_dict_key_hash(key);
  npdf_dict_entry *_Nullable __bidi_indexable entries = npdf_dict_entries_ptr(v);
  if (entries) {
    for (size_t i = 0; i < v->dict.count; ++i) {
      npdf_dict_entry *e = &entries[i];
      int match = 0;
      { match = (e->key && strcmp(e->key, key) == 0); }
      if (e->key_hash == key_hash && match) {
        npdf_value_destroy(&e->value);
        npdf_value_move(&e->value, value);
        free(key);
        return 1;
      }
    }
  }
  if (!npdf_dict_reserve(&v->dict, 1)) {
    free(key);
    return 0;
  }
  entries = npdf_dict_entries_ptr(v);
  if (!entries) {
    free(key);
    return 0;
  }
  npdf_dict_entry *e = &entries[v->dict.count];
  free(_Take(e->key));
  e->key = key;
  e->key_hash = key_hash;
  npdf_value_init(&e->value);
  npdf_value_move(&e->value, value);
  v->dict.count++;
  return 1;
}

int npdf_value_dict_append_owned(npdf_value *v, char *_Owned __null_terminated key,
                                 npdf_value *value) {
  if (!v || v->kind != NPDF_VALUE_DICT || !key || !value) {
    if (key) free(key);
    return 0;
  }
  if (!npdf_dict_reserve(&v->dict, 1)) {
    free(key);
    return 0;
  }
  npdf_dict_entry *__bidi_indexable entries = npdf_dict_entries_ptr(v);
  if (!entries) {
    free(key);
    return 0;
  }
  npdf_dict_entry *e = &entries[v->dict.count];
  const uint32_t key_hash = npdf_dict_key_hash(key);
  free(_Take(e->key));
  e->key = key;
  e->key_hash = key_hash;
  npdf_value_init(&e->value);
  npdf_value_move(&e->value, value);
  v->dict.count++;
  return 1;
}

npdf_value *_Nullable npdf_value_dict_get(npdf_value *v, const char *__null_terminated key) {
  if (v->kind != NPDF_VALUE_DICT) {
    return NULL;
  }
  uint32_t key_hash = npdf_dict_key_hash(key);
  npdf_dict_entry *_Nullable __bidi_indexable entries = npdf_dict_entries_ptr(v);
  if (!entries) return NULL;
  for (size_t i = 0; i < v->dict.count; ++i) {
    npdf_dict_entry *e = &entries[i];
    int match = 0;
    match = (e->key && strcmp(e->key, key) == 0);
    if (e->key_hash == key_hash && match) {
      return &e->value;
    }
  }
  return NULL;
}

const npdf_value *_Nullable npdf_value_dict_get_const(const npdf_value *v,
                                            const char *__null_terminated _Noescape key) {
  if (v->kind != NPDF_VALUE_DICT) {
    return NULL;
  }
  uint32_t key_hash = npdf_dict_key_hash(key);
  const npdf_dict_entry *_Nullable __bidi_indexable entries = npdf_dict_entries_const_ptr(v);
  if (!entries) return NULL;
  for (size_t i = 0; i < v->dict.count; ++i) {
    const npdf_dict_entry *e = &entries[i];
    int match = 0;
    match = (e->key && strcmp(e->key, key) == 0);
    if (e->key_hash == key_hash && match) {
      return &e->value;
    }
  }
  return NULL;
}

size_t npdf_value_dict_length(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  return v->dict.count;
}

const npdf_dict_entry *_Nullable __bidi_indexable npdf_value_dict_entries(
    const npdf_value *v) {
  if (v->kind != NPDF_VALUE_DICT) {
    return NULL;
  }
  return npdf_dict_entries_const_ptr(v);
}

int64_t npdf_value_as_integer(const npdf_value *v) {
  int64_t out = 0;
  if (v->kind != NPDF_VALUE_NUMBER) {
    return 0;
  }
  if (v->is_integer) {
    return v->integer;
  }
  /* Out-of-range or NaN/Inf real values must not invoke UB float->int
   * conversion (traps in WASM). Saturate to INT64_MIN/MAX instead. */
  if (!npdf_double_to_int64(v->real, &out)) {
    return (v->real < 0.0) ? INT64_MIN : INT64_MAX;
  }
  return out;
}

double npdf_value_as_real(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_NUMBER) {
    return 0.0;
  }
  return v->is_integer ? (double)v->integer : v->real;
}

const uint8_t *_Nullable npdf_value_string_data(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_STRING) {
    return NULL;
  }
  return v->str.data;
}

const uint8_t *_Nullable __counted_by_or_null(*out_size)
npdf_value_string_bytes(const npdf_value *v, size_t *out_size) {
  *out_size = 0;
  if (v->kind != NPDF_VALUE_STRING) return NULL;
  *out_size = v->str.size;
  return v->str.data;
}

size_t npdf_value_string_size(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_STRING) {
    return 0;
  }
  return v->str.size;
}

const char *_Nullable __null_terminated npdf_value_name(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_NAME) {
    return NULL;
  }
  return v->name;
}

const uint8_t *_Nullable npdf_value_stream_data(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_STREAM) {
    return NULL;
  }
  /* An empty stream has no first byte: return NULL rather than a single-
   * element pointer to a zero-length buffer (paired with size 0 by callers). */
  if (v->stream.size == 0) return NULL;
  __unsafe { return v->stream.data; }
}

size_t npdf_value_stream_size(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_STREAM) {
    return 0;
  }
  return v->stream.size;
}

npdf_value *_Nullable npdf_value_stream_dict(npdf_value *v) {
  if (v->kind != NPDF_VALUE_STREAM) {
    return NULL;
  }
  return v->stream.dict;
}

const npdf_value *_Nullable npdf_value_stream_dict_const(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_STREAM) {
    return NULL;
  }
  return v->stream.dict;
}
