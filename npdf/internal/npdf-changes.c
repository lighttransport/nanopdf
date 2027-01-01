/* SPDX-License-Identifier: Apache-2.0
 * npdf-changes.c — see npdf-changes.h
 *
 * Pages, annotations and form fields are compared entry by entry, as some of their
 * entries may change; everything else that can be reached from the catalog is compared
 * as a whole. An object that is reached in several ways counts as the worst of them.
 */
#include "npdf-changes.h"
#include "npdf-worklist.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-imap.h"
#include "npdf-object.h"
#include "npdf-text-util.h"

#define MAX_DEPTH 64
#define MAX_PARTS (4u << 20)

typedef enum { PART_PAGE, PART_ANNOTATION, PART_FIELD } part_kind;

typedef struct {
  uint32_t number;
  uint16_t generation;
  uint16_t kind; /* part_kind, or the change that a difference in it would be */
} item;

typedef struct {
  item *_Nullable _Owned __counted_by_or_null(capacity) items;
  size_t count, capacity;
} item_list;

typedef struct {
  npdf_value *_Owned _Nullable *_Owned _Nullable __counted_by_or_null(capacity) names; /* strings, UTF-8 */
  size_t count, capacity;
} name_list;

typedef struct {
  npdf_document *_Nullable _Owned was; /* the signed state */
  npdf_document *_Nullable _Owned is;
  npdf_imap apart; /* numbers of the parts, which are not compared as a whole */
  npdf_imap seen;  /* numbers of other objects that were compared */
  item_list parts;
  item_list rest;
  name_list locked; /* full names of fields, or with lock_others, of those not locked */
  int lock_all, lock_others;
  int failed; /* out of memory */
  size_t range[4]; /* of the signature */
  npdf_signature_changes result;
} comparison;

static npdf_document *before(comparison *c) {
  if (!c->was) abort();
  return c->was;
}
static npdf_document *after(comparison *c) {
  if (!c->is) abort();
  return c->is;
}
static item *__bidi_indexable items_of(const item_list *l) {
  if (!l->items) abort();
  return l->items;
}
static item item_at(const item_list *l, size_t i) { return items_of(l)[i]; }

static void changed(comparison *c, unsigned kind, uint32_t object) {
  if (kind > c->result.changes) c->result.object = object;
  c->result.changes |= kind;
}

static int item_push(item_list *l, uint32_t number, uint16_t generation, unsigned kind) {
  if (l->count == l->capacity) {
    const size_t capacity = l->capacity ? l->capacity * 2 : 64;
    if (capacity > MAX_PARTS) return 0;
    item *_Owned _Nullable items = calloc(capacity, sizeof(*items));
    if (!items) return 0;
    if (l->items)
      for (size_t i = 0; i < l->count; i++) items[i] = l->items[i];
    free(_Take(l->items));
    _Set(l->items, l->capacity, items, capacity);
  }
  if (!l->items) return 0;
  item *to = &l->items[l->count++];
  to->number = number;
  to->generation = generation;
  to->kind = (uint16_t)kind;
  return 1;
}

static int mark(npdf_imap *m, uint32_t number) { return npdf_imap_set(m, number, 1, 0); }

/* A part to compare by its entries. Returns 0 if it is one already. */
static int add_part(comparison *c, const npdf_value *ref, part_kind kind) {
  if (npdf_imap_contains(&c->apart, ref->ref.object_number)) return 0;
  if (!mark(&c->apart, ref->ref.object_number) ||
      !item_push(&c->parts, ref->ref.object_number, ref->ref.generation, kind))
    c->failed = 1;
  return !c->failed;
}

static int is_reference(const npdf_value *_Nullable v) {
  return v && v->kind == NPDF_VALUE_REFERENCE;
}

static int is_null(npdf_document *doc, const npdf_value *_Nullable v) {
  if (!v || v->kind == NPDF_VALUE_NULL) return 1;
  if (v->kind != NPDF_VALUE_REFERENCE) return 0;
  npdf_value at;
  npdf_value_init(&at);
  const int null = !npdf_resolve_copy(doc, v, &at) || at.kind == NPDF_VALUE_NULL;
  npdf_value_destroy(&at);
  return null;
}

/* The entry of `dict` in `doc`, resolved, into the empty `out`. */
static int get(npdf_document *doc, const npdf_value *dict, const char *__null_terminated _Noescape key,
               npdf_value *out) {
  const npdf_value *v = dict->kind == NPDF_VALUE_DICT ? npdf_value_dict_get_const(dict, key) : NULL;
  if (v && npdf_resolve_copy(doc, v, out)) return 1;
  npdf_value_destroy(out);
  npdf_value_init(out);
  return 0;
}

static int name_is(const npdf_value *_Nullable v, const char *__null_terminated _Noescape name) {
  const char *_Nullable __null_terminated has = v ? npdf_value_name(v) : NULL;
  return has && strcmp(has, name) == 0;
}

static int entry_is(npdf_document *doc, const npdf_value *dict, const char *__null_terminated _Noescape key,
                    const char *__null_terminated _Noescape name) {
  npdf_value v;
  npdf_value_init(&v);
  const int is = get(doc, dict, key, &v) && name_is(&v, name);
  npdf_value_destroy(&v);
  return is;
}

/* ---- comparing as a whole ---- */

static int same_bytes(const uint8_t *_Nullable a, size_t a_size, const uint8_t *_Nullable b,
                      size_t b_size) {
  return a_size == b_size &&
         (!a_size || (a && b && npdf_memcmp_bytes(a, b, a_size) == 0));
}

/* What one key has in two dictionaries. */
static const npdf_value *_Nullable entry_of(const npdf_value *dict, const npdf_dict_entry *like) {
  if (!like->key) return NULL;
  return npdf_value_dict_get_const(dict, like->key);
}
static int key_is(const npdf_dict_entry *e, const char *__null_terminated _Noescape key) {
  return e->key && strcmp(e->key, key) == 0;
}

typedef enum {
  SAME_COMPARE,
  SAME_ARRAY,
  SAME_DICT,
  SAME_STREAM_BYTES
} same_frame_kind;

typedef struct same_frame {
  same_frame_kind type;
  const npdf_value *_Unchecked _Nullable a;
  const npdf_value *_Unchecked _Nullable b;
  unsigned kind;
  int depth; /* depth for child comparisons of ARRAY/DICT frames */
  int is_stream;
  int phase;
  size_t index;
  size_t n;
} same_frame;

typedef struct same_owned {
  npdf_value a;
  npdf_value b;
  struct same_owned *_Unchecked _Nullable next;
} same_owned;

