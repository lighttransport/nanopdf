/* SPDX-License-Identifier: Apache-2.0
 * npdf-structure.c — tagged-PDF structure tree (see npdf-structure.h).
 */
#include "npdf-structure.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-imap.h"
#include "npdf-object.h"
#include "npdf-worklist.h"
#include "npdf-text-util.h"

#define NPDF_STRUCT_MAX_DEPTH 256
#define NPDF_STRUCT_ROLE_HOPS 8

struct npdf_struct_tree {
  npdf_struct_element *_Nullable _Owned __counted_by(capacity) elements;
  size_t capacity;
  size_t count;
  char *_Owned _Nullable __null_terminated *_Owned _Nullable __counted_by_or_null(string_cap) strings;
  size_t string_count, string_cap;
};

/* Standard structure types (ISO 32000-1 14.8.4). */
static int npdf_struct_is_standard(const char *__null_terminated _Noescape s) {
  static const char *const names[] = {
      "Document", "Part", "Art", "Sect", "Div", "BlockQuote", "Caption", "TOC",
      "TOCI", "Index", "NonStruct", "Private", "H", "H1", "H2", "H3", "H4", "H5",
      "H6", "P", "L", "LI", "Lbl", "LBody", "Table", "TR", "TH", "TD", "THead",
      "TBody", "TFoot", "Span", "Quote", "Note", "Reference", "BibEntry", "Code",
      "Link", "Annot", "Figure", "Formula", "Form", "Ruby", "RB", "RT", "RP",
      "Warichu", "WT", "WP"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    if (strcmp(names[i], s) == 0) return 1;
  return 0;
}

static int npdf_struct_string_grow(npdf_struct_tree *t) {
  if (t->string_count < t->string_cap) return 1;
  size_t cap = t->string_cap ? t->string_cap * 2 : 64;
  if (cap > 0x7FFFFFFFu) return 0;
  char *_Owned _Nullable __null_terminated *_Owned _Nullable p = calloc(cap, sizeof(*p));
  if (!p) return 0;
  if (t->strings) {
    for (size_t i = 0; i < t->string_count; i++) p[i] = _Take(t->strings[i]);
    free(_Take(t->strings));
  }
  _Set(t->strings, t->string_cap, p, cap);
  return 1;
}

/* Add a NUL-terminated string; returns its offset (0 = ""). */
static uint32_t npdf_struct_intern(npdf_struct_tree *t,
                                   const char *_Nullable __null_terminated _Noescape s) {
  if (!s || !s[0]) return 0;
  if (t->string_count >= 0x7FFFFFFFu || !npdf_struct_string_grow(t) || !t->strings) return 0;
  char *_Nullable _Owned __null_terminated copy = npdf_strdup(s);
  if (!copy) return 0;
  t->strings[t->string_count] = _Take(copy);
  t->string_count++;
  return (uint32_t)t->string_count;
}

/* Intern a PDF text string (PDFDocEncoding or UTF-16) as UTF-8. */
static uint32_t npdf_struct_intern_text(npdf_struct_tree *t, const npdf_value *v) {
  if (!v || v->kind != NPDF_VALUE_STRING) return 0;
  size_t n = npdf_value_string_size(v);
  if (n == 0) return 0;
  const uint8_t *__bidi_indexable bytes =
      npdf_bytes_view(npdf_value_string_data(v), n);
  char *_Nullable _Owned __null_terminated s = npdf_pdf_string(bytes, n);
  uint32_t off = npdf_struct_intern(t, s);
  free(s);
  return off;
}

static uint32_t npdf_struct_intern_name(npdf_struct_tree *t, const npdf_value *v) {
  if (!v || v->kind != NPDF_VALUE_NAME) return 0;
  return npdf_struct_intern(t, npdf_value_name(v));
}

/* Map /S through /RoleMap (bounded hops) to a standard type, or 0. */
static uint32_t npdf_struct_standard(npdf_struct_tree *t, const npdf_value *_Nullable role_map,
                                     const char *__null_terminated type) {
  char cur[128];
  snprintf(cur, sizeof(cur), "%s", type);
  for (int hop = 0; hop <= NPDF_STRUCT_ROLE_HOPS; hop++) {
    if (npdf_struct_is_standard(cur)) return npdf_struct_intern(t, cur);
    if (!role_map || role_map->kind != NPDF_VALUE_DICT) return 0;
    const npdf_value *next = npdf_value_dict_get_const(role_map, cur);
    if (!next || next->kind != NPDF_VALUE_NAME) return 0;
    const char *_Nullable __null_terminated n = npdf_value_name(next);
    if (!n) return 0;
    snprintf(cur, sizeof(cur), "%s", n);
  }
  return 0;
}

static int npdf_struct_grow(npdf_struct_tree *t) {
  if (t->count < t->capacity) return 1;
  size_t nc = t->capacity ? t->capacity * 2 : 64;
  if (nc > NPDF_STRUCT_MAX_ELEMENTS) nc = NPDF_STRUCT_MAX_ELEMENTS;
  if (nc <= t->count) return 0;
  npdf_struct_element *_Owned _Nullable tmp = calloc(nc, sizeof(npdf_struct_element));
  if (!tmp) return 0;
  if (t->elements) {
    for (size_t i = 0; i < t->count; i++) tmp[i] = t->elements[i];
  }
  free(_Take(t->elements));
  _Set(t->elements, t->capacity, tmp, nc);
  return 1;
}

static npdf_struct_element *__bidi_indexable npdf_struct_elems(npdf_struct_tree *t) {
  if (!t->elements) abort();
  return t->elements;
}

/* Walk context: the document, the resolved /RoleMap (or NULL) and the
 * object numbers already walked, passed down every call. */
#define NPDF_STRUCT_CTX npdf_document *doc, const npdf_value *_Nullable rm, npdf_imap *visited
#define NPDF_STRUCT_ARGS doc, rm, visited

typedef struct _View {
  const npdf_value *kid;
  uint32_t self;
  uint32_t depth;
  uint32_t page;
  uint32_t object_number;
  int has_object;
} npdf_struct_task;

__unsafe static int npdf_struct_task_push(npdf_worklist *stack, const npdf_value *kid,
                                          uint32_t self, uint32_t depth, uint32_t page,
                                          uint32_t object_number, int has_object) {
  npdf_struct_task *task = (npdf_struct_task *)malloc(sizeof(*task));
  if (!task) return 0;
  task->kid = kid;
  task->self = self;
  task->depth = depth;
  task->page = page;
  task->object_number = object_number;
  task->has_object = has_object;
  if (!npdf_worklist_push(stack, (uintptr_t)task)) {
    free(task);
    return 0;
  }
  return 1;
}

__unsafe static void npdf_struct_visit(NPDF_STRUCT_CTX, npdf_struct_tree *t,
                              const npdf_value *node, uint32_t parent, uint32_t depth,
                              uint32_t page) {
  if (!node) return;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  npdf_worklist_init(&cleanup, (size_t)1 << 20);
  if (!npdf_struct_task_push(&stack, node, parent, depth, page, 0, 0)) goto done;
  while (stack.count) {
    npdf_struct_task *task =
        __unsafe_forge_single(npdf_struct_task *, (void *)npdf_worklist_pop(&stack));
    const npdf_value *kid = task->kid;
    uint32_t self = task->self;
    uint32_t dep = task->depth;
    uint32_t pg_index = task->page;
    uint32_t object_number = task->object_number;
    int has_object = task->has_object;
    free(task);
    if (!kid) continue;
    if (kid->kind == NPDF_VALUE_NUMBER) {
      if (self == NPDF_STRUCT_NONE) continue;
      npdf_struct_element *e = &npdf_struct_elems(t)[self];
      double mcid = kid->is_integer ? (double)kid->integer : kid->real;
      if (e->mcid_count == 0 && mcid >= 0 && mcid <= 0x7FFFFFFF) e->first_mcid = (int32_t)mcid;
      e->mcid_count++;
      continue;
    }
    if (kid->kind == NPDF_VALUE_REFERENCE) {
      uint64_t key = (uint64_t)kid->ref.object_number;
      if (npdf_imap_contains(visited, key)) continue;
      npdf_imap_set(visited, key, 0, 0);
      npdf_resolved_object *ro =
          (npdf_resolved_object *)malloc(sizeof(npdf_resolved_object));
      if (!ro) continue;
      npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, ro);
      if (!ro->success) {
        npdf_resolved_object_destroy(ro);
        free(ro);
        continue;
      }
      if (!npdf_worklist_push(&cleanup, (uintptr_t)ro) ||
          !npdf_struct_task_push(&stack, &ro->value, self, dep, pg_index,
                                 kid->ref.object_number, 1)) {
        npdf_resolved_object_destroy(ro);
        free(ro);
      }
      continue;
    }
    if (kid->kind != NPDF_VALUE_DICT) continue;
    if (dep > NPDF_STRUCT_MAX_DEPTH) continue;
    const npdf_value *type = npdf_value_dict_get_const(kid, "Type");
    const char *_Nullable __null_terminated tn =
        type && type->kind == NPDF_VALUE_NAME ? npdf_value_name(type) : NULL;
    if (tn && strcmp(tn, "MCR") == 0) {
      if (self == NPDF_STRUCT_NONE) continue;
      npdf_struct_element *e = &npdf_struct_elems(t)[self];
      const npdf_value *m = npdf_value_dict_get_const(kid, "MCID");
      if (e->mcid_count == 0 && m && m->kind == NPDF_VALUE_NUMBER && m->is_integer &&
          m->integer >= 0 && m->integer <= 0x7FFFFFFF)
        e->first_mcid = (int32_t)m->integer;
      e->mcid_count++;
      continue;
    }
    if (tn && strcmp(tn, "OBJR") == 0) {
      if (self != NPDF_STRUCT_NONE) npdf_struct_elems(t)[self].objr_count++;
      continue;
    }
    const npdf_value *s = npdf_value_dict_get_const(kid, "S");
    if (!s || s->kind != NPDF_VALUE_NAME) continue;
    uint32_t new_depth = (dep == 0 && self == parent) ? dep : dep;
    if (!npdf_struct_grow(t)) continue;
    uint32_t new_self = (uint32_t)t->count;
    npdf_struct_element e;
    e.parent = self;
    e.depth = new_depth;
    e.child_count = 0;
    e.object_number = has_object ? object_number : 0;
    e.mcid_count = 0;
    e.first_mcid = -1;
    e.objr_count = 0;
    const npdf_value *pgv = npdf_value_dict_get_const(kid, "Pg");
    e.page_index = pg_index;
    if (pgv && pgv->kind == NPDF_VALUE_REFERENCE)
      e.page_index = npdf_document_page_index_of_object(doc, pgv->ref.object_number);
    e.type = npdf_struct_intern_name(t, s);
    e.standard_type = 0;
    const char *_Nullable __null_terminated sn = npdf_value_name(s);
    if (sn) e.standard_type = npdf_struct_standard(t, rm, sn);
    e.id = npdf_struct_intern_text(t, npdf_value_dict_get_const(kid, "ID"));
    e.title = npdf_struct_intern_text(t, npdf_value_dict_get_const(kid, "T"));
    e.lang = npdf_struct_intern_text(t, npdf_value_dict_get_const(kid, "Lang"));
    e.alt_text = npdf_struct_intern_text(t, npdf_value_dict_get_const(kid, "Alt"));
    e.actual_text = npdf_struct_intern_text(t, npdf_value_dict_get_const(kid, "ActualText"));
    e.expansion = npdf_struct_intern_text(t, npdf_value_dict_get_const(kid, "E"));
    npdf_struct_elems(t)[new_self] = e;
    t->count++;
    if (self != NPDF_STRUCT_NONE) npdf_struct_elems(t)[self].child_count++;
    const npdf_value *k = npdf_value_dict_get_const(kid, "K");
    if (!k) continue;
    if (k->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(k);
      for (size_t i = n; i > 0; --i) {
        const npdf_value *item = npdf_value_array_get_const(k, i - 1);
        if (item && !npdf_struct_task_push(&stack, item, new_self, new_depth + 1,
                                           e.page_index, 0, 0))
          break;
      }
    } else {
      (void)npdf_struct_task_push(&stack, k, new_self, new_depth + 1, e.page_index, 0, 0);
    }
  }
done:
  while (cleanup.count) {
    npdf_resolved_object *ro =
        __unsafe_forge_single(npdf_resolved_object *, (void *)npdf_worklist_pop(&cleanup));
    npdf_resolved_object_destroy(ro);
    free(ro);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&cleanup);
}

