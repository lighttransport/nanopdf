/* SPDX-License-Identifier: Apache-2.0
 * npdf-object — Pure C11 PDF object model implementation
 */
#include "npdf-object.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"

static uint32_t npdf_dict_key_hash(const char *key) {
  uint32_t hash = 2166136261u;
  const unsigned char *p = (const unsigned char *)key;
  while (*p) {
    hash ^= *p++;
    hash *= 16777619u;
  }
  return hash;
}

static int npdf_dict_reserve(npdf_dict *d, size_t extra) {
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
  npdf_dict_entry *tmp = (npdf_dict_entry *)realloc(d->entries, bytes);
  if (!tmp) {
    return 0;
  }
  d->entries = tmp;
  d->capacity = new_cap;
  return 1;
}

/* Nesting cap for value copy/destroy recursion. The parser already limits
 * parsed nesting to NPDF_MAX_PARSE_DEPTH; this is defense-in-depth so
 * programmatically-built values cannot overflow the C stack. */
#define NPDF_MAX_VALUE_DEPTH 256

static void npdf_value_destroy_impl(npdf_value *v, int depth) {
  switch (v->kind) {
    case NPDF_VALUE_STRING:
      free(v->as.str.data);
      v->as.str.data = NULL;
      v->as.str.size = 0;
      break;
    case NPDF_VALUE_NAME:
      free(v->as.name);
      v->as.name = NULL;
      break;
    case NPDF_VALUE_ARRAY:
      if (v->as.array.items) {
        if (depth < NPDF_MAX_VALUE_DEPTH) {
          for (size_t i = 0; i < v->as.array.count; ++i) {
            npdf_value_destroy_impl(&v->as.array.items[i], depth + 1);
          }
        }
        free(v->as.array.items);
        v->as.array.items = NULL;
      }
      v->as.array.count = 0;
      v->as.array.capacity = 0;
      break;
    case NPDF_VALUE_DICT:
      if (v->as.dict.entries) {
        if (depth < NPDF_MAX_VALUE_DEPTH) {
          for (size_t i = 0; i < v->as.dict.count; ++i) {
            free(v->as.dict.entries[i].key);
            npdf_value_destroy_impl(&v->as.dict.entries[i].value, depth + 1);
          }
        }
        free(v->as.dict.entries);
        v->as.dict.entries = NULL;
      }
      v->as.dict.count = 0;
      v->as.dict.capacity = 0;
      break;
    case NPDF_VALUE_STREAM:
      if (v->as.stream.dict) {
        npdf_value_destroy_impl(v->as.stream.dict, depth + 1);
        free(v->as.stream.dict);
      }
      v->as.stream.dict = NULL;
      if (!(v->flags & NPDF_VALUE_FLAG_BORROWED_STREAM_DATA)) {
        free(v->as.stream.data);
      }
      v->as.stream.data = NULL;
      v->as.stream.size = 0;
      break;
    default:
      break;
  }
  v->flags = 0;
}

void npdf_value_init(npdf_value *v) {
  memset(v, 0, sizeof(*v));
  v->kind = NPDF_VALUE_UNDEFINED;
}

void npdf_value_destroy(npdf_value *v) {
  if (!v) {
    return;
  }
  npdf_value_destroy_impl(v, 0);
  memset(v, 0, sizeof(*v));
  v->kind = NPDF_VALUE_UNDEFINED;
}

/* Clear any owned payload without resetting the caller's stack frame. */
static void npdf_value_destroy_payload(npdf_value *v) {
  npdf_value_destroy_impl(v, 0);
}

static int npdf_value_copy_impl(npdf_value *dst, const npdf_value *src, int depth);

void npdf_value_move(npdf_value *dst, npdf_value *src) {
  *dst = *src;
  memset(src, 0, sizeof(*src));
  src->kind = NPDF_VALUE_UNDEFINED;
}