/* Compare the raw byte payloads of two streams, after their dictionaries
 * matched. Encrypted streams are decrypted before comparing. */
static int same_stream_bytes(comparison *c, const npdf_value *a, const npdf_value *b) {
  if (same_bytes(npdf_value_stream_data(a), npdf_value_stream_size(a),
                 npdf_value_stream_data(b), npdf_value_stream_size(b)))
    return 1;
  /* An encrypted stream looks different each time it is written. */
  if (!npdf_document_is_encrypted(before(c))) return 0;
  npdf_decoded_stream p = {0}, q = {0};
  int is = npdf_document_decode_stream(before(c), a, a->object_number, a->generation, &p) &&
           npdf_document_decode_stream(after(c), b, b->object_number, b->generation, &q) &&
           p.success && q.success;
  is = is && same_bytes(p.data, p.size, q.data, q.size);
  free(_Take(p.data));
  free(_Take(q.data));
  return is;
}

/* Whether `a`, from the signed state, and `b` are the same, apart from the objects that
 * they refer to: those are put on the list, as changes of this kind if they differ.
 * Explicit frames keep traversal order identical to the former recursive walk while
 * bounding stack use by the heap. */
__unsafe static int same(comparison *c, const npdf_value *a, const npdf_value *b, unsigned kind,
                         int depth) {
  npdf_worklist stack;
  npdf_worklist_init(&stack, 64);
  same_frame *fr = NULL;
  same_frame *child = NULL;
  same_owned *_Nullable owned = NULL;
  same_frame *root = (same_frame *)calloc(1, sizeof(*root));
  if (!root) {
    npdf_worklist_destroy(&stack);
    return 0;
  }
  root->type = SAME_COMPARE;
  root->a = a;
  root->b = b;
  root->kind = kind;
  root->depth = depth;
  if (!npdf_worklist_push(&stack, (uintptr_t)root)) {
    free(root);
    npdf_worklist_destroy(&stack);
    return 0;
  }
  int ok = 1;
  while (ok && stack.count) {
    fr = __unsafe_forge_single(same_frame *, (void *)npdf_worklist_pop(&stack));
    if (!fr) continue;
    if (fr->type == SAME_ARRAY) {
      const npdf_value *fa = __unsafe_forge_single(const npdf_value *, (void *)fr->a);
      const npdf_value *fb = __unsafe_forge_single(const npdf_value *, (void *)fr->b);
      if (fr->index >= fr->n) {
        free(fr);
        fr = NULL;
        continue;
      }
      size_t i = fr->index++;
      const npdf_value *x = npdf_value_array_get_const(fa, i);
      const npdf_value *y = npdf_value_array_get_const(fb, i);
      if (!x || !y) {
        ok = 0;
        goto fail;
      }
      child = (same_frame *)calloc(1, sizeof(*child));
      if (!child) {
        ok = 0;
        goto fail;
      }
      child->type = SAME_COMPARE;
      child->a = x;
      child->b = y;
      child->kind = fr->kind;
      child->depth = fr->depth;
      if (!npdf_worklist_push(&stack, (uintptr_t)fr)) {
        ok = 0;
        goto fail;
      }
      fr = NULL;
      if (!npdf_worklist_push(&stack, (uintptr_t)child)) {
        ok = 0;
        goto fail;
      }
      child = NULL;
      continue;
    }
    if (fr->type == SAME_DICT) {
      const npdf_value *fa = __unsafe_forge_single(const npdf_value *, (void *)fr->a);
      const npdf_value *fb = __unsafe_forge_single(const npdf_value *, (void *)fr->b);
      const npdf_dict_entry *_Nullable __bidi_indexable x = npdf_value_dict_entries(fa);
      const npdf_dict_entry *_Nullable __bidi_indexable y = npdf_value_dict_entries(fb);
      int pushed_child = 0;
      if (fr->phase == 0) {
        const size_t n = npdf_value_dict_length(fa);
        while (x && fr->index < n) {
          size_t i = fr->index++;
          if (fr->is_stream && key_is(&x[i], "Length")) continue;
          const npdf_value *other = entry_of(fb, &x[i]);
          if (other) {
            child = (same_frame *)calloc(1, sizeof(*child));
            if (!child) {
              ok = 0;
              goto fail;
            }
            child->type = SAME_COMPARE;
            child->a = &x[i].value;
            child->b = other;
            child->kind = fr->kind;
            child->depth = fr->depth;
            pushed_child = 1;
            break;
          }
          if (!is_null(before(c), &x[i].value)) {
            ok = 0;
            goto fail;
          }
        }
        if (!pushed_child) {
          fr->phase = 1;
          fr->index = 0;
        }
      }
      if (!pushed_child && fr->phase == 1) {
        const size_t m = npdf_value_dict_length(fb);
        while (y && fr->index < m) {
          size_t i = fr->index++;
          if (fr->is_stream && key_is(&y[i], "Length")) continue;
          if (!entry_of(fa, &y[i]) && !is_null(after(c), &y[i].value)) {
            ok = 0;
            goto fail;
          }
        }
      }
      if (pushed_child) {
        if (!npdf_worklist_push(&stack, (uintptr_t)fr)) {
          ok = 0;
          goto fail;
        }
        fr = NULL;
        if (!npdf_worklist_push(&stack, (uintptr_t)child)) {
          ok = 0;
          goto fail;
        }
        child = NULL;
        continue;
      }
      free(fr);
      fr = NULL;
      continue;
    }
    if (fr->type == SAME_STREAM_BYTES) {
      const npdf_value *fa = __unsafe_forge_single(const npdf_value *, (void *)fr->a);
      const npdf_value *fb = __unsafe_forge_single(const npdf_value *, (void *)fr->b);
      if (!same_stream_bytes(c, fa, fb)) {
        ok = 0;
        goto fail;
      }
      free(fr);
      fr = NULL;
      continue;
    }
    /* SAME_COMPARE */
    if (fr->depth > MAX_DEPTH) {
      ok = 0;
      goto fail;
    }
    const npdf_value *fa = __unsafe_forge_single(const npdf_value *, (void *)fr->a);
    const npdf_value *fb = __unsafe_forge_single(const npdf_value *, (void *)fr->b);
    unsigned fk = fr->kind;
    int fd = fr->depth;
    if (is_reference(fa) && is_reference(fb)) {
      if (fa->ref.object_number != fb->ref.object_number ||
          fa->ref.generation != fb->ref.generation) {
        if (!is_null(before(c), fa)) {
          ok = 0;
          goto fail;
        }
        if (!is_null(after(c), fb)) {
          ok = 0;
          goto fail;
        }
      } else if (!npdf_imap_contains(&c->apart, fa->ref.object_number)) {
        if (!item_push(&c->rest, fa->ref.object_number, fa->ref.generation, fk))
          c->failed = 1;
      }
      free(fr);
      fr = NULL;
      continue;
    }
    if (is_reference(fa) || is_reference(fb)) {
      same_owned *pair = (same_owned *)calloc(1, sizeof(*pair));
      if (!pair) {
        ok = 0;
        goto fail;
      }
      npdf_value_init(&pair->a);
      npdf_value_init(&pair->b);
      if (!npdf_resolve_copy(before(c), fa, &pair->a) ||
          !npdf_resolve_copy(after(c), fb, &pair->b)) {
        npdf_value_destroy(&pair->a);
        npdf_value_destroy(&pair->b);
        free(pair);
        ok = 0;
        goto fail;
      }
      pair->next = owned;
      owned = pair;
      fr->a = &pair->a;
      fr->b = &pair->b;
      fr->depth = fd + 1;
      if (!npdf_worklist_push(&stack, (uintptr_t)fr)) {
        ok = 0;
        goto fail;
      }
      fr = NULL;
      continue;
    }
    if (fa->kind != fb->kind) {
      ok = 0;
      goto fail;
    }
    switch (fa->kind) {
      case NPDF_VALUE_NULL:
        free(fr);
        fr = NULL;
        continue;
      case NPDF_VALUE_BOOL:
        if ((!fa->boolean) != (!fb->boolean)) {
          ok = 0;
          goto fail;
        }
        free(fr);
        fr = NULL;
        continue;
      case NPDF_VALUE_NUMBER:
        if (npdf_value_as_real(fa) != npdf_value_as_real(fb)) {
          ok = 0;
          goto fail;
        }
        free(fr);
        fr = NULL;
        continue;
      case NPDF_VALUE_STRING:
        if (!same_bytes(npdf_value_string_data(fa), npdf_value_string_size(fa),
                        npdf_value_string_data(fb), npdf_value_string_size(fb))) {
          ok = 0;
          goto fail;
        }
        free(fr);
        fr = NULL;
        continue;
      case NPDF_VALUE_NAME: {
        const char *_Nullable __null_terminated x = npdf_value_name(fa);
        const char *_Nullable __null_terminated y = npdf_value_name(fb);
        if (!x || !y || strcmp(x, y) != 0) {
          ok = 0;
          goto fail;
        }
        free(fr);
        fr = NULL;
        continue;
      }
      case NPDF_VALUE_ARRAY: {
        const size_t n = npdf_value_array_length(fa);
        if (n != npdf_value_array_length(fb)) {
          ok = 0;
          goto fail;
        }
        fr->type = SAME_ARRAY;
        fr->index = 0;
        fr->n = n;
        fr->depth = fd + 1;
        if (!npdf_worklist_push(&stack, (uintptr_t)fr)) {
          ok = 0;
          goto fail;
        }
        fr = NULL;
        continue;
      }
      case NPDF_VALUE_DICT:
        fr->type = SAME_DICT;
        fr->is_stream = 0;
        fr->phase = 0;
        fr->index = 0;
        fr->depth = fd + 1;
        if (!npdf_worklist_push(&stack, (uintptr_t)fr)) {
          ok = 0;
          goto fail;
        }
        fr = NULL;
        continue;
      case NPDF_VALUE_STREAM: {
        const npdf_value *x = npdf_value_stream_dict_const(fa);
        const npdf_value *y = npdf_value_stream_dict_const(fb);
        if (!x || !y) {
          ok = 0;
          goto fail;
        }
        child = (same_frame *)calloc(1, sizeof(*child));
        if (!child) {
          ok = 0;
          goto fail;
        }
        child->type = SAME_DICT;
        child->a = x;
        child->b = y;
        child->kind = fk;
        child->depth = fd + 1;
        child->is_stream = 1;
        child->phase = 0;
        child->index = 0;
        fr->type = SAME_STREAM_BYTES;
        if (!npdf_worklist_push(&stack, (uintptr_t)fr)) {
          ok = 0;
          goto fail;
        }
        fr = NULL;
        if (!npdf_worklist_push(&stack, (uintptr_t)child)) {
          ok = 0;
          goto fail;
        }
        child = NULL;
        continue;
      }
      default:
        ok = 0;
        goto fail;
    }
  }
  if (fr) {
    free(fr);
    fr = NULL;
  }
  if (child) {
    free(child);
    child = NULL;
  }
  while (owned) {
    same_owned *next = owned->next;
    npdf_value_destroy(&owned->a);
    npdf_value_destroy(&owned->b);
    free(owned);
    owned = next;
  }
  npdf_worklist_destroy(&stack);
  return ok;

fail:
  if (fr) free(fr);
  if (child) free(child);
  while (stack.count) {
    same_frame *f = __unsafe_forge_single(same_frame *, (void *)npdf_worklist_pop(&stack));
    free(f);
  }
  npdf_worklist_destroy(&stack);
  while (owned) {
    same_owned *next = owned->next;
    npdf_value_destroy(&owned->a);
    npdf_value_destroy(&owned->b);
    free(owned);
    owned = next;
  }
  return 0;
}