/* Resolve catalog key `key` into `out` (a copy). */
static int npdf_struct_catalog_get(npdf_document *doc, const char *__null_terminated key,
                                   npdf_value *out) {
  uint32_t root_num = npdf_document_root_object(doc);
  if (root_num == 0) return 0;
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  int ok = 0;
  if (root.success && root.value.kind == NPDF_VALUE_DICT) {
    const npdf_value *v = npdf_value_dict_get_const(&root.value, key);
    if (v) ok = npdf_resolve_copy(doc, v, out);
  }
  npdf_resolved_object_destroy(&root);
  return ok;
}

int npdf_document_is_tagged(npdf_document *doc) {
  if (!doc) return 0;
  npdf_value mi;
  npdf_value_init(&mi);
  int tagged = 0;
  if (npdf_struct_catalog_get(doc, "MarkInfo", &mi) && mi.kind == NPDF_VALUE_DICT) {
    const npdf_value *m = npdf_value_dict_get_const(&mi, "Marked");
    tagged = m && m->kind == NPDF_VALUE_BOOL && m->boolean;
  }
  npdf_value_destroy(&mi);
  return tagged;
}

npdf_struct_tree *_Owned _Nullable npdf_document_load_struct_tree(npdf_document *doc) {
  if (!doc) return NULL;
  npdf_value root;
  npdf_value_init(&root);
  if (!npdf_struct_catalog_get(doc, "StructTreeRoot", &root) || root.kind != NPDF_VALUE_DICT) {
    npdf_value_destroy(&root);
    return NULL;
  }
  npdf_struct_tree *_Owned _Nullable t = calloc(1, sizeof(npdf_struct_tree));
  if (!t) {
    npdf_value_destroy(&root);
    return NULL;
  }

  npdf_value role_map;
  npdf_value_init(&role_map);
  const npdf_value *rm_raw = npdf_value_dict_get_const(&root, "RoleMap");
  int have_rm =
      rm_raw && npdf_resolve_copy(doc, rm_raw, &role_map) && role_map.kind == NPDF_VALUE_DICT;

  const npdf_value *_Nullable rm = NULL;
  if (have_rm) rm = &role_map;
  npdf_imap visited_map = {0};
  npdf_imap *visited = &visited_map;
  const npdf_value *k = npdf_value_dict_get_const(&root, "K");
  if (k && k->kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(k);
    for (size_t i = 0; i < n; i++)
      npdf_struct_visit(NPDF_STRUCT_ARGS, t, npdf_value_array_get_const(k, i),
                        NPDF_STRUCT_NONE, 0, NPDF_STRUCT_NONE);
  } else if (k) {
    npdf_struct_visit(NPDF_STRUCT_ARGS, t, k, NPDF_STRUCT_NONE, 0, NPDF_STRUCT_NONE);
  }
  npdf_imap_destroy(&visited_map);
  npdf_value_destroy(&role_map);
  npdf_value_destroy(&root);

  return t;
}