static int npdf_value_copy_payload(npdf_value *dst, const npdf_value *src,
                                    int depth) {
  switch (src->kind) {
    case NPDF_VALUE_STRING:
      if (!npdf_value_set_string(dst, src->as.str.data, src->as.str.size)) {
        return 0;
      }
      break;
    case NPDF_VALUE_NAME: {
      char *name = (char *)malloc(strlen(src->as.name) + 1);
      if (!name) {
        return 0;
      }
      strcpy(name, src->as.name);
      dst->as.name = name;
      break;
    }
    case NPDF_VALUE_ARRAY: {
      npdf_value_set_array(dst);
      if (src->as.array.count > 0) {
        size_t bytes;
        if (!npdf_size_mul(src->as.array.count, sizeof(npdf_value), &bytes)) {
          return 0;
        }
        dst->as.array.items = (npdf_value *)calloc(1, bytes);
        if (!dst->as.array.items) {
          return 0;
        }
        dst->as.array.capacity = src->as.array.count;
        for (size_t i = 0; i < src->as.array.count; ++i) {
          npdf_value_init(&dst->as.array.items[i]);
          if (!npdf_value_copy_impl(&dst->as.array.items[i], &src->as.array.items[i],
                                    depth + 1)) {
            return 0;
          }
        }
        dst->as.array.count = src->as.array.count;
      }
      break;
    }
    case NPDF_VALUE_DICT: {
      npdf_value_set_dict(dst);
      if (!npdf_dict_reserve(&dst->as.dict, src->as.dict.count)) {
        return 0;
      }
      for (size_t i = 0; i < src->as.dict.count; ++i) {
        const npdf_dict_entry *e = &src->as.dict.entries[i];
        npdf_dict_entry *de = &dst->as.dict.entries[dst->as.dict.count];
        de->key = (char *)malloc(strlen(e->key) + 1);
        if (!de->key) {
          return 0;
        }
        strcpy(de->key, e->key);
        de->key_hash = e->key_hash;
        npdf_value_init(&de->value);
        if (!npdf_value_copy_impl(&de->value, &e->value, depth + 1)) {
          return 0;
        }
        dst->as.dict.count++;
      }
      break;
    }
    case NPDF_VALUE_STREAM: {
      npdf_value *dict_copy = NULL;
      if (src->as.stream.dict) {
        dict_copy = (npdf_value *)malloc(sizeof(npdf_value));
        if (!dict_copy) {
          return 0;
        }
        npdf_value_init(dict_copy);
        if (!npdf_value_copy_impl(dict_copy, src->as.stream.dict, depth + 1)) {
          npdf_value_destroy(dict_copy);
          free(dict_copy);
          return 0;
        }
      }
      uint8_t *data = NULL;
      if (src->as.stream.size > 0) {
        data = (uint8_t *)malloc(src->as.stream.size);
        if (!data) {
          if (dict_copy) {
            npdf_value_destroy(dict_copy);
            free(dict_copy);
          }
          return 0;
        }
        memcpy(data, src->as.stream.data, src->as.stream.size);
      }
      npdf_value_set_stream(dst, dict_copy, data, src->as.stream.size);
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
      dst->as.boolean = src->as.boolean;
      return 1;
    case NPDF_VALUE_NUMBER:
      dst->as.integer = src->as.integer;
      dst->as.real = src->as.real;
      return 1;
    case NPDF_VALUE_REFERENCE:
      dst->as.ref = src->as.ref;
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
  v->as.boolean = b ? 1 : 0;
}

void npdf_value_set_integer(npdf_value *v, int64_t i) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_NUMBER;
  v->is_integer = 1;
  v->as.integer = i;
}

void npdf_value_set_real(npdf_value *v, double d) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_NUMBER;
  v->is_integer = 0;
  v->as.real = d;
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

int npdf_value_set_string(npdf_value *v, const uint8_t *data, size_t size) {
  npdf_value_destroy_payload(v);
  v->as.str.data = (uint8_t *)malloc(size + 1);
  if (!v->as.str.data) {
    v->kind = NPDF_VALUE_UNDEFINED;
    return 0;
  }
  if (size > 0 && data) {
    memcpy(v->as.str.data, data, size);
  }
  v->as.str.data[size] = '\0';
  v->as.str.size = size;
  v->kind = NPDF_VALUE_STRING;
  v->is_integer = 0;
  return 1;
}

int npdf_value_set_string_literal(npdf_value *v, const char *str) {
  return npdf_value_set_string(v, (const uint8_t *)str, strlen(str));
}

int npdf_value_set_name(npdf_value *v, const char *name) {
  npdf_value_destroy_payload(v);
  v->as.name = (char *)malloc(strlen(name) + 1);
  if (!v->as.name) {
    v->kind = NPDF_VALUE_UNDEFINED;
    return 0;
  }
  strcpy(v->as.name, name);
  v->kind = NPDF_VALUE_NAME;
  v->is_integer = 0;
  return 1;
}

int npdf_value_set_name_owned(npdf_value *v, char *name) {
  if (!v || !name) return 0;
  npdf_value_destroy_payload(v);
  v->as.name = name;
  v->kind = NPDF_VALUE_NAME;
  v->is_integer = 0;
  return 1;
}

void npdf_value_set_array(npdf_value *v) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_ARRAY;
  v->is_integer = 0;
  v->as.array.items = NULL;
  v->as.array.count = 0;
  v->as.array.capacity = 0;
}

