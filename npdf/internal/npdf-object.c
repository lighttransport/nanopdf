/* SPDX-License-Identifier: Apache-2.0
 * npdf-object — Pure C11 PDF object model implementation
 */
#include "npdf-object.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"
#include "npdf-text-util.h"
#include "npdf-worklist.h"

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

/* Worklist entries are either a value pointer (aligned, low bit 0) or a heap
 * block to free after its children have been visited (low bit 1). */
__unsafe static void npdf_value_destroy_impl(npdf_value *_Empties v) {
  if (!v) return;
  npdf_worklist work;
  npdf_worklist_init(&work, SIZE_MAX);
  if (!npdf_worklist_push(&work, (uintptr_t)v)) {
    v->flags = 0;
    return;
  }
  while (work.count) {
    uintptr_t word = npdf_worklist_pop(&work);
    if (word & (uintptr_t)1) {
      free(__unsafe_forge_single(void *, (void *)(word & ~(uintptr_t)1)));
      continue;
    }
    npdf_value *cur = __unsafe_forge_single(npdf_value *, (void *)word);
    switch (cur->kind) {
      case NPDF_VALUE_STRING:
        free(_Take(cur->str.data));
        _Set(cur->str.data, cur->str.alloc_size, NULL, 0);
        cur->str.size = 0;
        break;
      case NPDF_VALUE_NAME:
        free(_Take(cur->name));
        break;
      case NPDF_VALUE_ARRAY: {
        npdf_value *_Nullable _Unchecked items = cur->array.items;
        size_t count = cur->array.count;
        if (items) {
          (void)npdf_worklist_push(&work, (uintptr_t)items | (uintptr_t)1);
          for (size_t i = count; i > 0; --i) {
            if (!npdf_worklist_push(&work, (uintptr_t)&items[i - 1])) break;
          }
        }
        cur->array.count = 0;
        _Set(cur->array.items, cur->array.capacity, NULL, 0);
        break;
      }
      case NPDF_VALUE_DICT: {
        npdf_dict_entry *_Nullable _Unchecked entries = cur->dict.entries;
        size_t count = cur->dict.count;
        if (entries) {
          (void)npdf_worklist_push(&work, (uintptr_t)entries | (uintptr_t)1);
          for (size_t i = count; i > 0; --i) {
            free(_Take(entries[i - 1].key));
            if (!npdf_worklist_push(&work, (uintptr_t)&entries[i - 1].value)) break;
          }
        }
        cur->dict.count = 0;
        _Set(cur->dict.entries, cur->dict.capacity, NULL, 0);
        break;
      }
      case NPDF_VALUE_STREAM: {
        npdf_value *_Nullable _Owned dict = _Take(cur->stream.dict);
        cur->stream.dict = NULL;
        if (dict) {
          (void)npdf_worklist_push(&work, (uintptr_t)dict | (uintptr_t)1);
          (void)npdf_worklist_push(&work, (uintptr_t)dict);
        }
        if (!(cur->flags & NPDF_VALUE_FLAG_BORROWED_STREAM_DATA)) {
          free(_Take(cur->stream.data));
        }
        cur->stream.data = NULL;
        cur->stream.size = 0;
        break;
      }
      default:
        break;
    }
    cur->flags = 0;
  }
  npdf_worklist_destroy(&work);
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
    npdf_value_destroy_impl(v);
    npdf_value_init(v);
  }
}

/* Clear any owned payload without resetting the caller's stack frame. */
static void npdf_value_destroy_payload(npdf_value *_Empties v) {
  npdf_value_destroy_impl(v);
}

__unsafe void npdf_value_move(npdf_value *dst, npdf_value *_Empties src) {
  *dst = *src;
  npdf_memset_bytes(src, 0, sizeof(*src));
  src->kind = NPDF_VALUE_UNDEFINED;
}

/* Iterative deep copy. Each pending pair is pushed as (source, destination);
 * destination slots are initialized before they are queued so the cleanup
 * path can call npdf_value_destroy() on a partially built tree. */