void npdf_struct_tree_destroy(npdf_struct_tree *_Owned _Nullable t) {
  if (!t) return;
  free(_Take(t->elements));
  if (t->strings) {
    for (size_t i = 0; i < t->string_count; i++) {
      char *_Owned _Nullable s = _Take(t->strings[i]);
      free(s);
    }
    free(_Take(t->strings));
  }
  free(t);
}

size_t npdf_struct_tree_count(const npdf_struct_tree *t) { return t ? t->count : 0; }

int npdf_struct_tree_get(const npdf_struct_tree *t, size_t index, npdf_struct_element *out) {
  if (!t || !out || index >= t->count || !t->elements) return 0;
  *out = t->elements[index];
  return 1;
}

const char *__null_terminated npdf_struct_tree_text(const npdf_struct_tree *t,
                                                             uint32_t offset) {
  if (!t || !t->strings || offset == 0 || offset > t->string_count) return "";
  const char *_Nullable __null_terminated s = t->strings[offset - 1];
  if (s) return s;
  return "";
}

/* IDTree keys are byte strings, not PDF text strings. ParentTree values can
 * be arrays indexed by MCID, with null entries for gaps. Do not flatten them. */
typedef struct {
  npdf_value value;
  unsigned depth;
} npdf_find_task;

__unsafe static void struct_find_push_cleanup(npdf_worklist *stack) {
  while (stack->count) {
    npdf_find_task *t =
        __unsafe_forge_single(npdf_find_task *, (void *)npdf_worklist_pop(stack));
    npdf_value_destroy(&t->value);
    free(t);
  }
}