void npdf_value_set_dict(npdf_value *v) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_DICT;
  v->is_integer = 0;
  memset(&v->as.dict, 0, sizeof(v->as.dict));
}

void npdf_value_set_stream(npdf_value *v, npdf_value *dict, uint8_t *data,
                           size_t size) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_STREAM;
  v->is_integer = 0;
  v->as.stream.dict = NULL;
  if (dict && dict->kind == NPDF_VALUE_DICT) {
    npdf_value *d = (npdf_value *)malloc(sizeof(npdf_value));
    if (d) {
      npdf_value_init(d);
      npdf_value_move(d, dict);
      v->as.stream.dict = d;
    } else {
      /* Ownership of *dict is being transferred; consume it so the caller's
       * dict_val never leaks on OOM. */
      npdf_value_destroy(dict);
    }
  }
  v->as.stream.data = data;
  v->as.stream.size = size;
}

void npdf_value_set_reference(npdf_value *v, uint32_t object_number,
                              uint16_t generation) {
  npdf_value_destroy_payload(v);
  v->kind = NPDF_VALUE_REFERENCE;
  v->is_integer = 0;
  v->as.ref.object_number = object_number;
  v->as.ref.generation = generation;
}

int npdf_value_array_push(npdf_value *v, npdf_value *item) {
  if (v->kind != NPDF_VALUE_ARRAY) {
    return 0;
  }
  if (v->as.array.count >= v->as.array.capacity) {
    size_t new_cap = v->as.array.capacity ? v->as.array.capacity * 2 : 8;
    size_t bytes;
    if (new_cap < v->as.array.capacity || /* capacity doubling overflow */
        !npdf_size_mul(new_cap, sizeof(npdf_value), &bytes)) {
      return 0;
    }
    npdf_value *tmp = (npdf_value *)realloc(v->as.array.items, bytes);
    if (!tmp) {
      return 0;
    }
    v->as.array.items = tmp;
    v->as.array.capacity = new_cap;
  }
  npdf_value *slot = &v->as.array.items[v->as.array.count];
  npdf_value_init(slot);
  npdf_value_move(slot, item);
  v->as.array.count++;
  return 1;
}

npdf_value *npdf_value_array_get(npdf_value *v, size_t index) {
  if (v->kind != NPDF_VALUE_ARRAY || index >= v->as.array.count) {
    return NULL;
  }
  return &v->as.array.items[index];
}

size_t npdf_value_array_length(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_ARRAY) {
    return 0;
  }
  return v->as.array.count;
}