/* The objects that differ only matter once they are all known to be reachable, the worst
 * kind first. */
static void compare_rest(comparison *c) {
  for (unsigned kind = NPDF_CHANGED_CONTENT; kind; kind >>= 1) {
    for (size_t i = 0; !c->failed && i < c->rest.count; ++i) {
      const item it = item_at(&c->rest, i);
      if (it.kind != kind || npdf_imap_contains(&c->seen, it.number)) continue;
      if (!mark(&c->seen, it.number)) c->failed = 1;
      npdf_resolved_object a, b;
      npdf_document_load_object(before(c), it.number, it.generation, &a);
      npdf_document_load_object(after(c), it.number, it.generation, &b);
      const int is = a.success && b.success ? same(c, &a.value, &b.value, kind, 0)
                                            : !a.success == !b.success;
      if (!is) changed(c, kind, it.number);
      npdf_resolved_object_destroy(&a);
      npdf_resolved_object_destroy(&b);
    }
  }
}

/* ---- form fields ---- */

/* An entry that fields inherit, into the empty `out`. */
static int inherited(npdf_document *doc, const npdf_value *field,
                     const char *__null_terminated _Noescape key, npdf_value *out) {
  npdf_value at;
  npdf_value_init(&at);
  int found = get(doc, field, key, out), more = !found && get(doc, field, "Parent", &at);
  for (int depth = 0; more && depth < MAX_DEPTH; ++depth) {
    npdf_value up;
    npdf_value_init(&up);
    found = get(doc, &at, key, out);
    more = !found && get(doc, &at, "Parent", &up);
    npdf_value_destroy(&at);
    npdf_value_init(&at);
    npdf_value_move(&at, &up);
  }
  npdf_value_destroy(&at);
  return found;
}