__unsafe static int struct_find(npdf_document *doc, const npdf_value *node, uint32_t number,
                       const uint8_t *_Nullable __counted_by_or_null(len) id, size_t len,
                       npdf_imap *seen, size_t *budget, unsigned depth, npdf_value *out) {
  if (depth > 64 || !*budget || node->kind != NPDF_VALUE_DICT) return 0;
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 18);
  npdf_find_task *root = (npdf_find_task *)calloc(1, sizeof(*root));
  if (!root) {
    npdf_worklist_destroy(&stack);
    return 0;
  }
  npdf_value_init(&root->value);
  if (!npdf_value_copy(&root->value, node)) {
    npdf_value_destroy(&root->value);
    free(root);
    npdf_worklist_destroy(&stack);
    return 0;
  }
  root->depth = depth;
  if (!npdf_worklist_push(&stack, (uintptr_t)root)) {
    npdf_value_destroy(&root->value);
    free(root);
    npdf_worklist_destroy(&stack);
    return 0;
  }
  int found = 0;
  while (stack.count && !found) {
    npdf_find_task *t =
        __unsafe_forge_single(npdf_find_task *, (void *)npdf_worklist_pop(&stack));
    npdf_value *value = &t->value;
    unsigned cur_depth = t->depth;
    int stop = 0;
    if (cur_depth > 64 || !*budget || value->kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(value);
      free(t);
      continue;
    }
    --*budget;
    const npdf_value *pairs = npdf_value_dict_get_const(value, id ? "Names" : "Nums");
    if (pairs && pairs->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(pairs);
      for (size_t i = 0; i + 1 < n && *budget; i += 2) {
        --*budget;
        const npdf_value *key = npdf_value_array_get_const(pairs, i);
        if (!key) continue;
        if (id) {
          if (key->kind != NPDF_VALUE_STRING || npdf_value_string_size(key) != len) continue;
          const uint8_t *_Nullable bytes = npdf_value_string_data(key);
          if (len && (!bytes || npdf_memcmp_bytes(bytes, id, len))) continue;
        } else if (key->kind != NPDF_VALUE_NUMBER || !key->is_integer ||
                   key->integer != number)
          continue;
        const npdf_value *v = npdf_value_array_get_const(pairs, i + 1);
        if (v && npdf_resolve_copy(doc, v, out)) {
          if (out->kind == NPDF_VALUE_DICT || (!id && out->kind == NPDF_VALUE_ARRAY))
            found = 1;
          else
            npdf_value_destroy(out);
        }
        stop = 1;
        break;
      }
    }
    if (!found && !stop) {
      const npdf_value *kids = npdf_value_dict_get_const(value, "Kids");
      if (kids && kids->kind == NPDF_VALUE_ARRAY) {
        size_t count = npdf_value_array_length(kids);
        for (size_t i = count; i > 0; --i) {
          if (!*budget) break;
          --*budget;
          const npdf_value *kid = npdf_value_array_get_const(kids, i - 1);
          if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
          uint32_t obj = kid->ref.object_number;
          if (npdf_imap_contains(seen, obj)) continue;
          if (!npdf_imap_set(seen, obj, 1, 0)) break;
          npdf_find_task *task = (npdf_find_task *)calloc(1, sizeof(*task));
          if (!task) break;
          npdf_value_init(&task->value);
          if (!npdf_resolve_copy(doc, kid, &task->value)) {
            npdf_value_destroy(&task->value);
            free(task);
            continue;
          }
          task->depth = cur_depth + 1;
          if (!npdf_worklist_push(&stack, (uintptr_t)task)) {
            npdf_value_destroy(&task->value);
            free(task);
            break;
          }
        }
      }
    }
    npdf_value_destroy(value);
    free(t);
  }
  struct_find_push_cleanup(&stack);
  npdf_worklist_destroy(&stack);
  return found;
}

