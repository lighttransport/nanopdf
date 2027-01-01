/* SPDX-License-Identifier: Apache-2.0
 * npdf-pages.c — make a PDF from pages of others
 *
 * Objects are copied as they are reached from the chosen pages, and get new
 * numbers. References to other pages become null, which is what keeps the rest of
 * a document out. The first copy of each page of a document belongs to the same
 * `scope`, second copies to another one, and so on: annotations and form fields are
 * copied once per scope, everything else once per document.
 */
#include "npdf-pages.h"
#include "npdf-worklist.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-forms.h"
#include "npdf-imap.h"
#include "npdf-layers.h"
#include "ncrypto/nc_aes.h"
#include "ncrypto/nc_hash.h"
#include "npdf-security.h"
#include "npdf-shrink.h"
#include "npdf-text-util.h"

#define PAGES_MAX_DEPTH 64
#define PAGES_SEARCH_BYTES ((size_t)1 << 30) /* as in npdf-shrink.c */
#define NONE SIZE_MAX

typedef struct {
  npdf_document *_Nullable _Unchecked doc;
  npdf_imap defined;   /* keys the file defines */
  npdf_imap page_of;   /* object number -> page index */
  npdf_imap shared;    /* key -> new number, 0 for null */
  npdf_imap copies;    /* page index -> copies so far */
  npdf_imap scopes;    /* copy of a page -> its scope + 1 */
  npdf_imap dest_names; /* hash of the name -> index in dests */
  npdf_imap labels;    /* page index -> index of its label, number in it */
  npdf_value dests;    /* array of destinations */
  npdf_value form;     /* /AcroForm, or null */
  npdf_value fonts;    /* dictionary: old name -> new name, for /DA */
  int names_read;
  int has_fields;
  size_t searched;
  size_t unreadable;
} source;

typedef struct {
  size_t source;
  npdf_imap pages; /* page index -> new number */
  npdf_imap own;   /* key of an annotation or field -> new number, index of its node + 1 */
} scope;

typedef struct {
  uint64_t key;
  size_t scope;
  uint32_t number;
} todo;

/* A form field, or a widget of one, that is in the output. */
typedef struct {
  size_t parent; /* or NONE */
  size_t scope;
  uint64_t key;  /* 0 for one without an object number */
  uint32_t number;
  int is_signature, has_value, is_field;
  /* The place among the kids, if that is the name of its state, or -1: before, after. */
  int old_place, new_place;
} node;

typedef struct {
  npdf_value value; /* the original dictionary */
  size_t source;
  size_t parent; /* or NONE */
  size_t next, previous, first, last; /* among those kept */
  size_t shown; /* items below that are shown when this one is open */
  uint32_t number;
  int keep, closed;
} bookmark;

typedef struct {
  source *_Owned _Nullable __counted_by_or_null(source_cap) sources;
  size_t source_count, source_cap;
  scope *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(scope_cap) scopes;
  size_t scope_count, scope_cap;
  todo *_Owned _Nullable __counted_by_or_null(todo_cap) todos;
  size_t todo_count, todo_cap, done;
  node *_Owned _Nullable __counted_by_or_null(node_cap) nodes;
  size_t node_count, node_cap;
  bookmark *_Owned _Nullable __counted_by_or_null(mark_cap) marks;
  size_t mark_count, mark_cap;
  uint64_t *_Owned _Nullable __counted_by_or_null(offset_cap) offsets; /* by number */
  size_t offset_cap;
  uint32_t next; /* number to give out */
  int known_only; /* give out no numbers: what has none is null */
  npdf_buffer b;
  npdf_imap names; /* hashes of the names of top-level fields */
  npdf_value roots; /* array of references: /Fields */
  npdf_copy_pages_report report;
} copier;

static source *__bidi_indexable sources_of(const copier *c) {
  if (!c->sources) abort();
  return c->sources;
}
static scope *scope_at(const copier *c, size_t i) {
  if (!c->scopes || i >= c->scope_count) abort();
  scope *_Nullable s = c->scopes[i];
  if (!s) abort();
  return s;
}
static todo *__bidi_indexable todos_of(const copier *c) {
  if (!c->todos) abort();
  return c->todos;
}
static node *__bidi_indexable nodes_of(const copier *c) {
  if (!c->nodes) abort();
  return c->nodes;
}
static bookmark *__bidi_indexable marks_of(const copier *c) {
  if (!c->marks) abort();
  return c->marks;
}
static uint64_t *__bidi_indexable offsets_of(const copier *c) {
  if (!c->offsets) abort();
  return c->offsets;
}
static npdf_document *doc_of(const source *s) {
  __unsafe { return s->doc; }
}
static source *source_of(const copier *c, size_t in) {
  return &sources_of(c)[scope_at(c, in)->source];
}
/* The scope of the first copies of a source's pages. */
static size_t first_scope(const copier *c, size_t i) {
  const npdf_imap_entry *e = npdf_imap_get(&sources_of(c)[i].scopes, 0);
  return e ? (size_t)e->v0 - 1 : 0;
}
static npdf_value *value_at(npdf_value *dict, size_t i) {
  if (!dict->dict.entries) abort();
  return &dict->dict.entries[i].value;
}
static const char *_Nullable __null_terminated key_at(const npdf_value *dict, size_t i) {
  const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(dict);
  if (!e) return NULL;
  return e[i].key;
}
static int copy_at(const npdf_value *dict, size_t i, npdf_value *out) {
  const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(dict);
  return e && npdf_value_copy(out, &e[i].value);
}
/* A copy of what `v` is or refers to. The document changes, but not the values that the
 * source holds. */
static int resolve(const source *s, const npdf_value *v, npdf_value *out) {
  __unsafe { return npdf_resolve_copy(s->doc, v, out); }
}
static void drop_buffer(npdf_buffer *_Empties b) {
  npdf_buffer_destroy(b);
}
static int same_buffers(const npdf_buffer *a, const npdf_buffer *b) {
  if (a->failed || b->failed || a->size != b->size) return 0;
  return !a->size || memcmp(npdf_bytes_view(a->data, a->size), npdf_bytes_view(b->data, b->size),
                            a->size) == 0;
}
/* Make `v` a string of what is in the buffer. */
static int take_string(npdf_value *v, npdf_buffer *b) {
  int ok = !b->failed;
  ok = ok && npdf_value_set_string(v, npdf_bytes_view(b->data, b->size), b->size);
  drop_buffer(b);
  return ok;
}

static int fail(copier *c, const char *__null_terminated why) {
  if (!c->report.error) c->report.error = why;
  return 0;
}

__unsafe static int grow_sources(copier *c) {
  if (c->source_count < c->source_cap) return 1;
  size_t n = c->source_cap ? c->source_cap * 2 : 16;
  if (n > SIZE_MAX / sizeof(source)) return 0;
  source *p = (source *)realloc(c->sources, n * sizeof(*p));
  if (!p) return 0;
  c->source_cap = n;
  c->sources = p;
  return 1;
}
static void scope_array_free(
    scope *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(n) items,
    size_t n) {
  if (!items) return;
  for (size_t i = 0; i < n; i++) {
    scope *_Owned _Nullable s = _Take(items[i]);
    if (!s) continue;
    npdf_imap_destroy(&s->pages);
    npdf_imap_destroy(&s->own);
    free(s);
  }
  free(items);
}

static int grow_scopes(copier *c) {
  if (c->scope_count < c->scope_cap) return 1;
  size_t n = c->scope_cap ? c->scope_cap * 2 : 16;
  if (n > SIZE_MAX / sizeof(scope *)) return 0;
  scope *_Owned _Nullable *_Owned _Nullable p = calloc(n, sizeof(*p));
  if (!p) return 0;
  if (c->scopes) {
    for (size_t i = 0; i < c->scope_count; i++) p[i] = _Take(c->scopes[i]);
    free(_Take(c->scopes));
  }
  _Set(c->scopes, c->scope_cap, p, n);
  return 1;
}
static int grow_todos(copier *c) {
  if (c->todo_count < c->todo_cap) return 1;
  size_t n = c->todo_cap ? c->todo_cap * 2 : 16;
  if (n > SIZE_MAX / sizeof(todo)) return 0;
  todo *_Owned _Nullable p = calloc(n, sizeof(*p));
  if (!p) return 0;
  if (c->todos) {
    for (size_t i = 0; i < c->todo_count; ++i) p[i] = c->todos[i];
    free(_Take(c->todos));
  }
  _Set(c->todos, c->todo_cap, _Take(p), n);
  return 1;
}
static int grow_nodes(copier *c) {
  if (c->node_count < c->node_cap) return 1;
  size_t n = c->node_cap ? c->node_cap * 2 : 16;
  if (n > SIZE_MAX / sizeof(node)) return 0;
  node *_Owned _Nullable p = calloc(n, sizeof(*p));
  if (!p) return 0;
  if (c->nodes) {
    for (size_t i = 0; i < c->node_count; ++i) p[i] = c->nodes[i];
    free(_Take(c->nodes));
  }
  _Set(c->nodes, c->node_cap, _Take(p), n);
  return 1;
}
__unsafe static int grow_marks(copier *c) {
  if (c->mark_count < c->mark_cap) return 1;
  size_t n = c->mark_cap ? c->mark_cap * 2 : 16;
  if (n > SIZE_MAX / sizeof(bookmark)) return 0;
  bookmark *p = (bookmark *)realloc(c->marks, n * sizeof(*p));
  if (!p) return 0;
  c->mark_cap = n;
  c->marks = p;
  return 1;
}
static int grow_offsets(copier *c, size_t number) {
  size_t n = c->offset_cap ? c->offset_cap : 256;
  while (n <= number) {
    if (n > SIZE_MAX / 2) return 0;
    n *= 2;
  }
  if (n > SIZE_MAX / sizeof(uint64_t)) return 0;
  uint64_t *_Owned _Nullable p = calloc(n, sizeof(*p));
  if (!p) return 0;
  if (c->offsets) {
    for (size_t i = 0; i < c->offset_cap; ++i) p[i] = c->offsets[i];
    free(_Take(c->offsets));
  }
  _Set(c->offsets, c->offset_cap, _Take(p), n);
  return 1;
}

/* --- values --- */

static uint64_t key_of(const npdf_value *ref) {
  return (uint64_t)ref->ref.object_number << 32 | ref->ref.generation;
}

static int has_name(const npdf_value *_Nullable v, const char *__null_terminated _Noescape name) {
  const char *_Nullable __null_terminated n = v ? npdf_value_name(v) : NULL;
  return n && strcmp(n, name) == 0;
}

/* The value of `key`, following references; null if there is none. */
static void entry(const source *s, const npdf_value *_Nullable dict,
                  const char *__null_terminated _Noescape key, npdf_value *out) {
  npdf_value_init(out);
  const npdf_value *v =
      dict && dict->kind == NPDF_VALUE_DICT ? npdf_value_dict_get_const(dict, key) : NULL;
  if (v) resolve(s, v, out);
}

static int entry_is(const source *s, const npdf_value *dict,
                    const char *__null_terminated _Noescape key,
                    const char *__null_terminated _Noescape name) {
  npdf_value v;
  entry(s, dict, key, &v);
  int is = has_name(&v, name);
  npdf_value_destroy(&v);
  return is;
}

static int has_entry(const npdf_value *dict, const char *__null_terminated _Noescape key) {
  const npdf_value *v = npdf_value_dict_get_const(dict, key);
  return v && v->kind != NPDF_VALUE_NULL;
}

static void make_null(npdf_value *v) {
  npdf_value_destroy(v);
  npdf_value_init(v);
  npdf_value_set_null(v);
}

static int drop_entry(npdf_value *dict, const char *__null_terminated _Noescape key) {
  npdf_value *v = npdf_value_dict_get(dict, key);
  if (v) make_null(v);
  return 1;
}

/* Put `v` into a dictionary; it is empty afterwards. */
static int put(npdf_value *dict, const char *__null_terminated _Noescape key,
               npdf_value *_Empties v) {
  int ok = npdf_value_dict_set(dict, key, v);
  npdf_value_destroy(v);
  npdf_value_init(v);
  return ok;
}

static int put_name(npdf_value *dict, const char *__null_terminated _Noescape key,
                    const char *__null_terminated _Noescape name) {
  npdf_value v;
  npdf_value_init(&v);
  int ok = npdf_value_set_name(&v, name) && npdf_value_dict_set(dict, key, &v);
  npdf_value_destroy(&v);
  return ok;
}