static int is_signature_field(npdf_document *doc, const npdf_value *field) {
  npdf_value type;
  npdf_value_init(&type);
  const int is = inherited(doc, field, "FT", &type) && name_is(&type, "Sig");
  npdf_value_destroy(&type);
  return is;
}

/* What it means that this signature field was filled. */
static unsigned signature_kind(npdf_document *doc, const npdf_value *field) {
  npdf_value v;
  npdf_value_init(&v);
  const int stamp = inherited(doc, field, "V", &v) && v.kind == NPDF_VALUE_DICT &&
                    entry_is(doc, &v, "Type", "DocTimeStamp");
  npdf_value_destroy(&v);
  return stamp ? NPDF_CHANGED_VALIDATION : NPDF_CHANGED_SIGNATURES;
}

/* ---- the signature ---- */

static int has_range(comparison *c, const npdf_value *signature) {
  npdf_document *doc = before(c);
  npdf_value a;
  npdf_value_init(&a);
  int is = get(doc, signature, "ByteRange", &a) && a.kind == NPDF_VALUE_ARRAY &&
           npdf_value_array_length(&a) == 4;
  for (size_t i = 0; is && i < 4; ++i) {
    const npdf_value *n = npdf_value_array_get_const(&a, i);
    is = n && n->kind == NPDF_VALUE_NUMBER && npdf_value_as_integer(n) >= 0 &&
         (uint64_t)npdf_value_as_integer(n) == c->range[i];
  }
  npdf_value_destroy(&a);
  return is;
}

/* The parameters of a transform method in /Reference, into the empty `out`. */
static int transform(npdf_document *doc, const npdf_value *signature,
                     const char *__null_terminated _Noescape method, npdf_value *out) {
  npdf_value refs;
  npdf_value_init(&refs);
  int found = 0;
  if (get(doc, signature, "Reference", &refs) && refs.kind == NPDF_VALUE_ARRAY)
    for (size_t i = 0; !found && i < npdf_value_array_length(&refs); ++i) {
      npdf_value ref;
      npdf_value_init(&ref);
      const npdf_value *at = npdf_value_array_get_const(&refs, i);
      if (at && npdf_resolve_copy(doc, at, &ref) && ref.kind == NPDF_VALUE_DICT &&
          entry_is(doc, &ref, "TransformMethod", method)) {
        found = 1;
        if (!get(doc, &ref, "TransformParams", out)) npdf_value_set_dict(out);
      }
      npdf_value_destroy(&ref);
    }
  npdf_value_destroy(&refs);
  return found;
}

static npdf_certification certification_of(npdf_document *doc, const npdf_value *signature) {
  npdf_value params, p;
  npdf_value_init(&params);
  npdf_value_init(&p);
  npdf_certification level = NPDF_CERTIFY_NOT;
  if (transform(doc, signature, "DocMDP", &params)) {
    level = NPDF_CERTIFY_FORMS;
    if (get(doc, &params, "P", &p) && p.kind == NPDF_VALUE_NUMBER) {
      const int64_t n = npdf_value_as_integer(&p);
      if (n == 1) level = NPDF_CERTIFY_NO_CHANGES;
      if (n == 3) level = NPDF_CERTIFY_COMMENTS;
    }
  }
  npdf_value_destroy(&p);
  npdf_value_destroy(&params);
  return level;
}

static int load_catalog(npdf_document *doc, npdf_value *out) {
  npdf_resolved_object root;
  npdf_document_load_object(doc, npdf_document_root_object(doc), 0, &root);
  const int ok = root.success && root.value.kind == NPDF_VALUE_DICT;
  if (ok) npdf_value_move(out, &root.value);
  npdf_resolved_object_destroy(&root);
  return ok;
}

npdf_certification npdf_document_certification(npdf_document *doc) {
  npdf_value root, perms, signature;
  npdf_value_init(&root);
  npdf_value_init(&perms);
  npdf_value_init(&signature);
  npdf_certification level = NPDF_CERTIFY_NOT;
  if (load_catalog(doc, &root) && get(doc, &root, "Perms", &perms) &&
      get(doc, &perms, "DocMDP", &signature) && signature.kind == NPDF_VALUE_DICT)
    level = certification_of(doc, &signature);
  npdf_value_destroy(&signature);
  npdf_value_destroy(&perms);
  npdf_value_destroy(&root);
  return level;
}

/* A text string as UTF-8. */
static void append_text(npdf_buffer *to, const npdf_value *string) {
  const size_t n = npdf_value_string_size(string);
  char *text = npdf_pdf_string(npdf_bytes_view(npdf_value_string_data(string), n), n);
  npdf_buffer_puts(to, text ? text : "");
  free(text);
}

static void buffer_free(npdf_buffer *_Empties b) {
  npdf_buffer_destroy(b);
}

/* Put `string` and a dot before what `name` has. */
static void prepend_name(npdf_buffer *name, const npdf_value *string) {
  npdf_buffer joined = {0};
  append_text(&joined, string);
  if (name->size && name->data) {
    npdf_buffer_puts(&joined, ".");
    npdf_buffer_append(&joined, name->data, name->size);
  }
  const size_t size = joined.size, capacity = joined.capacity;
  const int failed = joined.failed;
  char *_Owned _Nullable data = _Take(joined.data);
  buffer_free(name);
  name->size = size;
  _Set(name->data, name->capacity, data, capacity);
  name->failed = failed;
}

static int name_push(name_list *l, const npdf_value *string) {
  if (string->kind != NPDF_VALUE_STRING) return 1;
  if (l->count == l->capacity) {
    const size_t capacity = l->capacity ? l->capacity * 2 : 16;
    npdf_value *_Owned _Nullable *_Owned _Nullable grown = calloc(capacity, sizeof(*grown));
    if (!grown) return 0;
    if (l->names) {
      for (size_t i = 0; i < l->count; i++) grown[i] = _Take(l->names[i]);
      free(_Take(l->names));
    }
    _Set(l->names, l->capacity, grown, capacity);
  }
  if (!l->names) return 0;
  npdf_buffer text = {0};
  append_text(&text, string);
  npdf_value *_Owned _Nullable name = calloc(1, sizeof(*name));
  if (!name) {
    npdf_buffer_destroy(&text);
    return 0;
  }
  npdf_value_init(name);
  const int ok =
      text.data && npdf_value_set_string(name, npdf_bytes_view(text.data, text.size),
                                         text.size);
  const int no_text = text.size == 0;
  npdf_buffer_destroy(&text);
  if (ok) {
    l->names[l->count++] = _Take(name);
    return 1;
  }
  npdf_value_destroy(name);
  free(name);
  return no_text;
}