static int struct_lookup(npdf_document *doc, uint32_t number,
                         const uint8_t *_Nullable __counted_by_or_null(len) id, size_t len,
                         npdf_value *out) {
  npdf_value root = {0}, tree = {0}, result = {0};
  npdf_imap seen = {0};
  size_t budget = NPDF_STRUCT_MAX_ELEMENTS;
  int found = 0;
  if (npdf_struct_catalog_get(doc, "StructTreeRoot", &root)) {
    const npdf_value *v = npdf_value_dict_get_const(&root, id ? "IDTree" : "ParentTree");
    if (v && npdf_resolve_copy(doc, v, &tree))
      found = struct_find(doc, &tree, number, id, len, &seen, &budget, 0, &result);
  }
  if (found) npdf_value_move(out, &result);
  npdf_value_destroy(&result);
  npdf_value_destroy(&tree);
  npdf_value_destroy(&root);
  npdf_imap_destroy(&seen);
  return found;
}

int npdf_document_struct_parent(npdf_document *doc, uint32_t key, npdf_value *out) {
  return struct_lookup(doc, key, NULL, 0, out);
}

int npdf_document_struct_id(npdf_document *doc, const uint8_t *__counted_by(len) id,
                            size_t len, npdf_value *out) {
  return id && struct_lookup(doc, 0, id, len, out);
}