static int put_integer(npdf_value *dict, const char *__null_terminated _Noescape key, int64_t n) {
  npdf_value v;
  npdf_value_init(&v);
  npdf_value_set_integer(&v, n);
  return put(dict, key, &v);
}

static int put_reference(npdf_value *dict, const char *__null_terminated _Noescape key,
                         uint32_t number) {
  npdf_value v;
  npdf_value_init(&v);
  npdf_value_set_reference(&v, number, 0);
  return put(dict, key, &v);
}

static int push(npdf_value *array, npdf_value *_Empties v) {
  int ok = npdf_value_array_push(array, v);
  npdf_value_destroy(v);
  npdf_value_init(v);
  return ok;
}

static int push_reference(npdf_value *array, uint32_t number) {
  npdf_value v;
  npdf_value_init(&v);
  npdf_value_set_reference(&v, number, 0);
  return push(array, &v);
}

/* Take the null items out of an array. */
static int squeeze(npdf_value *array) {
  npdf_value kept;
  npdf_value_init(&kept);
  npdf_value_set_array(&kept);
  int ok = 1;
  size_t n = npdf_value_array_length(array);
  for (size_t i = 0; ok && i < n; ++i) {
    npdf_value *v = npdf_value_array_get(array, i);
    if (v && v->kind != NPDF_VALUE_NULL) ok = push(&kept, v);
  }
  npdf_value_destroy(array);
  npdf_value_init(array);
  npdf_value_move(array, &kept);
  return ok;
}

/* --- reading the originals --- */

/* Load an object; `out` stays null for one that is not there. */
static void load(source *s, uint64_t key, npdf_value *out) {
  npdf_value_init(out);
  npdf_value_set_null(out);
  uint32_t number = (uint32_t)(key >> 32);
  if (number == 0) return;
  npdf_document *doc = doc_of(s);
  if (!npdf_imap_contains(&s->defined, key) &&
      !npdf_imap_contains(&s->defined, (uint64_t)number << 32) &&
      npdf_document_is_repaired(doc) != 2) { /* loading searches the file */
    if (s->searched >= PAGES_SEARCH_BYTES) return;
    s->searched += npdf_document_file_size(doc);
  }
  npdf_resolved_object r;
  if (npdf_document_load_object(doc, number, (uint16_t)key, &r) && r.success) {
    npdf_value_destroy(out);
    npdf_value_init(out);
    npdf_value_move(out, &r.value);
  } else if (npdf_imap_contains(&s->defined, key)) {
    ++s->unreadable;
  }
  npdf_resolved_object_destroy(&r);
}

/* Decrypt the data of a stream that was just loaded. */
__unsafe static int decrypt(const source *s, npdf_value *v, uint32_t number) {
  if (!npdf_document_has_encryption(s->doc)) return 1;
  const npdf_security *sec = npdf_document_security(s->doc);
  char filter[32];
  if (!npdf_security_stream_filter(sec, npdf_value_stream_dict_const(v), filter)) return 1;
  uint8_t *__single _Owned _Nullable plain = NULL;
  size_t n = npdf_value_stream_size(v), size = 0;
  if (!npdf_security_decrypt_stream(sec, npdf_bytes_view(npdf_value_stream_data(v), n), n, number,
                                    v->generation, filter, &plain, &size) ||
      !plain) {
    free(plain);
    return 0;
  }
  if (!(v->flags & NPDF_VALUE_FLAG_BORROWED_STREAM_DATA)) free(v->stream.data);
  v->flags &= (uint16_t)~NPDF_VALUE_FLAG_BORROWED_STREAM_DATA;
  v->stream.data = npdf_mut_bytes_view((void* _Unchecked)plain, size);
  v->stream.size = size;
  return 1;
}

static uint64_t hash_of(const uint8_t *__counted_by(n) data, size_t n) {
  uint64_t h = 14695981039346656037ull;
  for (size_t i = 0; i < n; ++i) h = (h ^ data[i]) * 1099511628211ull;
  return h;
}

static uint64_t hash_more(uint64_t h, const char *__null_terminated _Noescape text) {
  const char *__bidi_indexable t = __null_terminated_to_indexable(text);
  for (size_t i = 0, n = strlen(text); i < n; ++i) h = (h ^ (uint8_t)t[i]) * 1099511628211ull;
  return h;
}

static uint64_t hash_of_text(const char *__null_terminated _Noescape text) {
  return hash_more(14695981039346656037ull, text);
}

/* --- destinations --- */

static int add_dest(source *s, uint64_t hash, const npdf_value *dest) {
  npdf_value v;
  npdf_value_init(&v);
  if (npdf_imap_contains(&s->dest_names, hash)) return 1;
  size_t at = npdf_value_array_length(&s->dests);
  if (!npdf_value_copy(&v, dest)) {
    npdf_value_destroy(&v);
    return 0;
  }
  return push(&s->dests, &v) && npdf_imap_set(&s->dest_names, hash, at, 0);
}

__unsafe static int read_names(source *s, const npdf_value *n, npdf_imap *seen, int depth) {
  (void)depth;
  if (!n || n->kind != NPDF_VALUE_DICT) return 1;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  npdf_worklist_init(&cleanup, (size_t)1 << 20);
  int ok = 1;
  if (!npdf_worklist_push(&stack, (uintptr_t)n)) {
    ok = 0;
    goto done;
  }
  while (stack.count && ok) {
    const npdf_value *cur =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&stack));
    npdf_value kids, names;
    entry(s, cur, "Kids", &kids);
    for (size_t i = npdf_value_array_length(&kids); ok && i > 0; --i) {
      const npdf_value *kid = npdf_value_array_get_const(&kids, i - 1);
      if (!kid || kid->kind != NPDF_VALUE_REFERENCE || npdf_imap_contains(seen, key_of(kid)))
        continue;
      ok = npdf_imap_set(seen, key_of(kid), 0, 0);
      if (!ok) break;
      npdf_value *v = (npdf_value *)calloc(1, sizeof(npdf_value));
      if (!v) {
        ok = 0;
        break;
      }
      npdf_value_init(v);
      if (!resolve(s, kid, v)) {
        npdf_value_destroy(v);
        free(v);
        ok = 0;
        break;
      }
      if (!npdf_worklist_push(&cleanup, (uintptr_t)v) ||
          !npdf_worklist_push(&stack, (uintptr_t)v)) {
        npdf_value_destroy(v);
        free(v);
        ok = 0;
        break;
      }
    }
    npdf_value_destroy(&kids);
    entry(s, cur, "Names", &names);
    for (size_t i = 0; ok && names.kind == NPDF_VALUE_ARRAY &&
                       i + 1 < npdf_value_array_length(&names);
         i += 2) {
      const npdf_value *name = npdf_value_array_get_const(&names, i);
      const npdf_value *dest = npdf_value_array_get_const(&names, i + 1);
      if (!name || name->kind != NPDF_VALUE_STRING || !dest) continue;
      size_t size = npdf_value_string_size(name);
      ok = add_dest(s, hash_of(npdf_bytes_view(npdf_value_string_data(name), size), size), dest);
    }
    npdf_value_destroy(&names);
  }
done:
  while (cleanup.count) {
    npdf_value *v =
        __unsafe_forge_single(npdf_value *, (void *)npdf_worklist_pop(&cleanup));
    npdf_value_destroy(v);
    free(v);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&cleanup);
  return ok;
}

static void read_catalog(source *s, npdf_value *out) {
  load(s, (uint64_t)npdf_document_root_object(doc_of(s)) << 32, out);
}

static int read_dest_names(source *s) {
  if (s->names_read) return 1;
  s->names_read = 1;
  npdf_value catalog, names, dests, old;
  npdf_imap seen = {0};
  read_catalog(s, &catalog);
  entry(s, &catalog, "Names", &names);
  entry(s, &names, "Dests", &dests);
  int ok = 0;
  ok = read_names(s, &dests, &seen, 0);
  entry(s, &catalog, "Dests", &old); /* PDF 1.1 */
  size_t n = old.kind == NPDF_VALUE_DICT ? npdf_value_dict_length(&old) : 0;
  const npdf_dict_entry *__bidi_indexable e = n ? npdf_value_dict_entries(&old) : NULL;
  for (size_t i = 0; ok && e && i < n; ++i) {
    const char *_Nullable __null_terminated name = NULL;
    name = e[i].key;
    if (name) ok = add_dest(s, hash_of_text(name), &e[i].value);
  }
  npdf_value_destroy(&old);
  npdf_value_destroy(&dests);
  npdf_value_destroy(&names);
  npdf_value_destroy(&catalog);
  npdf_imap_destroy(&seen);
  return ok;
}

/* The array that `v` stands for, which may be a name; null if there is none. Its page is
 * put into *page, NONE if unknown. Returns 0 if memory runs out. */
static int find_dest(source *s, const npdf_value *_Nullable v, npdf_value *out,
                     size_t *page) {
  npdf_value_init(out);
  *page = NONE;
  if (!v || !resolve(s, v, out)) {
    make_null(out);
    return 1;
  }
  for (int i = 0; i < 8 && out->kind != NPDF_VALUE_ARRAY; ++i) {
    npdf_value next;
    npdf_value_init(&next);
    if (out->kind == NPDF_VALUE_DICT) {
      entry(s, out, "D", &next);
    } else if (out->kind == NPDF_VALUE_STRING || out->kind == NPDF_VALUE_NAME) {
      if (!read_dest_names(s)) return 0;
      uint64_t hash = 0;
      const char *_Nullable __null_terminated name = npdf_value_name(out);
      if (out->kind == NPDF_VALUE_STRING) {
        size_t n = npdf_value_string_size(out);
        hash = hash_of(npdf_bytes_view(npdf_value_string_data(out), n), n);
      } else if (name) {
        hash = hash_of_text(name);
      }
      const npdf_imap_entry *e = npdf_imap_get(&s->dest_names, hash);
      const npdf_value *dest = e ? npdf_value_array_get_const(&s->dests, (size_t)e->v0) : NULL;
      if (dest) resolve(s, dest, &next);
    }
    npdf_value_destroy(out);
    npdf_value_init(out);
    npdf_value_move(out, &next);
  }
  npdf_value *first = out->kind == NPDF_VALUE_ARRAY ? npdf_value_array_get(out, 0) : NULL;
  if (!first) {
    make_null(out);
  } else if (first->kind == NPDF_VALUE_REFERENCE) {
    const npdf_imap_entry *e = npdf_imap_get(&s->page_of, first->ref.object_number);
    if (e) *page = (size_t)e->v0;
  } else if (first->kind == NPDF_VALUE_NUMBER) { /* also written for the own file */
    int64_t n = npdf_value_as_integer(first);
    if (n >= 0 && n < (int64_t)npdf_document_page_count(doc_of(s))) *page = (size_t)n;
  }
  return 1;
}

/* Where a link or bookmark leads in its own document; undefined for others. */
static int copy_target(const source *s, const npdf_value *dict, npdf_value *to) {
  npdf_value action;
  npdf_value_init(to);
  const npdf_value *dest = npdf_value_dict_get_const(dict, "Dest");
  if (dest) return npdf_value_copy(to, dest);
  int ok = 1;
  entry(s, dict, "A", &action);
  if (action.kind == NPDF_VALUE_DICT && entry_is(s, &action, "S", "GoTo")) {
    const npdf_value *d = npdf_value_dict_get_const(&action, "D");
    if (d) ok = npdf_value_copy(to, d);
  }
  npdf_value_destroy(&action);
  return ok;
}

/* --- numbers --- */

/* The new number of a page: of the copy in the same scope, or else the first. */
static uint32_t page_number(const copier *c, size_t in, size_t page) {
  const npdf_imap_entry *e = npdf_imap_get(&scope_at(c, in)->pages, page);
  if (!e) {
    const source *s = source_of(c, in);
    e = npdf_imap_get(&s->scopes, 0);
    if (e) e = npdf_imap_get(&scope_at(c, (size_t)e->v0 - 1)->pages, page);
  }
  return e ? (uint32_t)e->v0 : 0;
}

static int add_todo(copier *c, size_t in, uint64_t key, uint32_t *number) {
  if (c->next >= INT32_MAX || !grow_todos(c))
    return 0;
  todo *t = &todos_of(c)[c->todo_count++];
  t->key = key;
  t->scope = in;
  t->number = *number = c->next++;
  return 1;
}