static void name_list_free(name_list *_Empties l) {
  if (l->names)
    for (size_t i = 0; i < l->count; ++i) {
      npdf_value *_Owned _Nullable v = _Take(l->names[i]);
      if (v) {
        npdf_value_destroy(v);
        free(v);
      }
    }
  free(_Take(l->names));
  l->count = 0;
  _Set(l->names, l->capacity, NULL, 0);
}

static void read_signature(comparison *c, const npdf_value *signature) {
  c->result.certifies = certification_of(before(c), signature) != NPDF_CERTIFY_NOT;
  npdf_value params, fields;
  npdf_value_init(&params);
  npdf_value_init(&fields);
  if (transform(before(c), signature, "FieldMDP", &params)) {
    c->lock_others = entry_is(before(c), &params, "Action", "Exclude");
    c->lock_all = !c->lock_others && !entry_is(before(c), &params, "Action", "Include");
    if (get(before(c), &params, "Fields", &fields) && fields.kind == NPDF_VALUE_ARRAY)
      for (size_t i = 0; i < npdf_value_array_length(&fields); ++i) {
        const npdf_value *f = npdf_value_array_get_const(&fields, i);
        if (f && !name_push(&c->locked, f)) c->failed = 1;
      }
  }
  npdf_value_destroy(&fields);
  npdf_value_destroy(&params);
}

/* The full name of a field, as UTF-8. */
static void full_name(npdf_document *doc, const npdf_value *field, npdf_buffer *out) {
  npdf_value at;
  npdf_value_init(&at);
  int more = npdf_value_copy(&at, field);
  for (int depth = 0; more && depth < MAX_DEPTH; ++depth) {
    npdf_value t, up;
    npdf_value_init(&t);
    npdf_value_init(&up);
    if (get(doc, &at, "T", &t) && t.kind == NPDF_VALUE_STRING) prepend_name(out, &t);
    more = get(doc, &at, "Parent", &up) && up.kind == NPDF_VALUE_DICT;
    npdf_value_destroy(&at);
    npdf_value_init(&at);
    npdf_value_move(&at, &up);
    npdf_value_destroy(&t);
  }
  npdf_value_destroy(&at);
}

/* Whether `want` is the name of the field, or of one that it is part of. */
static int is_name_or_above(const npdf_buffer *name, const npdf_value *want) {
  const size_t n = npdf_value_string_size(want);
  if (!name->data || name->size < n) return 0;
  const uint8_t *__bidi_indexable has = npdf_bytes_view(name->data, name->size + 1);
  if (n) {
    const uint8_t *_Nullable data = npdf_value_string_data(want);
    if (!data || npdf_memcmp_bytes(has, data, n) != 0) return 0;
  }
  return name->size == n || has[n] == '.';
}

/* Whether the signature locks this field. */
static int is_locked(comparison *c, const npdf_value *field) {
  if (c->lock_all) return 1;
  if (!c->lock_others && !c->locked.count) return 0;
  npdf_buffer name = {0};
  full_name(before(c), field, &name);
  int listed = 0;
  if (c->locked.names)
    for (size_t i = 0; !listed && i < c->locked.count; ++i) {
      const npdf_value *_Nullable want = c->locked.names[i];
      if (want) listed = is_name_or_above(&name, want);
    }
  buffer_free(&name);
  return c->lock_others ? !listed : listed;
}

/* ---- finding the parts ---- */

__unsafe static void find_fields(comparison *c, const npdf_value *list, int depth) {
  (void)depth;
  if (!list || list->kind != NPDF_VALUE_ARRAY) return;
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 18);
  npdf_value *root = (npdf_value *)calloc(1, sizeof(npdf_value));
  if (!root) {
    npdf_worklist_destroy(&stack);
    return;
  }
  npdf_value_init(root);
  if (!npdf_value_copy(root, list) ||
      !npdf_worklist_push(&stack, (uintptr_t)root)) {
    npdf_value_destroy(root);
    free(root);
    npdf_worklist_destroy(&stack);
    return;
  }
  while (stack.count) {
    npdf_value *cur =
        __unsafe_forge_single(npdf_value *, (void *)npdf_worklist_pop(&stack));
    size_t n = npdf_value_array_length(cur);
    for (size_t i = 0; i < n; ++i) {
      const npdf_value *ref = npdf_value_array_get_const(cur, i);
      if (!is_reference(ref) || !ref || !add_part(c, ref, PART_FIELD)) continue;
      npdf_value field, more;
      npdf_value_init(&field);
      npdf_value_init(&more);
      if (npdf_resolve_copy(before(c), ref, &field) && field.kind == NPDF_VALUE_DICT) {
        if (get(before(c), &field, "V", &more) && more.kind == NPDF_VALUE_DICT &&
            has_range(c, &more))
          read_signature(c, &more);
        npdf_value_destroy(&more);
        npdf_value_init(&more);
        if (get(before(c), &field, "Kids", &more) && more.kind == NPDF_VALUE_ARRAY) {
          npdf_value *kids = (npdf_value *)calloc(1, sizeof(npdf_value));
          if (kids) {
            npdf_value_init(kids);
            npdf_value_move(kids, &more);
            if (!npdf_worklist_push(&stack, (uintptr_t)kids)) {
              npdf_value_destroy(kids);
              free(kids);
            }
          }
        }
      }
      npdf_value_destroy(&more);
      npdf_value_destroy(&field);
    }
    npdf_value_destroy(cur);
    free(cur);
  }
  npdf_worklist_destroy(&stack);
}

static void find_pages(comparison *c) {
  const uint32_t pages = npdf_document_page_count(before(c));
  if (pages != npdf_document_page_count(after(c))) changed(c, NPDF_CHANGED_CONTENT, 0);
  npdf_value ref;
  npdf_value_init(&ref);
  for (uint32_t i = 0; !c->failed && i < pages; ++i) {
    npdf_value page, annots;
    npdf_value_init(&page);
    npdf_value_init(&annots);
    if (npdf_document_get_page(before(c), i, &page) && page.object_number) {
      npdf_value_set_reference(&ref, page.object_number, page.generation);
      add_part(c, &ref, PART_PAGE);
      if (get(before(c), &page, "Annots", &annots) && annots.kind == NPDF_VALUE_ARRAY)
        for (size_t k = 0; k < npdf_value_array_length(&annots); ++k) {
          const npdf_value *a = npdf_value_array_get_const(&annots, k);
          if (is_reference(a) && a) add_part(c, a, PART_ANNOTATION);
        }
    }
    npdf_value_destroy(&annots);
    npdf_value_destroy(&page);
  }
  npdf_value_destroy(&ref);
}