/* Resolve a dictionary, class name, or revision-numbered array. ClassMap
 * entries can themselves be arrays, but cannot introduce more class names. */
typedef struct {
  npdf_value value;
  unsigned depth;
  int use_classes;
} npdf_attr_task;

__unsafe static int npdf_attr_push(npdf_worklist *stack, npdf_value *value, unsigned depth,
                                   int use_classes) {
  npdf_attr_task *task = (npdf_attr_task *)malloc(sizeof(*task));
  if (!task) return 0;
  npdf_value_init(&task->value);
  npdf_value_move(&task->value, value);
  task->depth = depth;
  task->use_classes = use_classes;
  if (!npdf_worklist_push(stack, (uintptr_t)task)) {
    npdf_value_destroy(&task->value);
    free(task);
    return 0;
  }
  return 1;
}

__unsafe static int collect_attributes(npdf_document *doc, const npdf_value *raw,
                              const npdf_value *_Nullable classes, npdf_value *array,
                              size_t *budget, unsigned depth) {
  if (!*budget || depth > 4) return 0;
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 16);
  npdf_value root;
  npdf_value_init(&root);
  if (!npdf_resolve_copy(doc, raw, &root) ||
      !npdf_attr_push(&stack, &root, depth, classes != NULL)) {
    npdf_value_destroy(&root);
    npdf_worklist_destroy(&stack);
    return 0;
  }
  int ok = 1;
  while (stack.count && ok) {
    npdf_attr_task *task =
        __unsafe_forge_single(npdf_attr_task *, (void *)npdf_worklist_pop(&stack));
    npdf_value value;
    npdf_value_init(&value);
    npdf_value_move(&value, &task->value);
    unsigned dep = task->depth;
    int use_classes = task->use_classes;
    free(task);
    if (!*budget || dep > 4) {
      ok = 0;
    } else {
      --*budget;
      if (value.kind == NPDF_VALUE_ARRAY) {
        size_t n = npdf_value_array_length(&value);
        for (size_t i = n; i > 0; --i) {
          const npdf_value *v = npdf_value_array_get_const(&value, i - 1);
          npdf_value child;
          npdf_value_init(&child);
          if (!v || !npdf_resolve_copy(doc, v, &child) ||
              !npdf_attr_push(&stack, &child, dep + 1, use_classes)) {
            npdf_value_destroy(&child);
            ok = 0;
            break;
          }
        }
      } else if (use_classes && classes && value.kind == NPDF_VALUE_NAME) {
        const char *_Nullable __null_terminated name = npdf_value_name(&value);
        const npdf_value *v = name ? npdf_value_dict_get_const(classes, name) : NULL;
        if (v) {
          npdf_value child;
          npdf_value_init(&child);
          if (!npdf_resolve_copy(doc, v, &child) ||
              !npdf_attr_push(&stack, &child, dep + 1, 0)) {
            npdf_value_destroy(&child);
            ok = 0;
          }
        }
      } else if (!use_classes && value.kind == NPDF_VALUE_DICT) {
        if (!npdf_value_array_push(array, &value)) ok = 0;
      }
    }
    npdf_value_destroy(&value);
  }
  while (stack.count) {
    npdf_attr_task *task =
        __unsafe_forge_single(npdf_attr_task *, (void *)npdf_worklist_pop(&stack));
    npdf_value_destroy(&task->value);
    free(task);
  }
  npdf_worklist_destroy(&stack);
  return ok;
}

int npdf_document_struct_attributes(npdf_document *doc, const npdf_value *element,
                                    npdf_value *out) {
  if (element->kind != NPDF_VALUE_DICT) return 0;
  npdf_value root = {0}, classes = {0}, result = {0};
  npdf_value_set_array(&result);
  int ok = 1;
  size_t budget = 4096;
  const npdf_value *c = npdf_value_dict_get_const(element, "C");
  if (c && npdf_struct_catalog_get(doc, "StructTreeRoot", &root)) {
    const npdf_value *map = npdf_value_dict_get_const(&root, "ClassMap");
    if (map && npdf_resolve_copy(doc, map, &classes))
      ok = collect_attributes(doc, c, &classes, &result, &budget, 0);
  }
  const npdf_value *a = npdf_value_dict_get_const(element, "A");
  if (ok && a) ok = collect_attributes(doc, a, NULL, &result, &budget, 0);
  if (ok) npdf_value_move(out, &result);
  npdf_value_destroy(&result);
  npdf_value_destroy(&classes);
  npdf_value_destroy(&root);
  return ok;
}