/* The new number for the object `key` as seen from a scope, 0 for null. */
static int new_number(copier *c, size_t in, uint64_t key, uint32_t *number) {
  source *s = source_of(c, in);
  *number = 0;
  const npdf_imap_entry *e = npdf_imap_get(&s->page_of, key >> 32);
  if (e) {
    *number = page_number(c, in, (size_t)e->v0);
    return 1;
  }
  e = npdf_imap_get(&scope_at(c, in)->own, key);
  if (!e) e = npdf_imap_get(&s->shared, key);
  if (e) {
    *number = (uint32_t)e->v0;
    return 1;
  }
  if (c->known_only || key >> 32 == 0) return 1;
  /* What all copies of a page have in common sees the first ones. */
  e = npdf_imap_get(&s->scopes, 0);
  return add_todo(c, e ? (size_t)e->v0 - 1 : in, key, number) &&
         npdf_imap_set(&sources_of(c)[scope_at(c, in)->source].shared, key, *number, 0);
}

/* Give the references in a value their new numbers, and spell out destinations. */
typedef struct {
  npdf_value *_Unchecked v;
  npdf_value dest;
  size_t in;
  int depth;
  int kind; /* 0 value, 1 put destination, 2 finish destination */
  int go;
  uint32_t number;
} rn_task;

__unsafe static int rn_push(npdf_worklist *stack, npdf_value *v, npdf_value *_Nullable dest,
                            size_t in, int depth, int kind, int go, uint32_t number) {
  rn_task *t = (rn_task *)calloc(1, sizeof(*t));
  if (!t) return 0;
  t->v = v;
  npdf_value_init(&t->dest);
  if (dest) npdf_value_move(&t->dest, dest);
  t->in = in;
  t->depth = depth;
  t->kind = kind;
  t->go = go;
  t->number = number;
  if (!npdf_worklist_push(stack, (uintptr_t)t)) {
    npdf_value_destroy(&t->dest);
    free(t);
    return 0;
  }
  return 1;
}

__unsafe static rn_task *_Nullable rn_push_finish(npdf_worklist *stack, npdf_value *v,
                                                 npdf_value *dest, size_t in, int depth,
                                                 int go, uint32_t number) {
  rn_task *t = (rn_task *)calloc(1, sizeof(*t));
  if (!t) return NULL;
  t->v = v;
  npdf_value_init(&t->dest);
  npdf_value_move(&t->dest, dest);
  t->in = in;
  t->depth = depth;
  t->kind = 2;
  t->go = go;
  t->number = number;
  if (!npdf_worklist_push(stack, (uintptr_t)t)) {
    npdf_value_destroy(&t->dest);
    free(t);
    return NULL;
  }
  return t;
}

__unsafe static int renumber(copier *c, size_t in, npdf_value *root, int depth) {
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 18);
  if (!rn_push(&stack, root, NULL, in, depth, 0, 0, 0)) {
    npdf_worklist_destroy(&stack);
    return fail(c, "out of memory");
  }
  int ok = 1;
  while (stack.count && ok) {
    rn_task *t = __unsafe_forge_single(rn_task *, (void *)npdf_worklist_pop(&stack));
    npdf_value *v = t->v;
    size_t cur_in = t->in;
    int dep = t->depth;
    int kind = t->kind;
    int go = t->go;
    if (kind == 1) {
      ok = put(v, go ? "D" : "Dest", &t->dest);
      npdf_value_destroy(&t->dest);
      free(t);
      continue;
    }
    if (kind == 2) {
      uint32_t number = t->number;
      npdf_value *first = npdf_value_array_get(&t->dest, 0);
      if (first) npdf_value_set_reference(first, number, 0);
      drop_entry(v, go ? "D" : "Dest");
      if (go) drop_entry(v, "SD");
      if (!rn_push(&stack, v, &t->dest, cur_in, dep, 1, go, 0) ||
          !rn_push(&stack, v, NULL, cur_in, dep, 0, 0, 0)) {
        ok = 0;
      }
      npdf_value_destroy(&t->dest);
      free(t);
      continue;
    }
    npdf_value_destroy(&t->dest);
    free(t);
    if (dep > PAGES_MAX_DEPTH) {
      ok = fail(c, "nested too deeply");
      break;
    }
    if (v->kind == NPDF_VALUE_REFERENCE) {
      uint32_t number = 0;
      if (!new_number(c, cur_in, key_of(v), &number)) { ok = 0; break; }
      if (number) npdf_value_set_reference(v, number, 0);
      else make_null(v);
    } else if (v->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(v);
      for (size_t i = n; i > 0; --i) {
        npdf_value *item = npdf_value_array_get(v, i - 1);
        if (item && !rn_push(&stack, item, NULL, cur_in, dep + 1, 0, 0, 0)) {
          ok = 0;
          break;
        }
      }
    } else if (v->kind == NPDF_VALUE_STREAM) {
      npdf_value *dict = npdf_value_stream_dict(v);
      if (dict && !rn_push(&stack, dict, NULL, cur_in, dep + 1, 0, 0, 0)) ok = 0;
    } else if (v->kind != NPDF_VALUE_DICT) {
      continue;
    } else {
      drop_entry(v, "StructParent");
      drop_entry(v, "StructParents");
      source *s = source_of(c, cur_in);
      const int is_go = has_name(npdf_value_dict_get_const(v, "S"), "GoTo");
      const npdf_value *to = npdf_value_dict_get_const(v, is_go ? "D" : "Dest");
      int handled = 0;
      if (to && to->kind != NPDF_VALUE_NULL) {
        npdf_value dest;
        size_t page = NONE;
        if (!find_dest(s, to, &dest, &page)) {
          npdf_value_destroy(&dest);
          ok = 0;
          break;
        }
        uint32_t number = page == NONE ? 0 : page_number(c, cur_in, page);
        npdf_value *first = npdf_value_array_get(&dest, 0);
        if (!number || !first) {
          npdf_value_destroy(&dest);
          if (is_go) {
            make_null(v);
            handled = 1;
          } else {
            drop_entry(v, "Dest");
          }
        } else {
          make_null(first);
          handled = 1;
          rn_task *fin =
              rn_push_finish(&stack, v, &dest, cur_in, dep, is_go, number);
          if (!fin ||
              !rn_push(&stack, &fin->dest, NULL, cur_in, dep + 1, 0, 0, 0)) {
            ok = 0;
            npdf_value_destroy(&dest);
          }
        }
      }
      if (ok && !handled) {
        size_t n = npdf_value_dict_length(v);
        for (size_t i = n; i > 0; --i) {
          npdf_value *child = value_at(v, i - 1);
          if (child && !rn_push(&stack, child, NULL, cur_in, dep + 1, 0, 0, 0)) {
            ok = 0;
            break;
          }
        }
      }
    }
  }
  while (stack.count) {
    rn_task *t = __unsafe_forge_single(rn_task *, (void *)npdf_worklist_pop(&stack));
    npdf_value_destroy(&t->dest);
    free(t);
  }
  npdf_worklist_destroy(&stack);
  return ok;
}

/* --- writing --- */

static void put_number(npdf_buffer *b, const char *__null_terminated _Noescape before, uint64_t v,
                       const char *__null_terminated _Noescape after) {
  char text[32];
  npdf_buffer_puts(b, before);
  snprintf(text, sizeof(text), "%llu", (unsigned long long)v);
  npdf_buffer_puts(b, text);
  npdf_buffer_puts(b, after);
}

/* Write a value, whose references are new ones, as object `number`. */
static int write_object(copier *c, uint32_t number, npdf_value *v) {
  if (number >= c->offset_cap) {
    const size_t from = c->offset_cap;
    if (!grow_offsets(c, number)) return 0;
    for (size_t i = from; i < c->offset_cap; ++i) offsets_of(c)[i] = 0;
  }
  offsets_of(c)[number] = c->b.size;
  put_number(&c->b, "", number, " 0 obj\n");
  int ok;
  if (v->kind == NPDF_VALUE_STREAM) {
    npdf_value *dict = npdf_value_stream_dict(v);
    size_t n = npdf_value_stream_size(v);
    ok = dict && put_integer(dict, "Length", (int64_t)n) && npdf_value_serialize(dict, &c->b);
    npdf_buffer_puts(&c->b, "\nstream\n");
    if (n) npdf_buffer_append(&c->b, npdf_bytes_view(npdf_value_stream_data(v), n), n);
    npdf_buffer_puts(&c->b, "\nendstream");
  } else if (v->kind == NPDF_VALUE_UNDEFINED) {
    ok = npdf_buffer_puts(&c->b, "null");
  } else {
    ok = npdf_value_serialize(v, &c->b);
  }
  npdf_buffer_puts(&c->b, "\nendobj\n");
  return ok && !c->b.failed;
}

/* --- annotations and form fields --- */

/* Whether a link leads to a page that is not in the output. */
static int leads_out(copier *c, size_t in, const npdf_value *annot, int *out) {
  source *s = source_of(c, in);
  *out = 0;
  if (!entry_is(s, annot, "Subtype", "Link")) return 1;
  npdf_value to, dest;
  size_t page = NONE;
  npdf_value_init(&dest);
  int ok = copy_target(s, annot, &to) && find_dest(s, &to, &dest, &page);
  *out = page != NONE && !page_number(c, in, page);
  npdf_value_destroy(&dest);
  npdf_value_destroy(&to);
  return ok;
}

static int add_node(copier *c, size_t in, uint64_t key, uint32_t number,
                    const npdf_value *v, size_t *index) {
  if (!grow_nodes(c)) return 0;
  const source *s = source_of(c, in);
  node *n = &nodes_of(c)[*index = c->node_count++];
  n->parent = NONE;
  n->scope = in;
  n->key = key;
  n->number = number;
  n->old_place = n->new_place = -1;
  n->is_signature = entry_is(s, v, "FT", "Sig");
  n->has_value = has_entry(v, "V");
  n->is_field = has_entry(v, "T") || has_entry(v, "FT");
  return 1;
}

/* Take a widget into the output, and the fields above it. */
static int add_widget(copier *c, size_t in, uint64_t key, const npdf_value *widget) {
  source *s = source_of(c, in);
  npdf_value v;
  npdf_value_init(&v);
  if (!npdf_value_copy(&v, widget)) {
    npdf_value_destroy(&v);
    return 0;
  }
  size_t below = NONE;
  int ok = 1;
  s->has_fields = 1;
  for (int depth = 0; ok && depth < PAGES_MAX_DEPTH; ++depth) {
    const npdf_imap_entry *e = npdf_imap_get(&scope_at(c, in)->own, key);
    if (e && e->v1) { /* a field that is there already */
      size_t here = (size_t)e->v1 - 1, up = here;
      for (int i = 0; up != NONE && up != below && i < PAGES_MAX_DEPTH; ++i) up = nodes_of(c)[up].parent;
      if (below != NONE && up != below) nodes_of(c)[below].parent = here;
      else if (below != NONE) ok = push_reference(&c->roots, nodes_of(c)[below].number);
      below = NONE;
      break;
    }
    uint32_t number = e ? (uint32_t)e->v0 : 0;
    size_t here = NONE;
    ok = (number || add_todo(c, in, key, &number)) && add_node(c, in, key, number, &v, &here) &&
         npdf_imap_set(&scope_at(c, in)->own, key, number, here + 1);
    if (!ok) break;
    if (below != NONE) {
      nodes_of(c)[below].parent = here;
      nodes_of(c)[here].is_field = 1;
    }
    below = here;
    const npdf_value *parent = npdf_value_dict_get_const(&v, "Parent");
    if (!parent || parent->kind != NPDF_VALUE_REFERENCE) break;
    key = key_of(parent);
    npdf_value up;
    load(source_of(c, in), key, &up);
    npdf_value_destroy(&v);
    npdf_value_init(&v);
    npdf_value_move(&v, &up);
    if (v.kind != NPDF_VALUE_DICT || npdf_imap_contains(&source_of(c, in)->page_of, key >> 32))
      break;
  }
  if (ok && below != NONE && nodes_of(c)[below].is_field)
    ok = push_reference(&c->roots, nodes_of(c)[below].number);
  npdf_value_destroy(&v);
  return ok;
}