/* ---- comparing the parts ---- */

/* What it means that `v` was added to a page, or to the form. */
static unsigned added_kind(comparison *c, const npdf_value *v, int to_page) {
  npdf_value at;
  npdf_value_init(&at);
  unsigned kind = NPDF_CHANGED_CONTENT;
  if (npdf_resolve_copy(after(c), v, &at) && at.kind == NPDF_VALUE_DICT) {
    const int widget = entry_is(after(c), &at, "Subtype", "Widget");
    if ((widget || !to_page) && is_signature_field(after(c), &at))
      kind = signature_kind(after(c), &at);
    else if (to_page && !widget)
      kind = NPDF_CHANGED_COMMENTS;
  } else if (at.kind == NPDF_VALUE_NULL) {
    kind = 0;
  }
  npdf_value_destroy(&at);
  return kind;
}

/* The annotations of a page or the fields of a form, of which some may be new. */
static void compare_lists(comparison *c, const npdf_value *a, const npdf_value *b, int to_page,
                          uint32_t object) {
  npdf_imap has = {0};
  npdf_imap had = {0};
  const size_t n = a->kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(a) : 0;
  const size_t m = b->kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(b) : 0;
  size_t next = 0; /* of those in b without a number */
  for (size_t i = 0; i < m; ++i) {
    const npdf_value *v = npdf_value_array_get_const(b, i);
    if (is_reference(v) && v && !mark(&has, v->ref.object_number)) c->failed = 1;
  }
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *v = npdf_value_array_get_const(a, i);
    if (!v) continue;
    if (is_reference(v)) {
      if (!mark(&had, v->ref.object_number)) c->failed = 1;
      if (npdf_imap_contains(&has, v->ref.object_number) || is_null(before(c), v)) continue;
      npdf_value gone;
      npdf_value_init(&gone);
      const int comment = to_page && npdf_resolve_copy(before(c), v, &gone) &&
                          gone.kind == NPDF_VALUE_DICT &&
                          !entry_is(before(c), &gone, "Subtype", "Widget");
      npdf_value_destroy(&gone);
      changed(c, comment ? NPDF_CHANGED_COMMENTS : NPDF_CHANGED_CONTENT, v->ref.object_number);
      continue;
    }
    const npdf_value *w = NULL;
    while (next < m && (w = npdf_value_array_get_const(b, next)) != NULL && is_reference(w)) ++next;
    const unsigned kind =
        to_page && v->kind == NPDF_VALUE_DICT && !entry_is(before(c), v, "Subtype", "Widget")
            ? NPDF_CHANGED_COMMENTS
            : NPDF_CHANGED_CONTENT;
    if (next >= m || !w || !same(c, v, w, kind, 0)) changed(c, kind, object);
    ++next;
  }
  for (size_t i = 0; i < m; ++i) {
    const npdf_value *v = npdf_value_array_get_const(b, i);
    if (!v || (is_reference(v) ? npdf_imap_contains(&had, v->ref.object_number) : i < next))
      continue;
    const unsigned kind = added_kind(c, v, to_page);
    if (kind) changed(c, kind, is_reference(v) ? v->ref.object_number : object);
  }
  npdf_imap_destroy(&has);
  npdf_imap_destroy(&had);
}

typedef enum { ENTRY_PAGE, ENTRY_FORM, ENTRY_CATALOG, ENTRY_FIELD, ENTRY_COMMENT } entry_set;

/* What a different entry in a dictionary means. 0: it is compared elsewhere. */
static unsigned entry_kind(entry_set set, const char *__null_terminated key,
                                    unsigned field_kind, int newly_signed) {
#define IS(name) (strcmp(key, name) == 0)
  switch (set) {
    case ENTRY_PAGE:
      if (IS("Annots")) return 0;
      if (IS("LastModified")) return NPDF_CHANGED_METADATA;
      break;
    case ENTRY_CATALOG:
      if (IS("AcroForm")) return 0;
      if (IS("DSS")) return NPDF_CHANGED_VALIDATION;
      if (IS("Metadata") || IS("Extensions") || IS("Version")) return NPDF_CHANGED_METADATA;
      break;
    case ENTRY_FORM:
      if (IS("Fields")) return 0;
      if (IS("SigFlags")) return NPDF_CHANGED_VALIDATION;
      if (IS("NeedAppearances") || IS("DR")) return NPDF_CHANGED_FIELDS;
      break;
    case ENTRY_FIELD:
      if (IS("Kids")) return 0;
      if (newly_signed && (IS("V") || IS("AP") || IS("AS") || IS("F") || IS("M") || IS("MK")))
        return field_kind;
      if (field_kind == NPDF_CHANGED_SIGNATURES) break;
      if (IS("V") || IS("AP") || IS("AS") || IS("I") || IS("RV") || IS("M")) return field_kind;
      break;
    case ENTRY_COMMENT:
      return NPDF_CHANGED_COMMENTS;
  }
#undef IS
  return NPDF_CHANGED_CONTENT;
}

static unsigned kind_of(entry_set set, const npdf_dict_entry *e, unsigned field_kind,
                        int newly_signed) {
  return entry_kind(set, e->key ? e->key : "", field_kind, newly_signed);
}

/* The entries of two dictionaries, one by one. */
static void compare_entries(comparison *c, const npdf_value *a, const npdf_value *b,
                                     entry_set set, unsigned field_kind, int newly_signed,
                                     uint32_t object) {
  const size_t n = npdf_value_dict_length(a), m = npdf_value_dict_length(b);
  const npdf_dict_entry *__bidi_indexable x = npdf_value_dict_entries(a);
  const npdf_dict_entry *__bidi_indexable y = npdf_value_dict_entries(b);
  for (size_t i = 0; x && i < n; ++i) {
    const unsigned kind = kind_of(set, &x[i], field_kind, newly_signed);
    const npdf_value *other = entry_of(b, &x[i]);
    if (kind && (other ? !same(c, &x[i].value, other, kind, 0) : !is_null(before(c), &x[i].value)))
      changed(c, kind, object);
  }
  for (size_t i = 0; y && i < m; ++i) {
    const unsigned kind = kind_of(set, &y[i], field_kind, newly_signed);
    if (kind && !entry_of(a, &y[i]) && !is_null(after(c), &y[i].value)) changed(c, kind, object);
  }
}