__unsafe static int npdf_value_copy_impl(npdf_value *_Empties dst,
                                         const npdf_value *src) {
  if (!dst || !src) return 0;
  npdf_value_init(dst);
  npdf_worklist work;
  npdf_worklist_init(&work, SIZE_MAX);
  if (!npdf_worklist_push(&work, (uintptr_t)src) ||
      !npdf_worklist_push(&work, (uintptr_t)dst)) {
    npdf_worklist_destroy(&work);
    return 0;
  }
  int ok = 1;
  while (work.count && ok) {
    npdf_value *d = __unsafe_forge_single(npdf_value *, (void *)npdf_worklist_pop(&work));
    const npdf_value *s =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&work));
    d->kind = s->kind;
    d->is_integer = s->is_integer;
    d->object_number = s->object_number;
    d->generation = s->generation;
    switch (s->kind) {
      case NPDF_VALUE_BOOL:
        d->boolean = s->boolean;
        break;
      case NPDF_VALUE_NUMBER:
        d->integer = s->integer;
        d->real = s->real;
        break;
      case NPDF_VALUE_REFERENCE:
        d->ref = s->ref;
        break;
      case NPDF_VALUE_STRING:
        if (!npdf_value_set_string(d, s->str.data, s->str.size)) ok = 0;
        break;
      case NPDF_VALUE_NAME: {
        const char *_Nullable __null_terminated name = s->name;
        char *_Owned _Nullable __null_terminated copy = NULL;
        if (name) copy = npdf_strdup(name);
        if (!copy) {
          ok = 0;
        } else {
          d->name = _Take(copy);
        }
        break;
      }
      case NPDF_VALUE_ARRAY: {
        d->kind = NPDF_VALUE_ARRAY;
        d->is_integer = 0;
        if (s->array.count > 0) {
          size_t bytes = 0;
          if (!npdf_size_mul(s->array.count, sizeof(npdf_value), &bytes)) {
            ok = 0;
            break;
          }
          npdf_value *_Owned _Nullable items = (npdf_value *)calloc(1, bytes);
          if (!items) {
            ok = 0;
            break;
          }
          _Set(d->array.items, d->array.capacity, _Take(items), s->array.count);
          d->array.count = s->array.count;
          for (size_t i = 0; i < s->array.count; ++i) {
            const npdf_value *child = &s->array.items[i];
            npdf_value *target = &d->array.items[i];
            npdf_value_init(target);
            if (!npdf_worklist_push(&work, (uintptr_t)child) ||
                !npdf_worklist_push(&work, (uintptr_t)target)) {
              ok = 0;
              break;
            }
          }
        }
        break;
      }
      case NPDF_VALUE_DICT: {
        d->kind = NPDF_VALUE_DICT;
        d->is_integer = 0;
        if (s->dict.count > 0) {
          if (!npdf_dict_reserve(&d->dict, s->dict.count)) {
            ok = 0;
            break;
          }
          d->dict.count = s->dict.count;
          for (size_t i = 0; i < s->dict.count; ++i) {
            const npdf_dict_entry *se = &s->dict.entries[i];
            npdf_dict_entry *de = &d->dict.entries[i];
            de->key = NULL;
            de->key_hash = se->key_hash;
            npdf_value_init(&de->value);
            if (se->key) {
              size_t klen = strlen(se->key);
              char *_Owned _Nullable __null_terminated key =
                  (char *)malloc(klen + 1);
              if (!key) {
                ok = 0;
                break;
              }
              const char *__bidi_indexable source =
                  NPDF_VIEW(const char *, se->key, klen + 1);
              char *__bidi_indexable target = NPDF_VIEW(char *, key, klen + 1);
              for (size_t k = 0; k < klen + 1; ++k) target[k] = source[k];
              de->key = _Take(key);
            }
            if (!npdf_worklist_push(&work, (uintptr_t)&se->value) ||
                !npdf_worklist_push(&work, (uintptr_t)&de->value)) {
              ok = 0;
              break;
            }
          }
        }
        break;
      }
      case NPDF_VALUE_STREAM: {
        d->kind = NPDF_VALUE_STREAM;
        d->is_integer = 0;
        if (s->stream.size > 0) {
          uint8_t *_Owned _Nullable data = (uint8_t *)malloc(s->stream.size);
          if (!data) {
            ok = 0;
            break;
          }
          npdf_memcpy_bytes(data, s->stream.data, s->stream.size);
          _Set(d->stream.data, d->stream.size, _Take(data), s->stream.size);
          d->flags = s->flags & ~(uint16_t)NPDF_VALUE_FLAG_BORROWED_STREAM_DATA;
        }
        if (s->stream.dict) {
          npdf_value *_Owned _Nullable dict_copy =
              (npdf_value *)malloc(sizeof(npdf_value));
          if (!dict_copy) {
            ok = 0;
            break;
          }
          npdf_value_init(dict_copy);
          d->stream.dict = _Take(dict_copy);
          if (!npdf_worklist_push(&work, (uintptr_t)s->stream.dict) ||
              !npdf_worklist_push(&work, (uintptr_t)d->stream.dict)) {
            ok = 0;
            break;
          }
        }
        break;
      }
      default:
        break;
    }
  }
  npdf_worklist_destroy(&work);
  if (!ok) {
    npdf_value_destroy(dst);
    return 0;
  }
  return 1;
}

int npdf_value_copy(npdf_value *dst, const npdf_value *src) {
  return npdf_value_copy_impl(dst, src);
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