/* Take note of a page's annotations, before anything refers to them. */
static int add_annotations(copier *c, size_t in, const npdf_value *page) {
  source *s = source_of(c, in);
  npdf_value annots;
  entry(s, page, "Annots", &annots);
  size_t n = annots.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&annots) : 0;
  int ok = 1;
  for (size_t i = 0; ok && i < n; ++i) {
    const npdf_value *ref = npdf_value_array_get_const(&annots, i);
    if (!ref || ref->kind != NPDF_VALUE_REFERENCE ||
        npdf_imap_contains(&scope_at(c, in)->own, key_of(ref)) ||
        npdf_imap_contains(&source_of(c, in)->page_of, ref->ref.object_number))
      continue;
    npdf_value v;
    load(source_of(c, in), key_of(ref), &v);
    if (v.kind == NPDF_VALUE_DICT) {
      int out = 0;
      uint32_t number = 0;
      ok = leads_out(c, in, &v, &out);
      if (ok && out) {
        ++c->report.dropped_links;
      } else if (ok && entry_is(source_of(c, in), &v, "Subtype", "Widget")) {
        ok = add_widget(c, in, key_of(ref), &v);
      } else if (ok) {
        ok = add_todo(c, in, key_of(ref), &number) &&
             npdf_imap_set(&scope_at(c, in)->own, key_of(ref), number, 0);
      }
    }
    npdf_value_destroy(&v);
  }
  npdf_value_destroy(&annots);
  return ok;
}

/* Use the new names of fonts in a default appearance such as "/Helv 0 Tf". */
static int rename_fonts(const source *s, npdf_value *dict) {
  npdf_value da;
  entry(s, dict, "DA", &da);
  int ok = 1;
  if (da.kind == NPDF_VALUE_STRING && npdf_value_dict_length(&s->fonts)) {
    size_t n = npdf_value_string_size(&da);
    const uint8_t *__bidi_indexable t = npdf_bytes_view(npdf_value_string_data(&da), n);
    npdf_buffer b = {0};
    int changed = 0;
    for (size_t i = 0; i < n;) {
      size_t end = i + 1;
      if (t[i] == '/') {
        while (end < n && t[end] > ' ' && !strchr("/[]()<>{}%", t[end])) ++end;
        char name[128];
        const npdf_value *other = NULL;
        if (end - i <= sizeof(name)) {
          for (size_t k = i + 1; k < end; ++k) name[k - i - 1] = (char)t[k];
          name[end - i - 1] = '\0';
          other = npdf_value_dict_get_const(&s->fonts, name);
        }
        const char *_Nullable __null_terminated fresh = other ? npdf_value_name(other) : NULL;
        if (fresh) {
          npdf_buffer_puts(&b, "/");
          npdf_buffer_puts(&b, fresh);
          changed = 1;
          i = end;
          continue;
        }
      }
      npdf_buffer_append(&b, t + i, end - i);
      i = end;
    }
    npdf_value v;
    npdf_value_init(&v);
    if (changed) ok = take_string(&v, &b) && npdf_value_dict_set(dict, "DA", &v);
    npdf_value_destroy(&v);
    drop_buffer(&b);
  }
  npdf_value_destroy(&da);
  return ok;
}

/* Give a top-level field a name that no other one has. */
static int name_field(copier *c, size_t in, npdf_value *field) {
  npdf_value t;
  entry(source_of(c, in), field, "T", &t);
  size_t n = t.kind == NPDF_VALUE_STRING ? npdf_value_string_size(&t) : 0;
  char *_Nullable _Owned __null_terminated name =
      npdf_pdf_string(npdf_bytes_view(n ? npdf_value_string_data(&t) : NULL, n), n);
  npdf_value_destroy(&t);
  if (!name) return 0;
  int ok = 1;
  uint64_t hash = hash_of_text(name);
  if (npdf_imap_contains(&c->names, hash)) {
    /* so that a thousand copies do not try a million names */
    const npdf_imap_entry *e = npdf_imap_get(&c->names, hash);
    char suffix[24];
    uint64_t next = e ? e->v0 : 1, h = hash;
    while (npdf_imap_contains(&c->names, h)) {
      snprintf(suffix, sizeof(suffix), "_%llu", (unsigned long long)++next);
      h = hash_more(hash, suffix);
    }
    npdf_buffer b = {0};
    npdf_buffer_puts(&b, name);
    npdf_buffer_puts(&b, suffix);
    char *_Nullable _Owned __null_terminated fresh = npdf_buffer_take(&b);
    ok = fresh && npdf_dict_set_text(field, "T", fresh) &&
         npdf_imap_set(&c->names, hash, next, 0) && npdf_imap_set(&c->names, h, 1, 0);
    free(fresh);
    ++c->report.renamed_fields;
  } else {
    ok = npdf_imap_set(&c->names, hash, 1, 0);
  }
  free(name);
  return ok;
}

/* The states of a button that go by `/Opt` are called after the place of its widget. */
static int has_state(const source *s, const npdf_value *widget, size_t place) {
  char name[24];
  snprintf(name, sizeof(name), "%zu", place);
  npdf_value ap, normal;
  entry(s, widget, "AP", &ap);
  entry(s, &ap, "N", &normal);
  int has = normal.kind == NPDF_VALUE_DICT && has_entry(&normal, name);
  npdf_value_destroy(&normal);
  npdf_value_destroy(&ap);
  return has;
}

/* Where buttons were left out, those that stay move up. */
static int place_buttons(copier *c) {
  const size_t count = c->node_count;
  for (size_t n = 0; n < count; ++n) {
    const node field = nodes_of(c)[n];
    if (!field.key) continue;
    source *s = &sources_of(c)[scope_at(c, field.scope)->source];
    npdf_value v, kids, opt;
    load(s, field.key, &v);
    entry(s, &v, "Kids", &kids);
    entry(s, &v, "Opt", &opt);
    size_t total = kids.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&kids) : 0;
    int named = total && total <= INT32_MAX && opt.kind == NPDF_VALUE_ARRAY &&
                npdf_value_array_length(&opt) == total && !entry_is(s, &v, "FT", "Ch");
    for (int pass = 0; named && pass < 2; ++pass) { /* look at all before changing any */
      int place = 0;
      for (size_t i = 0; named && i < total; ++i) {
        const npdf_value *kid = npdf_value_array_get_const(&kids, i);
        const npdf_imap_entry *e =
            kid && kid->kind == NPDF_VALUE_REFERENCE
                ? npdf_imap_get(&scope_at(c, field.scope)->own, key_of(kid)) : NULL;
        if (!e || !e->v1 || nodes_of(c)[(size_t)e->v1 - 1].parent != n) continue;
        node *k = &nodes_of(c)[(size_t)e->v1 - 1];
        if (pass) {
          k->old_place = (int)i;
          k->new_place = place++;
        } else {
          npdf_value widget;
          load(s, key_of(kid), &widget);
          named = has_state(s, &widget, i);
          npdf_value_destroy(&widget);
        }
      }
    }
    npdf_value_destroy(&opt);
    npdf_value_destroy(&kids);
    npdf_value_destroy(&v);
  }
  return 1;
}

/* Call the state `from` of a widget `to`. */
static int rename_state(const source *s, npdf_value *widget, int from, int to) {
  char was[16], is[16];
  snprintf(was, sizeof(was), "%d", from);
  snprintf(is, sizeof(is), "%d", to);
  static const char *const __null_terminated kinds[] = {"N", "D", "R"};
  npdf_value ap;
  entry(s, widget, "AP", &ap);
  int ok = 1;
  for (size_t i = 0; ok && ap.kind == NPDF_VALUE_DICT && i < 3; ++i) {
    npdf_value states, fresh;
    entry(s, &ap, kinds[i], &states);
    npdf_value_init(&fresh);
    npdf_value_set_dict(&fresh);
    size_t n = states.kind == NPDF_VALUE_DICT ? npdf_value_dict_length(&states) : 0;
    for (size_t k = 0; ok && k < n; ++k) {
      const char *_Nullable __null_terminated name = key_at(&states, k);
      if (!name) continue;
      npdf_value v;
      npdf_value_init(&v);
      ok = copy_at(&states, k, &v) &&
           (strcmp(name, was) == 0 ? npdf_value_dict_set(&fresh, is, &v)
                                   : npdf_value_dict_set(&fresh, name, &v));
      npdf_value_destroy(&v);
    }
    if (ok && n) ok = put(&ap, kinds[i], &fresh);
    npdf_value_destroy(&fresh);
    npdf_value_destroy(&states);
  }
  if (ok && ap.kind == NPDF_VALUE_DICT) ok = put(widget, "AP", &ap);
  npdf_value_destroy(&ap);
  if (ok && entry_is(s, widget, "AS", was)) ok = put_name(widget, "AS", is);
  return ok;
}

/* The same for the value of the buttons' field, whose kids are given. */
static int rename_value(const copier *c, size_t in, npdf_value *field, const npdf_value *kids) {
  size_t total = npdf_value_array_length(kids);
  int named = 0;
  for (size_t i = 0; i < total; ++i) {
    const npdf_value *kid = npdf_value_array_get_const(kids, i);
    const npdf_imap_entry *e = kid && kid->kind == NPDF_VALUE_REFERENCE
                                   ? npdf_imap_get(&scope_at(c, in)->own, key_of(kid)) : NULL;
    if (!e || !e->v1) continue;
    const node k = nodes_of(c)[(size_t)e->v1 - 1];
    if (k.old_place != (int)i) continue;
    named = 1;
    char was[16], is[16];
    snprintf(was, sizeof(was), "%d", k.old_place);
    snprintf(is, sizeof(is), "%d", k.new_place);
    if (entry_is(source_of(c, in), field, "V", was)) return put_name(field, "V", is);
  }
  return !named || !has_entry(field, "V") || put_name(field, "V", "Off");
}

/* Change a field or widget to fit the output. `n` is its place in c->nodes. */
static int fit_field(copier *c, size_t in, size_t n, npdf_value *v) {
  source *s = source_of(c, in);
  const node here = nodes_of(c)[n];
  int is_signature = 0, has_value = 0;
  size_t up = n;
  for (int i = 0; up != NONE && i < PAGES_MAX_DEPTH; ++i) {
    is_signature |= nodes_of(c)[up].is_signature;
    has_value |= nodes_of(c)[up].has_value;
    up = nodes_of(c)[up].parent;
  }
  if (is_signature && has_value) { /* it was for another file, so do not look signed */
    if (here.has_value) c->report.losses |= NPDF_PAGES_NO_SIGNATURES;
    drop_entry(v, "V");
    drop_entry(v, "AP");
  }
  npdf_value kids, opt;
  entry(s, v, "Kids", &kids);
  entry(s, v, "Opt", &opt);
  int ok = 1;
  if (kids.kind == NPDF_VALUE_ARRAY) {
    /* The choices of radio buttons are listed in the order of the buttons. */
    size_t count = npdf_value_array_length(&kids);
    int paired = opt.kind == NPDF_VALUE_ARRAY && npdf_value_array_length(&opt) == count &&
                 !entry_is(s, v, "FT", "Ch");
    if (paired) ok = rename_value(c, in, v, &kids);
    for (size_t i = 0; i < count; ++i) {
      npdf_value *kid = npdf_value_array_get(&kids, i);
      if (!kid) continue;
      const npdf_imap_entry *e =
          kid->kind == NPDF_VALUE_REFERENCE ? npdf_imap_get(&scope_at(c, in)->own, key_of(kid)) : NULL;
      if (e && e->v1 && nodes_of(c)[(size_t)e->v1 - 1].parent == n) continue;
      make_null(kid);
      npdf_value *choice = paired ? npdf_value_array_get(&opt, i) : NULL;
      if (choice) make_null(choice);
    }
    ok = ok && squeeze(&kids) && put(v, "Kids", &kids);
    if (ok && paired) ok = squeeze(&opt) && put(v, "Opt", &opt);
  }
  npdf_value_destroy(&kids);
  npdf_value_destroy(&opt);
  if (ok && here.old_place != here.new_place)
    ok = rename_state(s, v, here.old_place, here.new_place);
  if (ok && here.parent == NONE) {
    drop_entry(v, "Parent");
    if (here.is_field) {
      /* What the whole form had set is now up to each field. */
      npdf_value da, q;
      entry(s, &s->form, "DA", &da);
      if (da.kind == NPDF_VALUE_STRING && !has_entry(v, "DA")) ok = put(v, "DA", &da);
      entry(s, &s->form, "Q", &q);
      if (ok && q.kind == NPDF_VALUE_NUMBER && !has_entry(v, "Q")) ok = put(v, "Q", &q);
      npdf_value_destroy(&da);
      npdf_value_destroy(&q);
      ok = ok && name_field(c, in, v);
      ++c->report.fields;
    }
  }
  return ok;
}