static void compare_children(comparison *c, const npdf_value *a, const npdf_value *b,
                             const char *__null_terminated _Noescape key, int to_page, uint32_t object) {
  npdf_value x, y;
  npdf_value_init(&x);
  npdf_value_init(&y);
  get(before(c), a, key, &x);
  get(after(c), b, key, &y);
  compare_lists(c, &x, &y, to_page, object);
  npdf_value_destroy(&x);
  npdf_value_destroy(&y);
}

static void compare_part(comparison *c, item part) {
  npdf_resolved_object a, b;
  npdf_document_load_object(before(c), part.number, part.generation, &a);
  npdf_document_load_object(after(c), part.number, part.generation, &b);
  const int had = a.success && a.value.kind == NPDF_VALUE_DICT;
  const int has = b.success && b.value.kind == NPDF_VALUE_DICT;
  const int is_field = part.kind == PART_FIELD ||
                       (had && entry_is(before(c), &a.value, "Subtype", "Widget"));
  if (!had || !has) {
    if (had || has)
      changed(c, part.kind == PART_PAGE || is_field ? NPDF_CHANGED_CONTENT : NPDF_CHANGED_COMMENTS,
              part.number);
  } else if (part.kind == PART_PAGE) {
    compare_entries(c, &a.value, &b.value, ENTRY_PAGE, 0, 0, part.number);
    compare_children(c, &a.value, &b.value, "Annots", 1, part.number);
  } else if (is_field) {
    unsigned kind = NPDF_CHANGED_FIELDS;
    int newly_signed = 0;
    if (is_signature_field(before(c), &a.value)) {
      npdf_value v, w;
      npdf_value_init(&v);
      npdf_value_init(&w);
      newly_signed = !inherited(before(c), &a.value, "V", &v) && inherited(after(c), &b.value, "V", &w);
      kind = newly_signed ? signature_kind(after(c), &b.value) : NPDF_CHANGED_SIGNATURES;
      npdf_value_destroy(&v);
      npdf_value_destroy(&w);
    }
    if (kind == NPDF_CHANGED_FIELDS && is_locked(c, &a.value)) kind = NPDF_CHANGED_LOCKED;
    compare_entries(c, &a.value, &b.value, ENTRY_FIELD, kind, newly_signed, part.number);
    compare_children(c, &a.value, &b.value, "Kids", 0, part.number);
  } else {
    compare_entries(c, &a.value, &b.value, ENTRY_COMMENT, 0, 0, part.number);
  }
  npdf_resolved_object_destroy(&a);
  npdf_resolved_object_destroy(&b);
}

/* What /Info in the trailer says. */
static void compare_info(comparison *c) {
  npdf_value a, b;
  npdf_value_init(&a);
  npdf_value_init(&b);
  const int had = npdf_document_get_info(before(c), &a), has = npdf_document_get_info(after(c), &b);
  if (had && has ? !same(c, &a, &b, NPDF_CHANGED_METADATA, 0) : had != has)
    changed(c, NPDF_CHANGED_METADATA, npdf_document_info_object(after(c)));
  npdf_value_destroy(&a);
  npdf_value_destroy(&b);
}

static void compare(comparison *c) {
  npdf_value a, b, form, now, fields;
  npdf_value_init(&a);
  npdf_value_init(&b);
  npdf_value_init(&form);
  npdf_value_init(&now);
  npdf_value_init(&fields);
  if (load_catalog(before(c), &a) && load_catalog(after(c), &b)) {
    /* Fields first: some are annotations too, or keys of signatures. */
    if (get(before(c), &a, "AcroForm", &form) && form.kind == NPDF_VALUE_DICT &&
        get(before(c), &form, "Fields", &fields) && fields.kind == NPDF_VALUE_ARRAY)
      find_fields(c, &fields, 0);
    find_pages(c);

    const uint32_t root = npdf_document_root_object(after(c));
    compare_entries(c, &a, &b, ENTRY_CATALOG, 0, 0, root);
    get(after(c), &b, "AcroForm", &now);
    if (form.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&form);
      npdf_value_init(&form);
      npdf_value_set_dict(&form);
    }
    if (now.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&now);
      npdf_value_init(&now);
      npdf_value_set_dict(&now);
    }
    compare_entries(c, &form, &now, ENTRY_FORM, 0, 0, root);
    compare_children(c, &form, &now, "Fields", 0, root);
    for (size_t i = 0; !c->failed && i < c->parts.count; ++i)
      compare_part(c, item_at(&c->parts, i));
    compare_info(c);
    compare_rest(c);
  } else {
    c->failed = 1;
  }
  npdf_value_destroy(&fields);
  npdf_value_destroy(&now);
  npdf_value_destroy(&form);
  npdf_value_destroy(&b);
  npdf_value_destroy(&a);
}

static void release(comparison *_Empties c) {
  npdf_document *_Owned _Nullable old_doc = _Take(c->was);
  if (old_doc) npdf_document_close(old_doc);
  npdf_document *_Owned _Nullable new_doc = _Take(c->is);
  if (new_doc) npdf_document_close(new_doc);
  npdf_imap_destroy(&c->apart);
  npdf_imap_destroy(&c->seen);
  name_list_free(&c->locked);
  free(_Take(c->parts.items));
  free(_Take(c->rest.items));
}

static int is_space(uint8_t c) {
  return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0;
}

static int open(const uint8_t *__counted_by(size) pdf, size_t size,
                const char *_Nullable __null_terminated _Noescape password, npdf_document_out *out) {
  const int ok = password ? npdf_document_open_password(pdf, size, password, out)
                          : npdf_document_open(pdf, size, out);
  return ok && out->doc && !npdf_document_is_repaired(out->doc);
}

int npdf_signature_check_changes(const uint8_t *__counted_by(size) pdf, size_t size,
                                 const char *_Nullable __null_terminated _Noescape password,
                                 const size_t byte_range[4], npdf_signature_changes *result) {
  static const unsigned kAllowed[4] = {
      ~(unsigned)NPDF_CHANGED_LOCKED,
      NPDF_CHANGED_VALIDATION | NPDF_CHANGED_METADATA,
      NPDF_CHANGED_VALIDATION | NPDF_CHANGED_METADATA | NPDF_CHANGED_FIELDS |
          NPDF_CHANGED_SIGNATURES,
      NPDF_CHANGED_VALIDATION | NPDF_CHANGED_METADATA | NPDF_CHANGED_FIELDS |
          NPDF_CHANGED_SIGNATURES | NPDF_CHANGED_COMMENTS,
  };
  *result = (npdf_signature_changes){0};
  if (byte_range[0] != 0 || byte_range[2] > size || byte_range[3] > size - byte_range[2]) return 0;
  size_t end = byte_range[2] + byte_range[3];
  while (end < size && is_space(pdf[end])) ++end;

  npdf_document_out before = {0}, after = {0};
  if (open(pdf, end, password, &before)) open(pdf, size, password, &after);
  comparison c = {0};
  c.was = _Take(before.doc);
  c.is = _Take(after.doc);
  if (c.was && c.is && !npdf_document_is_repaired(c.is)) {
    for (int i = 0; i < 4; ++i) c.range[i] = byte_range[i];
    c.result.certification = npdf_document_certification(c.was);
    compare(&c);
    *result = c.result;
    result->checked = !c.failed;
  }
  release(&c);
  result->allowed = result->checked && !(result->changes & ~kAllowed[result->certification]);
  return result->checked;
}