int npdf_value_dict_set(npdf_value *v, const char *key, npdf_value *value) {
  if (v->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  uint32_t key_hash = npdf_dict_key_hash(key);
  for (size_t i = 0; i < v->as.dict.count; ++i) {
    npdf_dict_entry *e = &v->as.dict.entries[i];
    if (e->key_hash == key_hash && strcmp(e->key, key) == 0) {
      npdf_value_destroy(&e->value);
      npdf_value_move(&e->value, value);
      return 1;
    }
  }
  if (!npdf_dict_reserve(&v->as.dict, 1)) {
    return 0;
  }
  npdf_dict_entry *e = &v->as.dict.entries[v->as.dict.count];
  e->key = (char *)malloc(strlen(key) + 1);
  if (!e->key) {
    return 0;
  }
  strcpy(e->key, key);
  e->key_hash = key_hash;
  npdf_value_init(&e->value);
  npdf_value_move(&e->value, value);
  v->as.dict.count++;
  return 1;
}

int npdf_value_dict_set_owned(npdf_value *v, char *key, npdf_value *value) {
  if (!v || v->kind != NPDF_VALUE_DICT || !key || !value) return 0;
  uint32_t key_hash = npdf_dict_key_hash(key);
  for (size_t i = 0; i < v->as.dict.count; ++i) {
    npdf_dict_entry *e = &v->as.dict.entries[i];
    if (e->key_hash == key_hash && strcmp(e->key, key) == 0) {
      npdf_value_destroy(&e->value);
      npdf_value_move(&e->value, value);
      free(key);
      return 1;
    }
  }
  if (!npdf_dict_reserve(&v->as.dict, 1)) return 0;
  npdf_dict_entry *e = &v->as.dict.entries[v->as.dict.count];
  e->key = key;
  e->key_hash = key_hash;
  npdf_value_init(&e->value);
  npdf_value_move(&e->value, value);
  v->as.dict.count++;
  return 1;
}

int npdf_value_dict_append_owned(npdf_value *v, char *key,
                                 npdf_value *value) {
  if (!v || v->kind != NPDF_VALUE_DICT || !key || !value) return 0;
  if (!npdf_dict_reserve(&v->as.dict, 1)) return 0;
  npdf_dict_entry *e = &v->as.dict.entries[v->as.dict.count];
  e->key = key;
  e->key_hash = npdf_dict_key_hash(key);
  npdf_value_init(&e->value);
  npdf_value_move(&e->value, value);
  v->as.dict.count++;
  return 1;
}

npdf_value *npdf_value_dict_get(npdf_value *v, const char *key) {
  if (v->kind != NPDF_VALUE_DICT) {
    return NULL;
  }
  uint32_t key_hash = npdf_dict_key_hash(key);
  for (size_t i = 0; i < v->as.dict.count; ++i) {
    npdf_dict_entry *e = &v->as.dict.entries[i];
    if (e->key_hash == key_hash && strcmp(e->key, key) == 0) {
      return &e->value;
    }
  }
  return NULL;
}

const npdf_value *npdf_value_dict_get_const(const npdf_value *v,
                                            const char *key) {
  if (v->kind != NPDF_VALUE_DICT) {
    return NULL;
  }
  uint32_t key_hash = npdf_dict_key_hash(key);
  for (size_t i = 0; i < v->as.dict.count; ++i) {
    const npdf_dict_entry *e = &v->as.dict.entries[i];
    if (e->key_hash == key_hash && strcmp(e->key, key) == 0) {
      return &e->value;
    }
  }
  return NULL;
}

size_t npdf_value_dict_length(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  return v->as.dict.count;
}

const npdf_dict_entry *npdf_value_dict_entries(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_DICT) {
    return NULL;
  }
  return v->as.dict.entries;
}

int64_t npdf_value_as_integer(const npdf_value *v) {
  int64_t out = 0;
  if (v->kind != NPDF_VALUE_NUMBER) {
    return 0;
  }
  if (v->is_integer) {
    return v->as.integer;
  }
  /* Out-of-range or NaN/Inf real values must not invoke UB float->int
   * conversion (traps in WASM). Saturate to INT64_MIN/MAX instead. */
  if (!npdf_double_to_int64(v->as.real, &out)) {
    return (v->as.real < 0.0) ? INT64_MIN : INT64_MAX;
  }
  return out;
}

double npdf_value_as_real(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_NUMBER) {
    return 0.0;
  }
  return v->is_integer ? (double)v->as.integer : v->as.real;
}

const uint8_t *npdf_value_string_data(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_STRING) {
    return NULL;
  }
  return v->as.str.data;
}

size_t npdf_value_string_size(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_STRING) {
    return 0;
  }
  return v->as.str.size;
}

const char *npdf_value_name(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_NAME) {
    return NULL;
  }
  return v->as.name;
}

const uint8_t *npdf_value_stream_data(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_STREAM) {
    return NULL;
  }
  return v->as.stream.data;
}

size_t npdf_value_stream_size(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_STREAM) {
    return 0;
  }
  return v->as.stream.size;
}

npdf_value *npdf_value_stream_dict(npdf_value *v) {
  if (v->kind != NPDF_VALUE_STREAM) {
    return NULL;
  }
  return v->as.stream.dict;
}