/* An annotation, wherever it is written. */
static int fit_annotation(copier *c, size_t in, size_t n, npdf_value *v) {
  return (n == NONE || fit_field(c, in, n, v)) && rename_fonts(source_of(c, in), v);
}

/* --- pages --- */

static int number_at(const source *s, const npdf_value *array, size_t i, double *out) {
  const npdf_value *item = npdf_value_array_get_const(array, i);
  npdf_value v;
  npdf_value_init(&v);
  int ok = item && resolve(s, item, &v) && v.kind == NPDF_VALUE_NUMBER;
  if (ok) *out = npdf_value_as_real(&v);
  npdf_value_destroy(&v);
  return ok && isfinite(*out);
}

static int read_box(const source *s, const npdf_value *page,
                    const char *__null_terminated _Noescape key, double box[4]) {
  npdf_value v;
  entry(s, page, key, &v);
  double b[4] = {0};
  int ok = v.kind == NPDF_VALUE_ARRAY && npdf_value_array_length(&v) >= 4;
  for (size_t i = 0; ok && i < 4; ++i) ok = number_at(s, &v, i, &b[i]);
  npdf_value_destroy(&v);
  if (!ok || b[0] == b[2] || b[1] == b[3]) return 0;
  box[0] = fmin(b[0], b[2]);
  box[1] = fmin(b[1], b[3]);
  box[2] = fmax(b[0], b[2]);
  box[3] = fmax(b[1], b[3]);
  return 1;
}

static int put_box(npdf_value *page, const char *__null_terminated _Noescape key,
                   const double box[4]) {
  npdf_value v, item;
  npdf_value_init(&v);
  npdf_value_init(&item);
  npdf_value_set_array(&v);
  int ok = 1;
  for (size_t i = 0; ok && i < 4; ++i) {
    npdf_value_set_real(&item, box[i]);
    ok = push(&v, &item);
  }
  ok = ok && npdf_value_dict_set(page, key, &v);
  npdf_value_destroy(&v);
  return ok;
}

static int fit_boxes(copier *c, size_t in, const npdf_page_pick *pick, npdf_value *page) {
  const source *s = source_of(c, in);
  double media[4] = {0, 0, 612, 792};
  if (!read_box(s, page, "MediaBox", media) && !put_box(page, "MediaBox", media)) return 0;
  if (pick->cropped) {
    double crop[4];
    for (size_t i = 0; i < 4; ++i) {
      if (!isfinite(pick->crop[i])) return fail(c, "the crop is not a rectangle");
      crop[i] = i < 2 ? fmax(pick->crop[i], media[i]) : fmin(pick->crop[i], media[i]);
    }
    if (crop[0] >= crop[2] || crop[1] >= crop[3]) return fail(c, "the crop is outside the page");
    if (!put_box(page, "CropBox", crop)) return 0;
    drop_entry(page, "BleedBox");
    drop_entry(page, "TrimBox");
    drop_entry(page, "ArtBox");
  }
  npdf_value r;
  entry(s, page, "Rotate", &r);
  int64_t turned = r.kind == NPDF_VALUE_NUMBER ? npdf_value_as_integer(&r) % 360 : 0;
  npdf_value_destroy(&r);
  if (pick->turn % 90) return fail(c, "pages can only be turned by multiples of 90 degrees");
  if (pick->turn) return put_integer(page, "Rotate", ((turned + pick->turn % 360) % 360 + 360) % 360);
  return 1;
}

/* The names in a content stream, wherever they are: rather too many than too few. */
static int find_names(const uint8_t *__counted_by(size) data, size_t size, npdf_imap *names) {
  for (size_t i = 0; i < size; ++i) {
    if (data[i] != '/') continue;
    uint64_t h = 14695981039346656037ull;
    size_t k = i + 1;
    for (; k < size && data[k] > ' ' && !strchr("/[]()<>{}%", data[k]); ++k) {
      unsigned ch = data[k];
      if (ch == '#' && k + 2 < size) {
        unsigned value = 0, good = 1;
        for (size_t j = 1; j < 3; ++j) {
          unsigned d = data[k + j];
          if (d >= '0' && d <= '9') d -= '0';
          else if ((d | 32) >= 'a' && (d | 32) <= 'f') d = (d | 32) - 'a' + 10;
          else good = 0;
          value = value * 16 + d;
        }
        if (good) {
          ch = value & 255;
          k += 2;
        }
      }
      h = (h ^ ch) * 1099511628211ull;
    }
    if (!npdf_imap_set(names, h, 1, 0)) return 0;
    i = k - 1;
  }
  return 1;
}

/* Whether a resource is content that may use names from the page's resources. */
static int looks_up(const source *s, const npdf_value *resource) {
  npdf_value v, own;
  npdf_value_init(&v);
  int does = 0;
  if (resolve(s, resource, &v)) {
    const npdf_value *stream = npdf_value_stream_dict_const(&v);
    npdf_value_init(&own);
    if (stream && !entry_is(s, stream, "Subtype", "Image")) {
      entry(s, stream, "Resources", &own);
      does = own.kind != NPDF_VALUE_DICT;
    } else if (v.kind == NPDF_VALUE_DICT && has_entry(&v, "CharProcs")) {
      entry(s, &v, "Resources", &own);
      does = own.kind != NPDF_VALUE_DICT;
    }
    npdf_value_destroy(&own);
  }
  npdf_value_destroy(&v);
  return does;
}

/* Pages often share one list of resources. Take out what this page does not use, which
 * may show what is on others. */
static int trim_resources(source *s, npdf_value *page) {
  static const char *const __null_terminated kinds[] = {
      "XObject", "Font", "ExtGState", "Pattern", "Shading", "ColorSpace", "Properties"};
  if (npdf_imap_count(&s->copies) == npdf_document_page_count(doc_of(s))) return 1;
  npdf_decoded_stream d = {0};
  uint32_t failed = 0;
  npdf_imap names = {0};
  npdf_value all;
  entry(s, page, "Resources", &all);
  int ok = 1;
  int sure = (npdf_page_decode_contents(doc_of(s), page, &d, &failed) || !has_entry(page, "Contents")) &&
             !failed && all.kind == NPDF_VALUE_DICT;
  if (sure) ok = find_names(npdf_bytes_view(d.data, d.size), d.size, &names);
  for (size_t i = 0; ok && sure && i < 7; ++i) {
    npdf_value group;
    entry(s, &all, kinds[i], &group);
    size_t n = group.kind == NPDF_VALUE_DICT ? npdf_value_dict_length(&group) : 0;
    for (size_t k = 0; sure && k < n; ++k) {
      const char *_Nullable __null_terminated name = key_at(&group, k);
      if (!name) continue;
      if (npdf_imap_contains(&names, hash_of_text(name)) || strncmp(name, "Default", 7) == 0)
        sure = i > 3 || i == 2 || !looks_up(s, value_at(&group, k));
      else
        make_null(value_at(&group, k));
    }
    if (sure && n) ok = put(&all, kinds[i], &group);
    npdf_value_destroy(&group);
  }
  if (ok && sure) ok = put(page, "Resources", &all);
  npdf_value_destroy(&all);
  npdf_imap_destroy(&names);
  npdf_decoded_stream_destroy(&d);
  return ok;
}

static int write_page(copier *c, const npdf_page_pick *pick, size_t in, uint32_t number) {
  source *s = source_of(c, in);
  npdf_value page, annots;
  if (!npdf_document_get_page(doc_of(s), pick->page, &page)) {
    npdf_value_destroy(&page);
    return fail(c, "a page cannot be read");
  }
  entry(s, &page, "Annots", &annots);
  int ok = fit_boxes(c, in, pick, &page) && trim_resources(source_of(c, in), &page);
  size_t n = annots.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&annots) : 0;
  for (size_t i = 0; ok && i < n; ++i) {
    npdf_value *a = npdf_value_array_get(&annots, i);
    if (!a) continue;
    if (a->kind == NPDF_VALUE_REFERENCE) {
      if (!npdf_imap_contains(&scope_at(c, in)->own, key_of(a))) make_null(a);
      continue;
    }
    int out = 0;
    if (a->kind != NPDF_VALUE_DICT) {
      make_null(a);
      continue;
    }
    ok = leads_out(c, in, a, &out);
    if (out) {
      ++c->report.dropped_links;
      make_null(a);
      continue;
    }
    /* Widgets must be objects of their own. */
    const int widget = entry_is(source_of(c, in), a, "Subtype", "Widget");
    uint32_t own = c->next;
    size_t place = NONE;
    if (ok && widget) {
      drop_entry(a, "Parent"); /* it would not know this widget */
      ok = c->next < INT32_MAX && add_node(c, in, 0, own, a, &place);
      ++c->next;
      source_of(c, in)->has_fields = 1;
      if (ok && nodes_of(c)[place].is_field) ok = push_reference(&c->roots, own);
    }
    ok = ok && fit_annotation(c, in, place, a) && renumber(c, in, a, 0);
    if (ok && has_entry(a, "P")) ok = put_reference(a, "P", number);
    if (ok && widget) {
      ok = write_object(c, own, a);
      npdf_value_destroy(a);
      npdf_value_init(a);
      npdf_value_set_reference(a, 0, 0);
      a->ref.object_number = own;
      a->ref.generation = UINT16_MAX; /* marks a new number */
    }
  }
  if (ok && n) {
    npdf_value list;
    npdf_value_init(&list);
    npdf_value_set_array(&list);
    for (size_t i = 0; ok && i < n; ++i) {
      npdf_value *a = npdf_value_array_get(&annots, i);
      if (!a || a->kind == NPDF_VALUE_NULL) continue;
      if (a->kind == NPDF_VALUE_REFERENCE) {
        if (a->ref.generation != UINT16_MAX) ok = renumber(c, in, a, 0);
        else a->ref.generation = 0;
      }
      ok = ok && push(&list, a);
    }
    npdf_value_destroy(&annots);
    npdf_value_init(&annots);
    npdf_value_move(&annots, &list);
  }
  drop_entry(&page, "Annots");
  drop_entry(&page, "Parent");
  drop_entry(&page, "B"); /* article threads */
  if (has_name(npdf_value_dict_get_const(&page, "Tabs"), "S")) drop_entry(&page, "Tabs");
  ok = ok && renumber(c, in, &page, 0) && put_name(&page, "Type", "Page") &&
       put_reference(&page, "Parent", 2);
  if (ok && n) ok = put(&page, "Annots", &annots);
  ok = ok && write_object(c, number, &page);
  npdf_value_destroy(&annots);
  npdf_value_destroy(&page);
  return ok;
}

/* Whether an object belongs to a part of the document that is not copied, and is
 * only reached by a detour. */
static int stays_behind(const source *s, const npdf_value *v) {
  if (v->kind != NPDF_VALUE_DICT) return 0;
  npdf_value type, rect;
  entry(s, v, "Type", &type);
  int is = has_name(&type, "Page") || has_name(&type, "Pages") || has_name(&type, "Catalog") ||
           has_name(&type, "Annot") || has_name(&type, "StructTreeRoot") ||
           has_name(&type, "StructElem") || has_name(&type, "Outlines");
  npdf_value_destroy(&type);
  entry(s, v, "Rect", &rect);
  is = is || (rect.kind == NPDF_VALUE_ARRAY && has_entry(v, "Subtype")) ||
       (has_entry(v, "FT") && has_entry(v, "T")) || (has_entry(v, "T") && has_entry(v, "Kids"));
  npdf_value_destroy(&rect);
  return is;
}

/* Copy everything that has a number but was not written yet. */
static int copy_objects(copier *c) {
  while (c->done < c->todo_count) {
    const todo t = todos_of(c)[c->done++];
    source *s = &sources_of(c)[scope_at(c, t.scope)->source];
    const npdf_imap_entry *e = npdf_imap_get(&scope_at(c, t.scope)->own, t.key);
    const int own = e && e->v0 == t.number;
    const size_t place = own && e->v1 ? (size_t)e->v1 - 1 : NONE;
    npdf_value v;
    load(s, t.key, &v);
    int ok = 1;
    if (own) {
      ok = v.kind != NPDF_VALUE_DICT || fit_annotation(c, t.scope, place, &v);
    } else if (stays_behind(s, &v)) {
      make_null(&v);
    } else if (v.kind == NPDF_VALUE_STREAM && !decrypt(s, &v, (uint32_t)(t.key >> 32))) {
      ++s->unreadable;
      make_null(&v);
    }
    ok = ok && renumber(c, t.scope, &v, 0) && write_object(c, t.number, &v);
    npdf_value_destroy(&v);
    if (!ok) return 0;
  }
  return 1;
}