/* --- earlier versions --- */

static int is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

static int is_at(const uint8_t *__counted_by(size) pdf, size_t size, size_t at,
                 const char *__counted_by(n) word, size_t n) {
  if (at > size || n > size - at) return 0;
  for (size_t i = 0; i < n; ++i)
    if (pdf[at + i] != (uint8_t)word[i]) return 0;
  return 1;
}

/* Whether an index begins at `at`: "xref", or the object that has it. */
static int is_index(const uint8_t *__counted_by(size) pdf, size_t size, size_t at) {
  while (at < size && is_space(pdf[at])) ++at;
  if (is_at(pdf, size, at, "xref", 4)) return 1;
  for (int part = 0; part < 2; ++part) {
    if (at >= size || !is_digit(pdf[at])) return 0;
    while (at < size && is_digit(pdf[at])) ++at;
    if (at >= size || !is_space(pdf[at])) return 0;
    while (at < size && is_space(pdf[at])) ++at;
  }
  return is_at(pdf, size, at, "obj", 3);
}

/* The number after the "startxref" that comes right before `end`, 0 if there is none. */
static size_t index_before(const uint8_t *__counted_by(end) pdf, size_t end) {
  size_t at = end, from = 0, power = 1;
  while (at > 0 && is_space(pdf[at - 1])) --at;
  if (at == 0 || !is_digit(pdf[at - 1])) return 0;
  for (; at > 0 && is_digit(pdf[at - 1]); --at) {
    const size_t digit = pdf[at - 1] - '0';
    if (digit && (power > SIZE_MAX / 10 || digit * power > SIZE_MAX - from)) return 0;
    from += digit * power;
    power = power > SIZE_MAX / 10 ? SIZE_MAX : power * 10;
  }
  while (at > 0 && is_space(pdf[at - 1])) --at;
  return at >= 9 && is_at(pdf, end, at - 9, "startxref", 9) ? from : 0;
}

size_t npdf_revisions(const uint8_t *__counted_by(size) pdf, size_t size,
                      npdf_revision *_Nullable __counted_by(capacity) out, size_t capacity) {
  size_t count = 0, start = 0;
  int linear = 0; /* the first index of a file for viewing while it loads */
  for (size_t i = 0; i < size && i < 1024 && !linear; ++i)
    linear = is_at(pdf, size, i, "/Linearized", 11);
  for (size_t at = 0; at + 5 <= size; ++at) {
    if (pdf[at] != '%' || !is_at(pdf, size, at, "%%EOF", 5)) continue;
    size_t end = at + 5;
    if (end < size && pdf[end] == '\r') ++end;
    if (end < size && pdf[end] == '\n') ++end;
    const size_t xref = index_before(pdf, at);
    if (linear) {
      /* The end of the first part, which most programs give "startxref 0". */
      linear = 0;
      int more = 0;
      for (size_t i = end; i < size && !more; ++i)
        more = pdf[i] == '%' && is_at(pdf, size, i, "%%EOF", 5);
      if (more) {
        at = end - 1;
        continue;
      }
    }
    /* The index is in what was appended. In a file inside this one the offset leads to
     * something else. */
    if (xref < start || xref == 0 || xref >= at || !is_index(pdf, at, xref)) continue;
    /* Some programs store a second index at once, for readers of different age. */
    int added = count == 0;
    for (size_t i = start; i < xref && !added; ++i) added = !is_space(pdf[i]);
    if (!added) {
      if (out && count <= capacity) {
        out[count - 1].end = end;
        out[count - 1].xref = xref;
      }
      start = end;
      at = end - 1;
      continue;
    }
    if (out && count < capacity) {
      out[count].start = start;
      out[count].end = end;
      out[count].xref = xref;
    }
    ++count;
    start = end;
    at = end - 1;
  }
  return count;
}

static int is_new(npdf_document *_Nullable before, npdf_document *after, uint64_t key,
                  int *_Nullable replaced) {
  uint64_t was[2] = {0}, now[2] = {0};
  if (!npdf_document_object_place(after, key, now)) return 0;
  const int known = before && npdf_document_object_place(before, key, was);
  if (replaced) *replaced = known;
  return !known || was[0] != now[0] || was[1] != now[1];
}

int npdf_document_new_objects(npdf_document *_Nullable before, npdf_document *after,
                              npdf_revision_objects *out) {
  npdf_object_list all = {0};
  if (!npdf_document_objects(after, &all)) {
    free(_Take(all.keys));
    return 0;
  }
  const uint64_t *_Nullable __bidi_indexable keys = all.keys;
  size_t n = 0;
  for (size_t i = 0; keys && i < all.count; ++i) n += is_new(before, after, keys[i], NULL);
  struct npdf_revision_object *_Owned _Nullable objects =
      (struct npdf_revision_object *)calloc(n ? n : 1, sizeof(struct npdf_revision_object));
  const int ok = objects != NULL;
  size_t k = 0;
  for (size_t i = 0; objects && keys && i < all.count && k < n; ++i) {
    int replaced = 0;
    if (!is_new(before, after, keys[i], &replaced)) continue;
    objects[k].number = (uint32_t)(keys[i] >> 32);
    objects[k++].replaced = replaced;
  }
  free(_Take(out->objects));
  out->count = ok ? n : 0;
  out->objects = objects;
  free(_Take(all.keys));
  return ok;
}

int npdf_document_deleted_objects(npdf_document *before, npdf_document *after,
                                  npdf_object_list *out) {
  if (!npdf_document_objects(before, out)) return 0;
  uint64_t *_Nullable __bidi_indexable keys = out->keys;
  size_t n = 0;
  for (size_t i = 0; keys && i < out->count; ++i) {
    uint64_t place[2];
    if (npdf_document_object_place(before, keys[i], place) &&
        !npdf_document_object_place(after, keys[i], place))
      keys[n++] = keys[i];
  }
  if (out->keys) {
    uint64_t *_Owned _Nullable kept = _Take(out->keys);
    _Set(out->keys, out->count, kept, n);
  }
  return 1;
}