/* --- the form as a whole --- */

/* Whether two resources are the same, going by what they consist of. */
static int same_resource(const source *a, const npdf_value *x, const source *b,
                         const npdf_value *y) {
  npdf_value v, w;
  npdf_value_init(&v);
  npdf_value_init(&w);
  npdf_buffer p = {0}, q = {0};
  int same = resolve(a, x, &v) && resolve(b, y, &w) && v.kind == NPDF_VALUE_DICT &&
             w.kind == NPDF_VALUE_DICT;
  /* Only standard fonts of different files are easy to compare. */
  static const char *const __null_terminated parts[] = {"FontDescriptor", "DescendantFonts",
                                                        "CharProcs", "ToUnicode"};
  for (size_t i = 0; same && i < 4; ++i) same = !has_entry(&v, parts[i]) && !has_entry(&w, parts[i]);
  static const char *const __null_terminated keys[] = {"Subtype", "BaseFont", "Encoding"};
  for (size_t i = 0; same && i < 3; ++i) {
    npdf_value s, t;
    entry(a, &v, keys[i], &s);
    entry(b, &w, keys[i], &t);
    same = s.kind == t.kind &&
           (s.kind == NPDF_VALUE_UNDEFINED ||
            (npdf_value_serialize(&s, &p) && npdf_value_serialize(&t, &q) && same_buffers(&p, &q)));
    npdf_value_destroy(&s);
    npdf_value_destroy(&t);
  }
  drop_buffer(&p);
  drop_buffer(&q);
  npdf_value_destroy(&v);
  npdf_value_destroy(&w);
  return same;
}

/* Add the resources for filling in the fields of source `i` to `all`, with new names for
 * fonts whose name is taken. Its originals are in `from`, by name: source and value. */
static int merge_resources(copier *c, size_t i, npdf_value *all, npdf_value *from,
                           npdf_imap *origin) {
  source *s = &sources_of(c)[i];
  const size_t in = first_scope(c, i);
  npdf_value dr;
  entry(s, &s->form, "DR", &dr);
  size_t kinds = dr.kind == NPDF_VALUE_DICT ? npdf_value_dict_length(&dr) : 0;
  const npdf_dict_entry *__bidi_indexable k = kinds ? npdf_value_dict_entries(&dr) : NULL;
  int ok = 1;
  for (size_t a = 0; ok && k && a < kinds; ++a) {
    const char *_Nullable __null_terminated kind = NULL;
    kind = k[a].key;
    if (!kind) continue;
    npdf_value group, copy;
    npdf_value_init(&group);
    npdf_value_init(&copy);
    resolve(&sources_of(c)[i], &k[a].value, &group);
    if (group.kind != NPDF_VALUE_DICT) { /* /ProcSet */
      npdf_value_destroy(&group);
      continue;
    }
    if (!has_entry(all, kind)) {
      npdf_value_set_dict(&copy);
      ok = put(all, kind, &copy);
    }
    npdf_value *to = npdf_value_dict_get(all, kind);
    const int fonts = strcmp(kind, "Font") == 0;
    size_t n = npdf_value_dict_length(&group);
    const npdf_dict_entry *__bidi_indexable e = n ? npdf_value_dict_entries(&group) : NULL;
    for (size_t j = 0; ok && to && e && j < n; ++j) {
      const char *_Nullable __null_terminated name = NULL;
      name = e[j].key;
      if (!name || e[j].value.kind == NPDF_VALUE_NULL) continue;
      char fresh[160];
      snprintf(fresh, sizeof(fresh), "%s", name);
      if (npdf_value_dict_get_const(to, name)) {
        if (!fonts) continue; /* nothing refers to those */
        const npdf_imap_entry *was = npdf_imap_get(origin, hash_of_text(name));
        const npdf_value *other = npdf_value_dict_get_const(from, name);
        if (was && other && same_resource(&sources_of(c)[(size_t)was->v0], other, &sources_of(c)[i],
                                          &e[j].value))
          continue;
        if (strlen(name) > 120) continue;
        int more = 2;
        do snprintf(fresh, sizeof(fresh), "%s_%d", name, more++);
        while (npdf_value_dict_get_const(to, fresh));
        ok = put_name(&sources_of(c)[i].fonts, name, fresh);
      }
      if (ok && fonts) {
        ok = npdf_value_copy(&copy, &e[j].value) && put(from, fresh, &copy) &&
             npdf_imap_set(origin, hash_of_text(fresh), i, 0);
      }
      ok = ok && npdf_value_copy(&copy, &e[j].value) &&
           renumber(c, in, &copy, 0) && put(to, fresh, &copy);
      npdf_value_destroy(&copy);
      npdf_value_init(&copy);
    }
    npdf_value_destroy(&copy);
    npdf_value_destroy(&group);
  }
  npdf_value_destroy(&dr);
  return ok;
}

/* The interactive form, without its fields: resources and the like. */
static int start_form(copier *c, npdf_value *form) {
  npdf_value resources, from;
  npdf_imap origin = {0};
  npdf_value_init(&resources);
  npdf_value_init(&from);
  npdf_value_set_dict(&resources);
  npdf_value_set_dict(&from);
  int ok = 1, redraw = 0;
  for (size_t i = 0; ok && i < c->source_count; ++i) {
    source *s = &sources_of(c)[i];
    if (!s->has_fields) continue;
    npdf_value need;
    entry(s, &s->form, "NeedAppearances", &need);
    redraw |= need.kind == NPDF_VALUE_BOOL && need.boolean;
    npdf_value_destroy(&need);
    if (has_entry(&s->form, "XFA")) c->report.losses |= NPDF_PAGES_NO_XFA;
    ok = merge_resources(c, i, &resources, &from, &origin);
  }
  if (ok && npdf_value_dict_length(&resources)) ok = put(form, "DR", &resources);
  if (ok && redraw) {
    npdf_value yes;
    npdf_value_init(&yes);
    npdf_value_set_bool(&yes, 1);
    ok = put(form, "NeedAppearances", &yes);
  }
  npdf_value_destroy(&resources);
  npdf_value_destroy(&from);
  npdf_imap_destroy(&origin);
  return ok;
}

/* Take null items out, and lists with nothing but a heading. */
__unsafe static int prune(npdf_value *v, int depth) {
  (void)depth;
  if (!v || v->kind != NPDF_VALUE_ARRAY) return 1;
  npdf_worklist stack, order;
  npdf_worklist_init(&stack, (size_t)1 << 18);
  npdf_worklist_init(&order, (size_t)1 << 18);
  if (!npdf_worklist_push(&stack, (uintptr_t)v)) {
    npdf_worklist_destroy(&stack);
    npdf_worklist_destroy(&order);
    return 0;
  }
  int ok = 1;
  while (stack.count) {
    npdf_value *cur =
        __unsafe_forge_single(npdf_value *, (void *)npdf_worklist_pop(&stack));
    if (!cur || cur->kind != NPDF_VALUE_ARRAY) continue;
    if (!npdf_worklist_push(&order, (uintptr_t)cur)) {
      ok = 0;
      break;
    }
    size_t n = npdf_value_array_length(cur);
    for (size_t i = n; i > 0; --i) {
      npdf_value *item = npdf_value_array_get(cur, i - 1);
      if (item && item->kind == NPDF_VALUE_ARRAY &&
          !npdf_worklist_push(&stack, (uintptr_t)item)) {
        ok = 0;
        break;
      }
    }
    if (!ok) break;
  }
  while (ok && order.count) {
    npdf_value *cur =
        __unsafe_forge_single(npdf_value *, (void *)npdf_worklist_pop(&order));
    int any = 0;
    size_t n = npdf_value_array_length(cur);
    for (size_t i = 0; i < n; ++i) {
      npdf_value *item = npdf_value_array_get(cur, i);
      if (!item) continue;
      any |= item->kind != NPDF_VALUE_NULL && item->kind != NPDF_VALUE_STRING;
    }
    if (!any) make_null(cur);
    else ok = squeeze(cur);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&order);
  return ok;
}

/* Move the items of `list`, from source `i`, that refer to objects in the output onto the
 * array `to`. */
static int add_known(copier *c, size_t i, npdf_value *list, npdf_value *to) {
  if (list->kind != NPDF_VALUE_ARRAY) return 1;
  c->known_only = 1;
  int ok = renumber(c, first_scope(c, i), list, 0) && prune(list, 0);
  c->known_only = 0;
  for (size_t k = 0; ok && list->kind == NPDF_VALUE_ARRAY && k < npdf_value_array_length(list); ++k) {
    npdf_value *item = npdf_value_array_get(list, k);
    if (item) ok = push(to, item);
  }
  return ok;
}

static int finish_form(copier *c, npdf_value *form) {
  npdf_value order;
  npdf_value_init(&order);
  npdf_value_set_array(&order);
  int ok = 1;
  for (size_t i = 0; ok && i < c->source_count; ++i) { /* fields to calculate */
    npdf_value list;
    entry(&sources_of(c)[i], &sources_of(c)[i].form, "CO", &list);
    ok = add_known(c, i, &list, &order);
    npdf_value_destroy(&list);
  }
  if (ok && npdf_value_array_length(&order)) ok = put(form, "CO", &order);
  npdf_value_destroy(&order);
  return ok && put(form, "Fields", &c->roots);
}

/* --- layers --- */

/* Layers must stay as they are: without this, all of them would show. */
static int write_layers(copier *c, npdf_value *catalog) {
  /* parts of the default configuration; the last three are lists to filter */
  static const char *const __null_terminated keys[] = {"OFF", "Locked", "Order", "RBGroups", "AS"};
  npdf_value groups, d, all, lists[5];
  npdf_value_init(&groups);
  npdf_value_set_array(&groups);
  for (size_t i = 0; i < 5; ++i) {
    npdf_value_init(&lists[i]);
    npdf_value_set_array(&lists[i]);
  }
  npdf_value_init(&d);
  npdf_value_set_dict(&d);
  npdf_value_init(&all);
  npdf_value_set_dict(&all);
  int ok = 1;
  for (size_t i = 0; ok && i < c->source_count; ++i) {
    source *s = &sources_of(c)[i];
    if (!npdf_layers_present(doc_of(s))) continue;
    size_t before = npdf_value_array_length(&groups);
    uint32_t n = npdf_document_layer_count(doc_of(s));
    for (uint32_t k = 0; ok && k < n; ++k) {
      npdf_layer_info info = {0};
      if (!npdf_document_layer_info(doc_of(s), k, &info) || info.heading) continue;
      const npdf_imap_entry *e = npdf_imap_get(&s->shared, (uint64_t)info.object_number << 32);
      if (!e || !e->v0) continue;
      uint32_t number = (uint32_t)e->v0;
      ok = push_reference(&groups, number) &&
           (info.initially_visible || push_reference(&lists[0], number)) &&
           (!info.locked || push_reference(&lists[1], number));
    }
    if (npdf_value_array_length(&groups) == before) continue;
    npdf_value root, properties, config;
    read_catalog(s, &root);
    entry(s, &root, "OCProperties", &properties);
    entry(s, &properties, "D", &config);
    for (size_t k = 2; ok && k < 5; ++k) {
      npdf_value list;
      entry(&sources_of(c)[i], &config, keys[k], &list);
      ok = add_known(c, i, &list, &lists[k]);
      npdf_value_destroy(&list);
    }
    npdf_value_destroy(&config);
    npdf_value_destroy(&properties);
    npdf_value_destroy(&root);
  }
  if (ok && npdf_value_array_length(&groups)) {
    for (size_t i = 0; ok && i < 5; ++i)
      if (npdf_value_array_length(&lists[i])) ok = put(&d, keys[i], &lists[i]);
    ok = ok && put(&all, "OCGs", &groups) && put(&all, "D", &d) &&
         put(catalog, "OCProperties", &all);
  }
  for (size_t i = 0; i < 5; ++i) npdf_value_destroy(&lists[i]);
  npdf_value_destroy(&groups);
  npdf_value_destroy(&d);
  npdf_value_destroy(&all);
  return ok;
}

/* --- bookmarks --- */

typedef struct {
  uint64_t key;
  size_t in;
  size_t parent;
  int whole;
  int depth;
} mark_task;

__unsafe static int mark_task_push(npdf_worklist *stack, uint64_t key, size_t in,
                                   size_t parent, int whole, int depth) {
  mark_task *t = (mark_task *)calloc(1, sizeof(*t));
  if (!t) return 0;
  t->key = key;
  t->in = in;
  t->parent = parent;
  t->whole = whole;
  t->depth = depth;
  if (!npdf_worklist_push(stack, (uintptr_t)t)) {
    free(t);
    return 0;
  }
  return 1;
}

/* Read the bookmarks from `first` on, and those below them. */
__unsafe static int read_bookmarks(copier *c, size_t in, const npdf_value *_Nullable first,
                                   size_t parent, int whole, npdf_imap *seen, int depth) {
  uint64_t first_key = first && first->kind == NPDF_VALUE_REFERENCE ? key_of(first) : 0;
  if (depth > PAGES_MAX_DEPTH || !npdf_imap_get(&sources_of(c)[in].scopes, 0)) return 1;
  if (!first_key) return 1;
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 18);
  if (!mark_task_push(&stack, first_key, in, parent, whole, depth)) {
    npdf_worklist_destroy(&stack);
    return 0;
  }
  int ok = 1;
  while (stack.count && ok) {
    mark_task *t = __unsafe_forge_single(mark_task *, (void *)npdf_worklist_pop(&stack));
    uint64_t key = t->key;
    size_t cur_in = t->in;
    size_t cur_parent = t->parent;
    int cur_whole = t->whole;
    int cur_depth = t->depth;
    free(t);
    if (!key || cur_depth > PAGES_MAX_DEPTH || npdf_imap_contains(seen, key)) continue;
    source *s = &sources_of(c)[cur_in];
    const npdf_imap_entry *scope0 = npdf_imap_get(&s->scopes, 0);
    if (!scope0) continue;
    if (!npdf_imap_set(seen, key, 0, 0) || !grow_marks(c)) {
      ok = 0;
      break;
    }
    npdf_value v;
    load(s, key, &v);
    if (v.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&v);
      continue;
    }
    npdf_value to;
    npdf_value dest;
    size_t page = NONE;
    npdf_value_init(&dest);
    int step_ok = copy_target(s, &v, &to) && find_dest(s, &to, &dest, &page);
    npdf_value_destroy(&dest);
    npdf_value_destroy(&to);
    size_t at = c->mark_count++;
    bookmark *m = &marks_of(c)[at];
    npdf_memset_bytes(m, 0, sizeof(*m));
    npdf_value_init(&m->value);
    m->source = cur_in;
    m->parent = cur_parent;
    m->next = m->previous = m->first = m->last = NONE;
    m->keep = page == NONE ? cur_whole
                           : page_number(c, (size_t)scope0->v0 - 1, page) != 0;
    npdf_value count;
    entry(s, &v, "Count", &count);
    m->closed = count.kind == NPDF_VALUE_NUMBER && npdf_value_as_integer(&count) < 0;
    npdf_value_destroy(&count);
    if (m->keep)
      for (size_t up = cur_parent; up != NONE && !marks_of(c)[up].keep;
           up = marks_of(c)[up].parent)
        marks_of(c)[up].keep = 1;
    const npdf_value *next = npdf_value_dict_get_const(&v, "Next");
    const npdf_value *first_child = npdf_value_dict_get_const(&v, "First");
    uint64_t next_key = next && next->kind == NPDF_VALUE_REFERENCE ? key_of(next) : 0;
    uint64_t child_key =
        first_child && first_child->kind == NPDF_VALUE_REFERENCE ? key_of(first_child) : 0;
    if (next_key && !mark_task_push(&stack, next_key, cur_in, cur_parent, cur_whole, cur_depth))
      ok = 0;
    if (ok && child_key && cur_depth < PAGES_MAX_DEPTH &&
        !mark_task_push(&stack, child_key, cur_in, at, cur_whole, cur_depth + 1))
      ok = 0;
    npdf_value_move(&marks_of(c)[at].value, &v);
    if (!step_ok) ok = 0;
  }
  while (stack.count) {
    mark_task *t = __unsafe_forge_single(mark_task *, (void *)npdf_worklist_pop(&stack));
    free(t);
  }
  npdf_worklist_destroy(&stack);
  return ok;
}

/* `top` is the number of the outline dictionary. */
static int write_bookmark(copier *c, size_t i, uint32_t top) {
  static const char *const __null_terminated keys[] = {"Title", "Dest", "A", "C", "F"};
  static const char *const __null_terminated links[] = {"Parent", "Prev", "Next", "First", "Last"};
  const bookmark *__bidi_indexable m = marks_of(c);
  const size_t to[] = {m[i].parent, m[i].previous, m[i].next, m[i].first, m[i].last};
  uint32_t numbers[5];
  for (size_t k = 0; k < 5; ++k) numbers[k] = to[k] == NONE ? 0 : m[to[k]].number;
  if (!numbers[0]) numbers[0] = top;
  const int64_t shown = m[i].closed ? -(int64_t)m[i].shown : (int64_t)m[i].shown;
  const uint32_t number = m[i].number;
  const size_t in = first_scope(c, m[i].source);
  npdf_value v, part;
  npdf_value_init(&v);
  npdf_value_set_dict(&v);
  int ok = 1;
  for (size_t k = 0; ok && k < 5; ++k) {
    const npdf_value *old = npdf_value_dict_get_const(&m[i].value, keys[k]);
    npdf_value_init(&part);
    if (old) ok = npdf_value_copy(&part, old) && put(&v, keys[k], &part);
    npdf_value_destroy(&part);
  }
  ok = ok && renumber(c, in, &v, 0);
  for (size_t k = 0; ok && k < 5; ++k)
    if (numbers[k]) ok = put_reference(&v, links[k], numbers[k]);
  if (ok && numbers[3]) ok = put_integer(&v, "Count", shown);
  ok = ok && write_object(c, number, &v);
  npdf_value_destroy(&v);
  return ok;
}

static int write_bookmarks(copier *c, npdf_value *catalog) {
  int ok = 1;
  for (size_t i = 0; ok && i < c->source_count; ++i) {
    source *s = &sources_of(c)[i];
    npdf_value root, outlines;
    npdf_imap seen = {0};
    read_catalog(s, &root);
    entry(s, &root, "Outlines", &outlines);
    const int whole = npdf_imap_count(&s->copies) == npdf_document_page_count(doc_of(s));
    if (outlines.kind == NPDF_VALUE_DICT)
      ok = read_bookmarks(c, i, npdf_value_dict_get_const(&outlines, "First"), NONE, whole, &seen, 0);
    npdf_value_destroy(&outlines);
    npdf_value_destroy(&root);
    npdf_imap_destroy(&seen);
  }
  if (!ok) return 0;
  if (!c->mark_count) return 1;
  bookmark *__bidi_indexable m = marks_of(c);
  size_t first = NONE, last = NONE, shown = 0;
  uint32_t top = 0;
  for (size_t i = 0; i < c->mark_count; ++i) {
    if (!m[i].keep) continue;
    if (!top) top = c->next++;
    m[i].number = c->next++;
    if (c->next >= INT32_MAX) return 0;
    ++c->report.bookmarks;
    size_t up = m[i].parent;
    m[i].previous = up == NONE ? last : m[up].last;
    if (m[i].previous != NONE) m[m[i].previous].next = i;
    else if (up == NONE) first = i;
    else m[up].first = i;
    if (up == NONE) last = i;
    else m[up].last = i;
  }
  if (!top) return 1;
  /* Those below come later, so their counts are done. */
  for (size_t i = c->mark_count; i-- > 0;) {
    if (!m[i].keep) continue;
    size_t n = 1 + (m[i].closed ? 0 : m[i].shown);
    if (m[i].parent == NONE) shown += n;
    else m[m[i].parent].shown += n;
  }
  const uint32_t ends[2] = {m[first].number, m[last].number};
  for (size_t i = 0; ok && i < c->mark_count; ++i)
    if (marks_of(c)[i].keep) ok = write_bookmark(c, i, top);
  npdf_value v;
  npdf_value_init(&v);
  npdf_value_set_dict(&v);
  ok = ok && put_name(&v, "Type", "Outlines") && put_reference(&v, "First", ends[0]) &&
       put_reference(&v, "Last", ends[1]) && put_integer(&v, "Count", (int64_t)shown) &&
       write_object(c, top, &v) && put_reference(catalog, "Outlines", top);
  npdf_value_destroy(&v);
  return ok;
}

/* --- page labels --- */

/* Look up once which label each page has. */
static int read_labels(source *s, uint32_t pages) {
  npdf_document *doc = doc_of(s);
  npdf_imap starts = {0};
  const uint32_t n = npdf_document_page_label_count(doc);
  int ok = 1;
  for (uint32_t i = 0; ok && i < n; ++i) {
    npdf_page_label l;
    if (npdf_document_get_page_label(doc, i, &l)) ok = npdf_imap_set(&starts, l.page_index, i, l.start_value);
    npdf_page_label_destroy(&l);
  }
  uint64_t index = 0, value = 0;
  int any = 0;
  for (uint32_t p = 0; ok && n && p < pages; ++p, ++value) {
    const npdf_imap_entry *e = npdf_imap_get(&starts, p);
    if (e) {
      index = e->v0;
      value = e->v1;
      any = 1;
    }
    if (any) ok = npdf_imap_set(&s->labels, p, index, value);
  }
  npdf_imap_destroy(&starts);
  return ok;
}

/* Add the dictionary for a label that starts with `value` to the list. `index` is that of
 * the original one, NONE for plain numbers. */
static int push_label(source *s, size_t index, uint64_t value, npdf_value *list) {
  static const char *const __null_terminated styles[] = {"", "D", "R", "r", "A", "a"};
  npdf_page_label l = {0};
  npdf_value v, prefix;
  npdf_value_init(&v);
  npdf_value_set_dict(&v);
  npdf_value_init(&prefix);
  size_t style = NPDF_PAGE_LABEL_DECIMAL;
  int ok = 1;
  if (index != NONE && npdf_document_get_page_label(doc_of(s), (uint32_t)index, &l)) {
    style = (size_t)l.style;
    if (l.prefix) {
      size_t n = strlen(l.prefix);
      ok = npdf_value_set_string(
               &prefix, npdf_bytes_view(__null_terminated_to_indexable(l.prefix), n), n) &&
           put(&v, "P", &prefix);
    }
  }
  if (ok && style && style < 6)
    ok = put_name(&v, "S", styles[style]) && (value == 1 || put_integer(&v, "St", (int64_t)value));
  ok = ok && push(list, &v);
  npdf_value_destroy(&prefix);
  npdf_value_destroy(&v);
  npdf_page_label_destroy(&l);
  return ok;
}

static int write_labels(copier *c, const npdf_page_pick *__counted_by(count) picks,
                        const size_t *__counted_by(count) in, size_t count, npdf_value *catalog) {
  int any = 0, ok = 1;
  for (size_t i = 0; i < c->source_count; ++i) any |= npdf_imap_count(&sources_of(c)[i].labels) > 0;
  if (!any) return 1;
  npdf_value list, all;
  npdf_value_init(&list);
  npdf_value_set_array(&list);
  npdf_value_init(&all);
  npdf_value_set_dict(&all);
  size_t last_source = NONE; /* of the label before, or NONE for a plain number */
  size_t last_index = NONE;
  uint64_t last_value = 0;
  for (size_t i = 0; ok && i < count; ++i) {
    const size_t source_index = scope_at(c, in[i])->source;
    source *s = &sources_of(c)[source_index];
    const npdf_imap_entry *e = npdf_imap_get(&s->labels, picks[i].page);
    const uint64_t value = e ? e->v1 : npdf_imap_count(&s->labels) ? picks[i].page + 1 : i + 1;
    const size_t from = e ? source_index : NONE, index = e ? (size_t)e->v0 : NONE;
    if (!i || from != last_source || index != last_index || value != last_value + 1) {
      npdf_value at;
      npdf_value_init(&at);
      npdf_value_set_integer(&at, (int64_t)i);
      ok = push(&list, &at) && push_label(s, index, value, &list);
      npdf_value_destroy(&at);
    }
    last_source = from;
    last_index = index;
    last_value = value;
  }
  ok = ok && put(&all, "Nums", &list) && put(catalog, "PageLabels", &all);
  npdf_value_destroy(&list);
  npdf_value_destroy(&all);
  return ok;
}

/* --- all of it --- */

/* What the document has that is not copied. */
static void note_losses(copier *c, const source *s, const npdf_value *catalog) {
  npdf_value names;
  entry(s, catalog, "Names", &names);
  if (has_entry(catalog, "StructTreeRoot")) c->report.losses |= NPDF_PAGES_NO_STRUCTURE;
  if (names.kind == NPDF_VALUE_DICT) {
    if (has_entry(&names, "EmbeddedFiles")) c->report.losses |= NPDF_PAGES_NO_ATTACHMENTS;
    if (has_entry(&names, "JavaScript")) c->report.losses |= NPDF_PAGES_NO_SCRIPTS;
  }
  npdf_value_destroy(&names);
}

__unsafe static int add_source(copier *c, npdf_document *doc, size_t *index) {
  for (size_t i = 0; i < c->source_count; ++i)
    if (sources_of(c)[i].doc == doc) {
      *index = i;
      return 1;
    }
  if (npdf_document_is_encrypted(doc)) return fail(c, "a file needs a password");
  if (!grow_sources(c)) return 0;
  source *s = &sources_of(c)[*index = c->source_count++];
  npdf_memset_bytes(s, 0, sizeof(*s));
  s->doc = doc;
  npdf_value_init(&s->dests);
  npdf_value_set_array(&s->dests);
  npdf_value_init(&s->form);
  npdf_value_init(&s->fonts);
  npdf_value_set_dict(&s->fonts);
  npdf_object_list defined = {0};
  int ok = npdf_document_objects(doc, &defined);
  for (size_t i = 0; ok && i < defined.count; ++i)
    ok = npdf_imap_set(&s->defined, defined.keys[i], 1, 0);
  free(_Take(defined.keys));
  const uint32_t pages = npdf_document_page_count(doc);
  for (uint32_t i = 0; ok && i < pages; ++i) {
    uint32_t number = npdf_document_object_of_page(doc, i);
    if (number && !npdf_imap_contains(&s->page_of, number)) ok = npdf_imap_set(&s->page_of, number, i, 0);
  }
  ok = ok && read_labels(s, pages);
  npdf_value catalog;
  read_catalog(s, &catalog);
  entry(s, &catalog, "AcroForm", &s->form);
  note_losses(c, s, &catalog);
  npdf_value_destroy(&catalog);
  return ok;
}

/* The scope for one more copy of a page. */
__unsafe static int add_page(copier *c, size_t in, uint32_t page, uint32_t number, size_t *index) {
  source *s = &sources_of(c)[in];
  const npdf_imap_entry *e = npdf_imap_get(&s->copies, page);
  uint64_t copy = e ? e->v0 : 0;
  if (!npdf_imap_set(&s->copies, page, copy + 1, 0)) return 0;
  e = npdf_imap_get(&s->scopes, copy);
  if (e) {
    *index = (size_t)e->v0 - 1;
  } else {
    if (!grow_scopes(c)) return 0;
    size_t si = c->scope_count;
    scope *_Owned _Nullable fresh = calloc(1, sizeof(*fresh));
    if (!fresh) return 0;
    c->scopes[si] = _Take(fresh);
    *index = c->scope_count++;
    scope_at(c, *index)->source = in;
    if (!npdf_imap_set(&s->scopes, copy, c->scope_count, 0)) return 0;
  }
  return npdf_imap_set(&scope_at(c, *index)->pages, page, number, 0);
}

static int write_catalog(copier *c, npdf_value *catalog, uint32_t *info) {
  int ok = put_name(catalog, "Type", "Catalog") && put_reference(catalog, "Pages", 2);
  source *s = &sources_of(c)[0];
  npdf_value root, lang;
  read_catalog(s, &root);
  entry(s, &root, "Lang", &lang);
  if (ok && lang.kind == NPDF_VALUE_STRING) ok = put(catalog, "Lang", &lang);
  npdf_value_destroy(&lang);
  npdf_value_destroy(&root);
  uint32_t old = npdf_document_info_object(doc_of(s));
  if (ok && c->source_count == 1 && old) {
    npdf_value v;
    load(s, (uint64_t)old << 32, &v);
    if (v.kind == NPDF_VALUE_DICT && !npdf_imap_contains(&s->page_of, old)) {
      *info = c->next++;
      ok = renumber(c, 0, &v, 0) && write_object(c, *info, &v);
    }
    npdf_value_destroy(&v);
  }
  return ok && write_object(c, 1, catalog);
}

static void digest_buffer(const npdf_buffer *b, uint8_t digest[NC_SHA256_LEN]) {
  nc_sha256(npdf_bytes_view(b->data, b->size), b->size, digest);
}

static int write_trailer(copier *c, uint32_t info) {
  uint8_t digest[NC_SHA256_LEN];
  digest_buffer(&c->b, digest);
  size_t at = c->b.size;
  put_number(&c->b, "xref\n0 ", c->next, "\n0000000000 65535 f \n");
  for (uint32_t i = 1; i < c->next; ++i) {
    uint64_t offset = 0;
    if (i < c->offset_cap) offset = offsets_of(c)[i];
    if (offset > 9999999999u) return fail(c, "the file would be too large");
    char line[32];
    snprintf(line, sizeof(line), "%010llu 00000 %c \n", (unsigned long long)(offset % 10000000000u),
             offset ? 'n' : 'f');
    npdf_buffer_puts(&c->b, line);
  }
  put_number(&c->b, "trailer\n<</Size ", c->next, "/Root 1 0 R");
  if (info) put_number(&c->b, "/Info ", info, " 0 R");
  npdf_buffer_puts(&c->b, "/ID[");
  for (int i = 0; i < 2; ++i) {
    npdf_buffer_puts(&c->b, "<");
    for (size_t k = 0; k < 16; ++k) {
      char hex[3];
      snprintf(hex, sizeof(hex), "%02x", digest[k]);
      npdf_buffer_puts(&c->b, hex);
    }
    npdf_buffer_puts(&c->b, ">");
  }
  put_number(&c->b, "]>>\nstartxref\n", at, "\n%%EOF\n");
  return !c->b.failed;
}

/* Find the documents and scopes the pages are from. */
static int add_pages(copier *c, const npdf_page_pick *__counted_by(count) picks,
                     size_t count, size_t *__counted_by(count) in, int *newest) {
  for (size_t i = 0; i < count; ++i) {
    size_t s = 0;
    npdf_document *_Nullable doc = NULL;
    __unsafe { doc = picks[i].doc; }
    if (!doc) return fail(c, "a page has no document");
    if (!add_source(c, doc, &s)) return 0;
    if (picks[i].page >= npdf_document_page_count(doc)) return fail(c, "there is no such page");
    if (npdf_document_version_major(doc) == 2) *newest = 20;
    if (!add_page(c, s, picks[i].page, 3 + (uint32_t)i, &in[i])) return 0;
  }
  return 1;
}

static int run(copier *c, const npdf_page_pick *__counted_by(count) picks, size_t count,
               size_t *__counted_by(count) in) {
  int newest = 7;
  c->next = 3 + (uint32_t)count;
  if (!add_pages(c, picks, count, in, &newest)) return 0;
  npdf_buffer_puts(&c->b, newest == 20 ? "%PDF-2.0\n" : "%PDF-1.7\n");
  npdf_buffer_puts(&c->b, "%\xE2\xE3\xCF\xD3\n");
  npdf_value *kids = (npdf_value *)calloc(1, sizeof(*kids));
  if (!kids) return 0;
  npdf_value_init(kids);
  npdf_value *v = (npdf_value *)calloc(1, sizeof(*v));
  if (!v) {
    npdf_value_destroy(kids);
    free(kids);
    return 0;
  }
  npdf_value_init(v);
  npdf_value *form = (npdf_value *)calloc(1, sizeof(*form));
  if (!form) {
    npdf_value_destroy(kids);
    free(kids);
    npdf_value_destroy(v);
    free(v);
    return 0;
  }
  npdf_value_init(form);
  npdf_value *catalog = (npdf_value *)calloc(1, sizeof(*catalog));
  if (!catalog) {
    npdf_value_destroy(kids);
    free(kids);
    npdf_value_destroy(v);
    free(v);
    npdf_value_destroy(form);
    free(form);
    return 0;
  }
  npdf_value_init(catalog);
  npdf_value_set_array(kids);
  npdf_value_set_dict(form);
  npdf_value_set_dict(catalog);
  int ok = 1;
  for (size_t i = 0; ok && i < count; ++i) {
    if (npdf_document_get_page(doc_of(source_of(c, in[i])), picks[i].page, v))
      ok = add_annotations(c, in[i], v);
    else ok = fail(c, "a page cannot be read");
    npdf_value_destroy(v);
  }
  for (size_t i = 0; ok && i < c->source_count; ++i) /* there may be widgets without a number */
    sources_of(c)[i].has_fields |= sources_of(c)[i].form.kind == NPDF_VALUE_DICT;
  ok = ok && place_buttons(c) && start_form(c, form);
  for (size_t i = 0; ok && i < count; ++i)
    ok = write_page(c, &picks[i], in[i], 3 + (uint32_t)i) &&
         push_reference(kids, 3 + (uint32_t)i);
  npdf_value_init(v);
  npdf_value_set_dict(v);
  ok = ok && put_name(v, "Type", "Pages") && put_integer(v, "Count", (int64_t)count) &&
       put(v, "Kids", kids) && write_object(c, 2, v) && copy_objects(c) &&
       write_bookmarks(c, catalog) && copy_objects(c);
  if (ok && npdf_value_array_length(&c->roots))
    ok = finish_form(c, form) && put(catalog, "AcroForm", form);
  uint32_t info = 0;
  ok = ok && write_layers(c, catalog) && write_labels(c, picks, in, count, catalog) &&
       write_catalog(c, catalog, &info) && copy_objects(c) && write_trailer(c, info);
  npdf_value_destroy(kids);
  npdf_value_destroy(v);
  npdf_value_destroy(form);
  npdf_value_destroy(catalog);
  free(kids);
  free(v);
  free(form);
  free(catalog);
  c->report.pages = count;
  for (size_t i = 0; i < c->source_count; ++i) c->report.unreadable += sources_of(c)[i].unreadable;
  return ok;
}

__unsafe static void destroy(copier *c) {
  for (size_t i = 0; i < c->source_count; ++i) {
    source *s = &sources_of(c)[i];
    npdf_imap *const maps[] = {&s->defined, &s->page_of, &s->shared,
                               &s->copies,  &s->scopes,  &s->dest_names, &s->labels};
    for (size_t k = 0; k < 7; ++k) npdf_imap_destroy(maps[k]);
    npdf_value_destroy(&s->dests);
    npdf_value_destroy(&s->form);
    npdf_value_destroy(&s->fonts);
  }
  scope_array_free(_Take(c->scopes), c->scope_count);
  for (size_t i = 0; i < c->mark_count; ++i) npdf_value_destroy(&marks_of(c)[i].value);
  free(_Take(c->sources));
  free(_Take(c->todos));
  free(_Take(c->nodes));
  free(_Take(c->marks));
  free(_Take(c->offsets));
  npdf_buffer_destroy(&c->b);
  npdf_imap_destroy(&c->names);
  npdf_value_destroy(&c->roots);
}

__unsafe int npdf_copy_pages(const npdf_page_pick *__counted_by(count) picks, size_t count,
                             const npdf_copy_pages_options *_Nullable options,
                             uint8_t *_Owned _Nullable *out, size_t *out_size,
                             npdf_copy_pages_report *_Nullable report) {
  *out = NULL;
  *out_size = 0;
  copier *_Owned _Nullable cp = (copier *)calloc(1, sizeof(*cp));
  if (!cp) return 0;
  copier *c = cp;
  npdf_value_init(&c->roots);
  npdf_value_set_array(&c->roots);
  int ok = count > 0 && count < INT32_MAX / 2 ? 1 : fail(c, "there are no pages to copy");
  size_t *in = ok ? (size_t *)calloc(count, sizeof(size_t)) : NULL;
  ok = in && run(c, picks, count, NPDF_VIEW(size_t *, in, count));
  if (ok) {
    /* Pack the small objects, leave out unused ones, and encrypt. */
    npdf_shrink_options opt = {0};
    npdf_shrink_report small = {0};
    opt.keep_streams = 1;
    opt.allow_signed = 1;
    opt.keep_fonts = !options || !options->trim_fonts;
    if (options) opt.encrypt_like = options->encrypt_like;
    ok = npdf_shrink(npdf_bytes_view(c->b.data, c->b.size), c->b.size, &opt, out, out_size, &small);
    if (!ok && small.error) c->report.error = small.error;
  }
  if (!ok && !c->report.error) c->report.error = "out of memory";
  if (report) *report = c->report;
  free(in);
  destroy(c);
  free(cp);
  return ok;
}
