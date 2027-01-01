/* SPDX-License-Identifier: Apache-2.0
 * npdf-forms.c — AcroForm read and fill (see npdf-forms.h).
 */
#include "npdf-forms.h"
#include "npdf-worklist.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-annot-appearance.h"
#include "npdf-imap.h"
#include "npdf-object.h"
#include "npdf-parser.h"
#include "npdf-xml.h"

#define NPDF_FORM_MAX_DEPTH 64
#define NPDF_SERIALIZE_MAX_DEPTH 64

/* ------------------------------------------------------------------ */
/* serializer                                                          */
/* ------------------------------------------------------------------ */

static int ser_is_delim(unsigned char c) {
  switch (c) {
    case '(': case ')': case '<': case '>': case '[': case ']':
    case '{': case '}': case '/': case '%': case '#':
      return 1;
    default:
      return 0;
  }
}

static void ser_name(npdf_buffer *b, const char *__null_terminated _Noescape s) {
  static const char hex[] = "0123456789ABCDEF";
  npdf_buffer_puts(b, "/");
  const char *__bidi_indexable p = __null_terminated_to_indexable(s);
  const size_t n = strlen(s);
  for (size_t i = 0; i < n; ++i) {
    unsigned char c = (unsigned char)p[i];
    if (c < 0x21 || c > 0x7E || ser_is_delim(c)) {
      char esc[3] = {'#', hex[c >> 4], hex[c & 15]};
      npdf_buffer_append(b, esc, 3);
    } else {
      npdf_buffer_append(b, p + i, 1);
    }
  }
}

static void ser_string(npdf_buffer *b, const npdf_value *v) {
  static const char hex[] = "0123456789ABCDEF";
  size_t n = npdf_value_string_size(v);
  npdf_buffer_puts(b, "<");
  if (n) {
    const uint8_t *__bidi_indexable d =
        npdf_bytes_view(npdf_value_string_data(v), n);
    for (size_t i = 0; i < n; i++) {
      char h[2] = {hex[d[i] >> 4], hex[d[i] & 15]};
      npdf_buffer_append(b, h, 2);
    }
  }
  npdf_buffer_puts(b, ">");
}

/* As bytes in parentheses, which takes less space than hex. */
static void ser_string_literal(npdf_buffer *b, const npdf_value *v) {
  size_t n = npdf_value_string_size(v);
  npdf_buffer_puts(b, "(");
  if (n) {
    const uint8_t *__bidi_indexable d =
        npdf_bytes_view(npdf_value_string_data(v), n);
    for (size_t i = 0; i < n; i++) {
      if (d[i] == '\r') {
        npdf_buffer_puts(b, "\\r");
        continue;
      }
      if (d[i] == '(' || d[i] == ')' || d[i] == '\\') npdf_buffer_puts(b, "\\");
      npdf_buffer_append(b, d + i, 1);
    }
  }
  npdf_buffer_puts(b, ")");
}

/* `numbers`, if given, maps references (number << 32 | generation) to new
 * object numbers; those it does not have become null. */
typedef struct _View {
  const npdf_value *v;
  const char *key;
  const char *lit;
  int depth;
  int kind; /* 0 value, 1 literal, 2 name */
} ser_task;

__unsafe static int ser_push(npdf_worklist *stack, const npdf_value *v, const char *__null_terminated key,
                             const char *__null_terminated lit, int depth, int kind) {
  ser_task *t = (ser_task *)calloc(1, sizeof(*t));
  if (!t) return 0;
  t->v = v;
  t->key = key;
  t->lit = lit;
  t->depth = depth;
  t->kind = kind;
  if (!npdf_worklist_push(stack, (uintptr_t)t)) {
    free(t);
    return 0;
  }
  return 1;
}

__unsafe static int ser_value(const npdf_value *root, npdf_buffer *b, int depth,
                              const npdf_imap *_Nullable numbers) {
  if (depth > NPDF_SERIALIZE_MAX_DEPTH) return 0;
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  if (!ser_push(&stack, root, NULL, NULL, depth, 0)) {
    npdf_worklist_destroy(&stack);
    return 0;
  }
  int ok = 1;
  while (stack.count && ok) {
    ser_task *t = __unsafe_forge_single(ser_task *, (void *)npdf_worklist_pop(&stack));
    const npdf_value *v = t->v;
    const char *key = t->key;
    const char *lit = t->lit;
    int dep = t->depth;
    int kind = t->kind;
    free(t);
    if (kind == 1) {
      npdf_buffer_puts(b, lit);
      continue;
    }
    if (kind == 2) {
      ser_name(b, key);
      continue;
    }
    if (!v || dep > NPDF_SERIALIZE_MAX_DEPTH) {
      ok = 0;
      break;
    }
    switch (v->kind) {
      case NPDF_VALUE_NULL:
        npdf_buffer_puts(b, "null");
        break;
      case NPDF_VALUE_BOOL:
        npdf_buffer_puts(b, v->boolean ? "true" : "false");
        break;
      case NPDF_VALUE_NUMBER: {
        char num[64];
        if (v->is_integer) {
          snprintf(num, sizeof(num), "%lld", (long long)v->integer);
        } else {
          double d = v->real;
          if (!(d == d) || d > 1e15 || d < -1e15) d = 0;
          snprintf(num, sizeof(num), "%.*f", d < 1e4 && d > -1e4 ? 11 : 6, d);
          size_t len = strlen(num);
          while (len > 1 && num[len - 1] == '0') num[--len] = '\0';
          if (len > 1 && num[len - 1] == '.') num[--len] = '\0';
        }
        npdf_buffer_puts(b, num);
        break;
      }
      case NPDF_VALUE_STRING:
        if (numbers)
          ser_string_literal(b, v);
        else
          ser_string(b, v);
        break;
      case NPDF_VALUE_NAME: {
        const char *_Nullable __null_terminated n = npdf_value_name(v);
        if (n) ser_name(b, n);
        else npdf_buffer_puts(b, "/");
        break;
      }
      case NPDF_VALUE_ARRAY: {
        npdf_buffer_puts(b, "[");
        size_t n = npdf_value_array_length(v);
        if (!ser_push(&stack, NULL, NULL, "]", dep, 1)) { ok = 0; break; }
        for (size_t i = n; i > 0; --i) {
          const npdf_value *item = npdf_value_array_get_const(v, i - 1);
          if (!item) { ok = 0; break; }
          if (!ser_push(&stack, item, NULL, NULL, dep + 1, 0)) { ok = 0; break; }
          if (i > 1 && !ser_push(&stack, NULL, NULL, " ", dep, 1)) { ok = 0; break; }
        }
        break;
      }
      case NPDF_VALUE_DICT: {
        npdf_buffer_puts(b, "<<");
        size_t n = npdf_value_dict_length(v);
        const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(v);
        if (!ser_push(&stack, NULL, NULL, ">>", dep, 1)) { ok = 0; break; }
        for (size_t i = n; i > 0 && e; --i) {
          const npdf_dict_entry *ent = &e[i - 1];
          if (!ent->key || (numbers && ent->value.kind == NPDF_VALUE_NULL)) continue;
          if (!ser_push(&stack, &ent->value, NULL, NULL, dep + 1, 0)) { ok = 0; break; }
          if (!ser_push(&stack, NULL, NULL, " ", dep, 1)) { ok = 0; break; }
          if (!ser_push(&stack, NULL, ent->key, NULL, dep, 2)) { ok = 0; break; }
          if (i > 1 && !ser_push(&stack, NULL, NULL, " ", dep, 1)) { ok = 0; break; }
        }
        break;
      }
      case NPDF_VALUE_REFERENCE: {
        char ref[48];
        uint32_t number = v->ref.object_number;
        unsigned generation = v->ref.generation;
        if (numbers) {
          uint64_t k = (uint64_t)number << 32 | generation;
          const npdf_imap_entry *found = npdf_imap_get(numbers, k);
          number = found ? (uint32_t)found->v0 : 0;
          generation = 0;
          if (!number) {
            npdf_buffer_puts(b, "null");
            break;
          }
        }
        snprintf(ref, sizeof(ref), "%u %u R", number, generation);
        npdf_buffer_puts(b, ref);
        break;
      }
      default:
        ok = 0;
        break;
    }
  }
  while (stack.count) {
    ser_task *t = __unsafe_forge_single(ser_task *, (void *)npdf_worklist_pop(&stack));
    free(t);
  }
  npdf_worklist_destroy(&stack);
  return ok;
}

int npdf_value_serialize(const npdf_value *v, npdf_buffer *out) {
  if (!v || !out) return 0;
  return ser_value(v, out, 0, NULL) && !out->failed;
}

int npdf_value_serialize_renumbered(const npdf_value *v, const npdf_imap *numbers,
                                    npdf_buffer *out) {
  return ser_value(v, out, 0, numbers) && !out->failed;
}

/* ------------------------------------------------------------------ */
/* field walk                                                          */
/* ------------------------------------------------------------------ */

/* Copy a PDF text string as UTF-8 into a fixed buffer. */
static void form_text(const npdf_value *_Nullable v, char *__counted_by(cap) out,
                               size_t cap) {
  if (cap == 0) return;
  out[0] = '\0';
  if (!v) return;
  if (v->kind == NPDF_VALUE_NAME) {
    const char *_Nullable __null_terminated n = npdf_value_name(v);
    if (n) snprintf(out, cap, "%s", n);
    return;
  }
  if (v->kind != NPDF_VALUE_STRING) return;
  size_t n = npdf_value_string_size(v);
  if (n == 0) return;
  const uint8_t *__bidi_indexable bytes =
      npdf_bytes_view(npdf_value_string_data(v), n);
  char *_Nullable _Owned __null_terminated s = npdf_pdf_string(bytes, n);
  if (!s) return;
  snprintf(out, cap, "%s", s);
  free(s);
}

/* Values by full field name: `list` holds name, value, name, value..., and
 * `index` maps a name's hash to the position of its value. */
typedef struct {
  npdf_value list;
  npdf_imap index;
} form_values;

static uint64_t form_hash(const char *__null_terminated _Noescape name) {
  uint64_t h = UINT64_C(14695981039346656037);
  for (; *name; ++name) h = (h ^ (uint8_t)*name) * UINT64_C(1099511628211);
  return h;
}

static const npdf_value *_Nullable form_values_get(const form_values *f,
                                                   const char *__null_terminated _Noescape name) {
  const npdf_imap_entry *e = npdf_imap_get(&f->index, form_hash(name));
  if (!e) return NULL;
  size_t at = (size_t)e->v0;
  const npdf_value *key = at ? npdf_value_array_get_const(&f->list, at - 1) : NULL;
  const char *_Nullable __null_terminated found = key ? npdf_value_name(key) : NULL;
  return found && strcmp(found, name) == 0 ? npdf_value_array_get_const(&f->list, at) : NULL;
}

/* Add a value (moved); a later one replaces an earlier one of the same name. */
static int form_values_set(form_values *f, const char *__null_terminated _Noescape name,
                           npdf_value *value) {
  npdf_value key;
  npdf_value_init(&key);
  int ok = npdf_value_set_name(&key, name) && npdf_value_array_push(&f->list, &key) &&
           npdf_value_array_push(&f->list, value);
  npdf_value_destroy(&key);
  return ok && npdf_imap_set(&f->index, form_hash(name),
                             npdf_value_array_length(&f->list) - 1, 0);
}

/* How filled fields look. */
typedef struct {
  npdf_value acroform;
  int redraw; /* viewers have to draw some of them */
  int failed; /* out of memory */
} form_look;

typedef struct {
  /* query: index (UINT32_MAX = count only) or name (NULL = by index) */
  uint32_t target;
  uint32_t counter;
  int found;
  npdf_form_field_info info;
  /* or do something with every field: write it to `fdf`, or fill it from the
   * `entries` */
  int exporting; /* 1 FDF, 2 XFDF */
  npdf_buffer fdf;
  char open[512]; /* the field whose element is not closed yet, for XFDF */
  uint32_t filled;
} form_walk;


static void form_export(npdf_document *doc, const npdf_value *node,
                        const char *__null_terminated _Noescape name,
                        const char *__null_terminated _Noescape type, uint32_t flags,
                        form_walk *w);
static int form_fill_object(npdf_writer *wr, npdf_document *doc, uint32_t num,
                            const char *__null_terminated _Noescape type, uint32_t flags,
                            const npdf_value *value, form_look *look);

typedef struct {
  npdf_value node;
  char name[512];
  char ft[8];
  uint32_t num;
  uint32_t ff;
  int depth;
} form_visit_task;

static void form_task_drop(form_visit_task *_Owned t) {
  npdf_value_destroy(&t->node);
  free(t);
}

__unsafe static int form_task_push(npdf_worklist *stack, const npdf_value *node, uint32_t num,
                          const char *__null_terminated _Noescape parent,
                          const char *__null_terminated _Noescape ft, uint32_t ff,
                          int depth) {
  form_visit_task *t = (form_visit_task *)calloc(1, sizeof(*t));
  if (!t) return 0;
  npdf_value_init(&t->node);
  if (!npdf_value_copy(&t->node, node)) {
    npdf_value_destroy(&t->node);
    free(t);
    return 0;
  }
  char partial[256];
  char name_buf[512];
  char ft_buf[8];
  form_text(npdf_value_dict_get_const(node, "T"), partial, sizeof(partial));
  if (partial[0] && parent[0])
    snprintf(name_buf, sizeof(name_buf), "%s.%s", parent, partial);
  else if (partial[0])
    snprintf(name_buf, sizeof(name_buf), "%s", partial);
  else
    snprintf(name_buf, sizeof(name_buf), "%s", parent);
  snprintf(ft_buf, sizeof(ft_buf), "%s", ft);
  const npdf_value *ftv = npdf_value_dict_get_const(node, "FT");
  if (ftv && ftv->kind == NPDF_VALUE_NAME) {
    const char *_Nullable __null_terminated f = npdf_value_name(ftv);
    if (f) snprintf(ft_buf, sizeof(ft_buf), "%s", f);
  }
  for (size_t i = 0; i < sizeof(t->name) && i < sizeof(name_buf); ++i) t->name[i] = name_buf[i];
  t->name[sizeof(t->name) - 1] = 0;
  for (size_t i = 0; i < sizeof(t->ft) && i < sizeof(ft_buf); ++i) t->ft[i] = ft_buf[i];
  t->ft[sizeof(t->ft) - 1] = 0;
  t->ff = ff;
  const npdf_value *ffv = npdf_value_dict_get_const(node, "Ff");
  if (ffv && ffv->kind == NPDF_VALUE_NUMBER) t->ff = (uint32_t)npdf_value_as_integer(ffv);
  t->num = num;
  t->depth = depth;
  if (!npdf_worklist_push(stack, (uintptr_t)t)) {
    form_task_drop(t);
    return 0;
  }
  return 1;
}

/* Visit field dictionary `node` (object `num`, 0 when direct). */
__unsafe static void form_visit(npdf_document *doc, const npdf_value *node, uint32_t num,
                       const char *__null_terminated _Noescape parent,
                       const char *__null_terminated _Noescape ft,
                       uint32_t ff, int depth, npdf_imap *visited, form_walk *w,
                       npdf_writer *_Nullable writer,
                       const form_values *_Nullable entries,
                       form_look *_Nullable look,
                       const char *_Nullable __null_terminated want) {
  if (!node || node->kind != NPDF_VALUE_DICT || depth > NPDF_FORM_MAX_DEPTH || w->found) return;
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 18);
  if (!form_task_push(&stack, node, num, parent, ft, ff, depth)) {
    npdf_worklist_destroy(&stack);
    return;
  }
  while (stack.count && !w->found) {
    form_visit_task *t =
        __unsafe_forge_single(form_visit_task *, (void *)npdf_worklist_pop(&stack));
    npdf_value *node_v = &t->node;
    char name[512];
    char my_ft[8];
    snprintf(name, sizeof(name), "%s", t->name);
    snprintf(my_ft, sizeof(my_ft), "%s", t->ft);
    uint32_t my_ff = t->ff;
    int cur_depth = t->depth;

    const npdf_value *kids = npdf_value_dict_get_const(node_v, "Kids");
    int has_field_kids = 0;
    if (kids && kids->kind == NPDF_VALUE_ARRAY && cur_depth <= NPDF_FORM_MAX_DEPTH) {
      size_t n = npdf_value_array_length(kids);
      const npdf_value *kid_refs = kids;
      for (size_t i = 0; i < n && !w->found; i++) {
        const npdf_value *kid = npdf_value_array_get_const(kid_refs, i);
        if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
        npdf_resolved_object ro;
        npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, &ro);
        if (ro.success && ro.value.kind == NPDF_VALUE_DICT &&
            npdf_value_dict_get_const(&ro.value, "T")) {
          has_field_kids = 1;
        }
        npdf_resolved_object_destroy(&ro);
      }
      if (has_field_kids && cur_depth < NPDF_FORM_MAX_DEPTH) {
        for (size_t i = n; i > 0 && !w->found; --i) {
          const npdf_value *kid = npdf_value_array_get_const(kid_refs, i - 1);
          if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
          uint64_t key = (uint64_t)kid->ref.object_number;
          if (npdf_imap_contains(visited, key)) continue;
          npdf_resolved_object ro;
          npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, &ro);
          if (ro.success && ro.value.kind == NPDF_VALUE_DICT &&
              npdf_value_dict_get_const(&ro.value, "T")) {
            npdf_imap_set(visited, key, 0, 0);
            (void)form_task_push(&stack, &ro.value, kid->ref.object_number, name, my_ft,
                                 my_ff, cur_depth + 1);
          }
          npdf_resolved_object_destroy(&ro);
        }
        form_task_drop(t);
        continue;
      }
    }
    if (!has_field_kids && name[0] && !w->found) {
      if (w->exporting) {
        form_export(doc, node_v, name, my_ft, my_ff, w);
      } else if (entries && writer && look) {
        const npdf_value *value = form_values_get(entries, name);
        if (value && t->num && form_fill_object(writer, doc, t->num, my_ft, my_ff, value, look))
          w->filled++;
      } else {
        int match = 0;
        if (w->target == UINT32_MAX - 1) {
          match = want && strcmp(want, name) == 0;
        } else {
          match = w->counter == w->target;
        }
        if (match) {
          size_t n2 = strlen(name);
          if (n2 >= sizeof(w->info.name)) n2 = sizeof(w->info.name) - 1;
          for (size_t k = 0; k < n2; ++k) w->info.name[k] = name[k];
          w->info.name[n2] = 0;
          size_t tl = strlen(my_ft);
          if (tl >= sizeof(w->info.type)) tl = sizeof(w->info.type) - 1;
          for (size_t k = 0; k < tl; ++k) w->info.type[k] = my_ft[k];
          w->info.type[tl] = 0;
          form_text(npdf_value_dict_get_const(node_v, "V"), w->info.value,
                    sizeof(w->info.value));
          w->info.object_number = t->num;
          w->info.flags = my_ff;
          w->found = 1;
        } else if (w->counter < UINT32_MAX - 2) {
          w->counter++;
        }
      }
    }
    form_task_drop(t);
  }
  while (stack.count) {
    form_visit_task *t =
        __unsafe_forge_single(form_visit_task *, (void *)npdf_worklist_pop(&stack));
    form_task_drop(t);
  }
  npdf_worklist_destroy(&stack);
}

/* Resolve catalog /AcroForm into `out`; sets *acro_num when indirect. */
static int form_acroform(npdf_document *doc, npdf_value *out, uint32_t *acro_num) {
  *acro_num = 0;
  uint32_t root_num = npdf_document_root_object(doc);
  if (root_num == 0) return 0;
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  int ok = 0;
  if (root.success && root.value.kind == NPDF_VALUE_DICT) {
    const npdf_value *af = npdf_value_dict_get_const(&root.value, "AcroForm");
    if (af) {
      if (af->kind == NPDF_VALUE_REFERENCE) *acro_num = af->ref.object_number;
      ok = npdf_resolve_copy(doc, af, out) && out->kind == NPDF_VALUE_DICT;
    }
  }
  npdf_resolved_object_destroy(&root);
  return ok;
}

static void form_run(npdf_document *doc, form_walk *w,
                     npdf_writer *_Nullable writer,
                     const form_values *_Nullable entries,
                     form_look *_Nullable look,
                     const char *_Nullable __null_terminated want) {
  npdf_value acro;
  npdf_value_init(&acro);
  uint32_t acro_num = 0;
  if (form_acroform(doc, &acro, &acro_num)) {
    npdf_value fields;
    npdf_value_init(&fields);
    const npdf_value *f = npdf_value_dict_get_const(&acro, "Fields");
    if (f && npdf_resolve_copy(doc, f, &fields) && fields.kind == NPDF_VALUE_ARRAY) {
      npdf_imap visited = {0};
      size_t n = npdf_value_array_length(&fields);
      for (size_t i = 0; i < n && !w->found; i++) {
        const npdf_value *ref = npdf_value_array_get_const(&fields, i);
        if (!ref || ref->kind != NPDF_VALUE_REFERENCE) continue;
        uint64_t key = (uint64_t)ref->ref.object_number;
        if (npdf_imap_contains(&visited, key)) continue;
        npdf_imap_set(&visited, key, 0, 0);
        npdf_resolved_object ro;
        npdf_document_load_object(doc, ref->ref.object_number, ref->ref.generation, &ro);
        if (ro.success)
          form_visit(doc, &ro.value, ref->ref.object_number, "", "", 0, 0, &visited, w,
                     writer, entries, look, want);
        npdf_resolved_object_destroy(&ro);
      }
      npdf_imap_destroy(&visited);
    }
    npdf_value_destroy(&fields);
  }
  npdf_value_destroy(&acro);
}

static void form_walk_destroy(form_walk *_Empties w) {
  npdf_buffer_destroy(&w->fdf);
}
static void form_walk_init(form_walk *w, uint32_t target) {
  w->target = target;
  w->counter = 0;
  w->found = 0;
  w->info.name[0] = '\0';
  w->info.type[0] = '\0';
  w->info.value[0] = '\0';
  w->info.object_number = 0;
  w->info.flags = 0;
  w->exporting = 0;
  w->open[0] = '\0';
  w->filled = 0;
}

uint32_t npdf_document_form_field_count(npdf_document *doc) {
  if (!doc) return 0;
  form_walk w = {0};
  form_walk_init(&w, UINT32_MAX);
  form_run(doc, &w, NULL, NULL, NULL, NULL);
  uint32_t counter = w.counter;
  form_walk_destroy(&w);
  return counter;
}

int npdf_document_get_form_field(npdf_document *doc, uint32_t index,
                                 npdf_form_field_info *out) {
  if (!doc || !out || index >= UINT32_MAX - 2) return 0;
  form_walk w = {0};
  form_walk_init(&w, index);
  form_run(doc, &w, NULL, NULL, NULL, NULL);
  if (!w.found) {
    form_walk_destroy(&w);
    return 0;
  }
  *out = w.info;
  form_walk_destroy(&w);
  return 1;
}

/* ------------------------------------------------------------------ */
/* fill                                                                */
/* ------------------------------------------------------------------ */

int npdf_writer_replace_value(npdf_writer *wr, uint32_t num, const npdf_value *v) {
  npdf_buffer b = {0};
  int ok = npdf_value_serialize(v, &b) && b.data;
  if (ok)
    ok = npdf_writer_replace_object(wr, num, 0, npdf_bytes_view(b.data, b.size),
                                    b.size);
  npdf_buffer_destroy(&b);
  return ok;
}

uint32_t npdf_writer_add_value(npdf_writer *wr, const npdf_value *v) {
  npdf_buffer b = {0};
  uint32_t num = 0;
  if (npdf_value_serialize(v, &b) && b.data)
    num = npdf_writer_add_object(wr, npdf_bytes_view(b.data, b.size), b.size);
  npdf_buffer_destroy(&b);
  return num;
}

int npdf_dict_set_text(npdf_value *dict, const char *__null_terminated _Noescape key,
                       const char *__null_terminated _Noescape utf8) {
  size_t len = strlen(utf8);
  npdf_value s = {0};
  npdf_value_init(&s);
  if (!len) {
    int ok = npdf_value_set_string(&s, npdf_bytes_view("", 0), 0) &&
             npdf_value_dict_set(dict, key, &s);
    npdf_value_destroy(&s);
    return ok;
  }
  const char *__bidi_indexable ui = __null_terminated_to_indexable(utf8);
  const uint8_t *__bidi_indexable p = npdf_bytes_view(ui, len);
  int ascii = 1;
  for (size_t i = 0; i < len; i++)
    if (p[i] >= 0x80) ascii = 0;
  if (ascii) {
    if (!npdf_value_set_string(&s, p, len)) { npdf_value_destroy(&s); return 0; }
  } else {
    /* UTF-8 -> UTF-16BE with BOM (surrogate pairs for > U+FFFF). */
    uint8_t *_Owned _Nullable u = malloc(2 + len * 4);
    if (!u) {
      npdf_value_destroy(&s);
      return 0;
    }
    size_t o = 0;
    u[o++] = 0xFE;
    u[o++] = 0xFF;
    size_t i = 0;
    while (i < len) {
      uint32_t cp = p[i];
      size_t extra = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
      if (extra) cp &= (0x3Fu >> extra);
      if (i + extra >= len + (extra ? 0 : 1)) extra = 0;
      for (size_t k = 1; k <= extra && i + k < len; k++) cp = (cp << 6) | (p[i + k] & 0x3F);
      i += extra + 1;
      if (cp >= 0x10000 && cp <= 0x10FFFF) {
        cp -= 0x10000;
        uint32_t hi = 0xD800 + (cp >> 10), lo = 0xDC00 + (cp & 0x3FF);
        u[o++] = (uint8_t)(hi >> 8);
        u[o++] = (uint8_t)hi;
        u[o++] = (uint8_t)(lo >> 8);
        u[o++] = (uint8_t)lo;
      } else {
        if (cp > 0xFFFF) cp = 0xFFFD;
        u[o++] = (uint8_t)(cp >> 8);
        u[o++] = (uint8_t)cp;
      }
    }
    int ok = npdf_value_set_string(&s, npdf_bytes_view(u, o), o);
    free(_Take(u));
    if (!ok) {
      npdf_value_destroy(&s);
      return 0;
    }
  }
  int ok = npdf_value_dict_set(dict, key, &s);
  npdf_value_destroy(&s);
  return ok;
}

static int form_set_name(npdf_value *dict, const char *__null_terminated key,
                         const char *__null_terminated _Noescape name) {
  npdf_value n;
  npdf_value_init(&n);
  if (!npdf_value_set_name(&n, name)) {
    npdf_value_destroy(&n);
    return 0;
  }
  int ok = npdf_value_dict_set(dict, key, &n);
  npdf_value_destroy(&n);
  return ok;
}

static int form_draw_state(npdf_writer *wr, npdf_document *doc, npdf_value *widget,
                           const char *__null_terminated _Noescape state, form_look *look);

/* /AS for a widget: `state` if its /AP /N has that appearance, else /Off. Without any
 * appearances a check box is on in every state but Off; a radio button cannot tell. */
static int form_widget_state(npdf_writer *wr, npdf_document *doc, npdf_value *widget,
                             const char *__null_terminated _Noescape state, int radio,
                             form_look *look) {
  int has_state = !radio;
  const npdf_value *ap = npdf_value_dict_get_const(widget, "AP");
  npdf_value apv, nv;
  npdf_value_init(&apv);
  npdf_value_init(&nv);
  if (ap && npdf_resolve_copy(doc, ap, &apv) && apv.kind == NPDF_VALUE_DICT) {
    const npdf_value *n = npdf_value_dict_get_const(&apv, "N");
    if (n && npdf_resolve_copy(doc, n, &nv) && nv.kind == NPDF_VALUE_DICT)
      has_state = npdf_value_dict_get_const(&nv, state) != NULL;
  }
  npdf_value_destroy(&nv);
  npdf_value_destroy(&apv);
  if (!has_state || strcmp(state, "Off") == 0) return form_set_name(widget, "AS", "Off");
  return form_set_name(widget, "AS", state) && form_draw_state(wr, doc, widget, state, look);
}

/* Set /NeedAppearances on the AcroForm (its own object, or the catalog when the
 * AcroForm dictionary is direct), or take it away. */
static int form_need_appearances(npdf_writer *wr, npdf_document *doc, int need) {
  npdf_value t;
  npdf_value_init(&t);
  if (need) npdf_value_set_bool(&t, 1);
  else npdf_value_set_null(&t);
  uint32_t acro_num = 0;
  npdf_value acro;
  npdf_value_init(&acro);
  int ok = form_acroform(doc, &acro, &acro_num);
  if (ok && acro_num) {
    ok = npdf_value_dict_set(&acro, "NeedAppearances", &t);
    if (ok) ok = npdf_writer_replace_value(wr, acro_num, &acro);
  } else if (ok) {
    uint32_t root_num = npdf_document_root_object(doc);
    npdf_resolved_object root;
    npdf_document_load_object(doc, root_num, 0, &root);
    ok = root.success && root.value.kind == NPDF_VALUE_DICT &&
         npdf_value_dict_set(&acro, "NeedAppearances", &t) &&
         npdf_value_dict_set(&root.value, "AcroForm", &acro);
    if (ok) ok = npdf_writer_replace_value(wr, root_num, &root.value);
    npdf_resolved_object_destroy(&root);
  }
  npdf_value_destroy(&acro);
  npdf_value_destroy(&t);
  return ok;
}

#define FORM_RADIO (1u << 15)
#define FORM_PUSH_BUTTON (1u << 16)
#define FORM_NO_EXPORT 4u

/* Drop dict[key]: a null value counts as absent. */
static int form_drop(npdf_value *dict, const char *__null_terminated key) {
  if (!npdf_value_dict_get_const(dict, key)) return 1;
  npdf_value none;
  npdf_value_init(&none);
  npdf_value_set_null(&none);
  int ok = npdf_value_dict_set(dict, key, &none);
  npdf_value_destroy(&none);
  return ok;
}

static uint32_t form_add_body(npdf_writer *wr, const npdf_buffer *b) {
  if (b->failed || !b->data) return 0;
  return npdf_writer_add_object(wr, npdf_bytes_view(b->data, b->size), b->size);
}
static void form_free(npdf_buffer *_Empties b) { npdf_buffer_destroy(b); }
static void form_append(npdf_buffer *to, const npdf_buffer *from) {
  if (from->failed) to->failed = 1;
  if (from->data && from->size)
    npdf_buffer_append(to, npdf_bytes_view(from->data, from->size), from->size);
}

/* Draw the widget `shown` as an object of its own. Returns its number, or 0 if there is
 * nothing to draw or it did not work. It is drawn where the widget is on the page, which
 * /BBox then maps onto itself. */
static uint32_t form_picture(npdf_writer *wr, npdf_document *doc, const npdf_value *shown,
                             form_look *look) {
  double r[4];
  if (npdf_annot_numbers(doc, shown, "Rect", r, 4) != 4) return 0;
  npdf_value resources;
  npdf_buffer content = {0}, body = {0};
  size_t missing = 0;
  uint32_t number = 0;
  int drawn = npdf_annot_field_appearance(doc, wr, shown, &look->acroform, &content,
                                          &resources, &missing);
  if (!drawn || missing) look->redraw = 1;
  if (drawn) {
    char part[256];
    snprintf(part, sizeof(part), "<</Type /XObject /Subtype /Form /BBox [%.3f %.3f %.3f %.3f] ",
             r[0], r[1], r[2], r[3]);
    npdf_buffer_puts(&body, part);
    npdf_buffer_puts(&body, "/Resources ");
    int ok = npdf_value_serialize(&resources, &body);
    snprintf(part, sizeof(part), " /Length %zu>>\nstream\n", content.size);
    npdf_buffer_puts(&body, part);
    form_append(&body, &content);
    npdf_buffer_puts(&body, "\nendstream");
    if (ok) number = form_add_body(wr, &body);
    look->failed |= number == 0;
  }
  form_free(&content);
  form_free(&body);
  npdf_value_destroy(&resources);
  return number;
}

/* Whether the widget cannot be seen on its page. */
static int form_no_area(npdf_document *doc, const npdf_value *widget) {
  double r[4];
  return npdf_annot_numbers(doc, widget, "Rect", r, 4) != 4 || r[0] == r[2] || r[1] == r[3];
}

/* Make picture `number` the widget's normal appearance, that of `state` if it has states. */
static int form_set_picture(npdf_document *doc, npdf_value *widget, uint32_t number,
                            const char *_Nullable __null_terminated _Noescape state) {
  npdf_value ap, states, ref;
  npdf_value_init(&ap);
  npdf_value_init(&states);
  npdf_value_init(&ref);
  npdf_value_set_reference(&ref, number, 0);
  int ok = 1;
  if (state) {
    const npdf_value *old = npdf_value_dict_get_const(widget, "AP");
    if (!old || !npdf_resolve_copy(doc, old, &ap) || ap.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&ap);
      npdf_value_set_dict(&ap);
    }
    const npdf_value *n = npdf_value_dict_get_const(&ap, "N");
    if (!n || !npdf_resolve_copy(doc, n, &states) || states.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&states);
      npdf_value_set_dict(&states);
    }
    ok = npdf_value_dict_set(&states, state, &ref) && npdf_value_dict_set(&ap, "N", &states);
  } else {
    npdf_value_set_dict(&ap);
    ok = npdf_value_dict_set(&ap, "N", &ref);
  }
  ok = ok && npdf_value_dict_set(widget, "AP", &ap);
  npdf_value_destroy(&ref);
  npdf_value_destroy(&states);
  npdf_value_destroy(&ap);
  return ok;
}

/* Give a text or choice field's widget, or a push button, the picture of `value`, or of
 * its own /V. */
static int form_draw(npdf_writer *wr, npdf_document *doc, npdf_value *widget,
                     const npdf_value *_Nullable value, form_look *look) {
  if (form_no_area(doc, widget)) return 1;
  npdf_value shown, v;
  npdf_value_init(&shown);
  npdf_value_init(&v);
  int ok = npdf_value_copy(&shown, widget) &&
           (!value || (npdf_value_copy(&v, value) && npdf_value_dict_set(&shown, "V", &v)));
  uint32_t number = ok ? form_picture(wr, doc, &shown, look) : 0;
  if (number) ok = form_set_picture(doc, widget, number, NULL);
  npdf_value_destroy(&v);
  npdf_value_destroy(&shown);
  return ok && !look->failed;
}

/* Whether the widget has a picture for `state` that shows anything. */
static int form_has_picture(npdf_document *doc, const npdf_value *widget,
                            const char *__null_terminated _Noescape state) {
  npdf_value ap, states;
  npdf_value_init(&ap);
  npdf_value_init(&states);
  int found = 0;
  const npdf_value *v = npdf_value_dict_get_const(widget, "AP");
  if (v && npdf_resolve_copy(doc, v, &ap) && ap.kind == NPDF_VALUE_DICT) {
    const npdf_value *n = npdf_value_dict_get_const(&ap, "N");
    if (n && npdf_resolve_copy(doc, n, &states) && states.kind == NPDF_VALUE_DICT) {
      const npdf_value *picture = npdf_value_dict_get_const(&states, state);
      if (picture && picture->kind == NPDF_VALUE_REFERENCE) {
        npdf_resolved_object stream;
        npdf_document_load_object(doc, picture->ref.object_number, picture->ref.generation,
                                  &stream);
        found = stream.success && stream.value.kind == NPDF_VALUE_STREAM &&
                !npdf_document_stream_is_empty(doc, &stream.value, picture->ref.object_number,
                                               picture->ref.generation);
        npdf_resolved_object_destroy(&stream);
      }
    }
  }
  npdf_value_destroy(&states);
  npdf_value_destroy(&ap);
  return found;
}

/* Give a check box or radio button a picture for `state` if it has none. */
static int form_draw_state(npdf_writer *wr, npdf_document *doc, npdf_value *widget,
                           const char *__null_terminated _Noescape state, form_look *look) {
  if (form_no_area(doc, widget) || form_has_picture(doc, widget, state)) return 1;
  npdf_value shown;
  npdf_value_init(&shown);
  int ok = npdf_value_copy(&shown, widget) && form_set_name(&shown, "AS", state);
  uint32_t number = ok ? form_picture(wr, doc, &shown, look) : 0;
  if (number) ok = form_set_picture(doc, widget, number, state);
  npdf_value_destroy(&shown);
  return ok && !look->failed;
}

/* Draw the widgets that are separate from their field, for its new value. */
static int form_draw_kids(npdf_writer *wr, npdf_document *doc, const npdf_value *field,
                          form_look *look) {
  const npdf_value *entry = npdf_value_dict_get_const(field, "Kids");
  npdf_value kids;
  npdf_value_init(&kids);
  int ok = 1;
  if (entry && npdf_resolve_copy(doc, entry, &kids) && kids.kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(&kids);
    for (size_t i = 0; i < n && ok; i++) {
      const npdf_value *kid = npdf_value_array_get_const(&kids, i);
      if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
      npdf_resolved_object ko;
      npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, &ko);
      if (ko.success && ko.value.kind == NPDF_VALUE_DICT)
        ok = form_draw(wr, doc, &ko.value, npdf_value_dict_get_const(field, "V"), look) &&
             npdf_writer_replace_value(wr, kid->ref.object_number, &ko.value);
      npdf_resolved_object_destroy(&ko);
    }
  }
  npdf_value_destroy(&kids);
  return ok;
}

/* Set the value of terminal field `num`: text as a string, a choice as a string
 * or an array of them, a button as the name of a state. */
static int form_fill_object(npdf_writer *wr, npdf_document *doc, uint32_t num,
                            const char *__null_terminated _Noescape type, uint32_t flags,
                            const npdf_value *value, form_look *look) {
  int is_btn = strcmp(type, "Btn") == 0;
  if (strcmp(type, "Sig") == 0 || (is_btn && flags & FORM_PUSH_BUTTON)) return 0;
  npdf_resolved_object ro;
  npdf_document_load_object(doc, num, 0, &ro);
  int ok = ro.success && ro.value.kind == NPDF_VALUE_DICT;
  if (ok && is_btn) {
    char state[256];
    form_text(value, state, sizeof(state));
    ok = state[0] != '\0' && form_set_name(&ro.value, "V", state);
    /* Merged field/widget, or separate widget kids. */
    int radio = (flags & FORM_RADIO) != 0;
    if (ok && (npdf_value_dict_get_const(&ro.value, "AP") ||
               npdf_value_dict_get_const(&ro.value, "AS")))
      ok = form_widget_state(wr, doc, &ro.value, state, radio, look);
    const npdf_value *kids = npdf_value_dict_get_const(&ro.value, "Kids");
    if (ok && kids && kids->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(kids);
      for (size_t i = 0; i < n && ok; i++) {
        const npdf_value *kid = npdf_value_array_get_const(kids, i);
        if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
        npdf_resolved_object ko;
        npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, &ko);
        if (ko.success && ko.value.kind == NPDF_VALUE_DICT) {
          ok = form_widget_state(wr, doc, &ko.value, state, radio, look);
          if (ok) ok = npdf_writer_replace_value(wr, kid->ref.object_number, &ko.value);
        }
        npdf_resolved_object_destroy(&ko);
      }
    }
  } else if (ok) {
    npdf_value v;
    npdf_value_init(&v);
    if (value->kind == NPDF_VALUE_STRING ||
        (value->kind == NPDF_VALUE_ARRAY && strcmp(type, "Ch") == 0)) {
      ok = npdf_value_copy(&v, value) && npdf_value_dict_set(&ro.value, "V", &v);
    } else if (value->kind == NPDF_VALUE_NAME) {
      const char *_Nullable __null_terminated name = npdf_value_name(value);
      ok = name && npdf_dict_set_text(&ro.value, "V", name);
    } else {
      ok = 0;
    }
    npdf_value_destroy(&v);
    /* The rich text and the selected indices describe the old value. */
    if (ok) ok = form_drop(&ro.value, "RV") && form_drop(&ro.value, "I");
    if (ok) ok = form_draw(wr, doc, &ro.value, NULL, look) &&
                 form_draw_kids(wr, doc, &ro.value, look);
  }
  if (ok) ok = npdf_writer_replace_value(wr, num, &ro.value);
  npdf_resolved_object_destroy(&ro);
  return ok;
}

static int form_fill(npdf_writer *wr, npdf_document *doc, const char *__null_terminated name,
                     const char *__null_terminated value, form_look *look) {
  form_walk w = {0};
  form_walk_init(&w, UINT32_MAX - 1);
  form_run(doc, &w, NULL, NULL, NULL, name);
  if (!w.found || w.info.object_number == 0) {
    form_walk_destroy(&w);
    return 0;
  }
  npdf_value holder;
  npdf_value_init(&holder);
  npdf_value_set_dict(&holder);
  int ok = npdf_dict_set_text(&holder, "V", value);
  const npdf_value *v = npdf_value_dict_get_const(&holder, "V");
  char type[8] = {0};
  for (size_t ti = 0; ti + 1 < sizeof(type) && w.info.type[ti]; ++ti)
    type[ti] = w.info.type[ti];
  ok = ok && v && form_fill_object(wr, doc, w.info.object_number, type, w.info.flags, v, look);
  npdf_value_destroy(&holder);
  form_walk_destroy(&w);
  return ok;
}

/* /Ff of a widget or the field it belongs to. */
static uint32_t form_inherited_flags(npdf_document *doc, const npdf_value *widget) {
  npdf_value at;
  npdf_value_init(&at);
  uint32_t flags = 0;
  int ok = npdf_value_copy(&at, widget);
  for (int depth = 0; ok && depth < NPDF_FORM_MAX_DEPTH && at.kind == NPDF_VALUE_DICT; ++depth) {
    const npdf_value *ff = npdf_value_dict_get_const(&at, "Ff");
    if (ff && ff->kind == NPDF_VALUE_NUMBER) {
      flags = (uint32_t)npdf_value_as_integer(ff);
      break;
    }
    const npdf_value *up = npdf_value_dict_get_const(&at, "Parent");
    npdf_value parent;
    npdf_value_init(&parent);
    ok = up && npdf_resolve_copy(doc, up, &parent);
    npdf_value_destroy(&at);
    npdf_value_move(&at, &parent);
  }
  npdf_value_destroy(&at);
  return flags;
}

/* The name of the state in which a button without any pictures is on. */
static void form_on_state(npdf_document *doc, const npdf_value *widget, uint32_t num,
                          char *__counted_by(cap) out, size_t cap) {
  out[0] = 0;
  const npdf_value *as = npdf_value_dict_get_const(widget, "AS");
  if (as && as->kind == NPDF_VALUE_NAME) form_text(as, out, cap);
  if (out[0] && !(out[0] == 'O' && out[1] == 'f' && out[2] == 'f' && !out[3])) return;
  snprintf(out, cap, "Yes");
  /* A radio button is told from the others by its place among them. */
  const npdf_value *up = npdf_value_dict_get_const(widget, "Parent");
  if (!up || npdf_value_dict_get_const(widget, "T")) return;
  npdf_value parent, kids;
  npdf_value_init(&parent);
  npdf_value_init(&kids);
  if (npdf_resolve_copy(doc, up, &parent) && parent.kind == NPDF_VALUE_DICT) {
    const npdf_value *k = npdf_value_dict_get_const(&parent, "Kids");
    if (k && npdf_resolve_copy(doc, k, &kids) && kids.kind == NPDF_VALUE_ARRAY &&
        npdf_value_array_length(&kids) > 1) {
      for (size_t i = 0; i < npdf_value_array_length(&kids); ++i) {
        const npdf_value *kid = npdf_value_array_get_const(&kids, i);
        if (kid && kid->kind == NPDF_VALUE_REFERENCE && kid->ref.object_number == num)
          snprintf(out, cap, "%zu", i);
      }
    }
  }
  npdf_value_destroy(&kids);
  npdf_value_destroy(&parent);
}

/* Draw a check box or radio button in every state it lacks a picture of. */
static int form_draw_button(npdf_writer *wr, npdf_document *doc, npdf_value *widget,
                            uint32_t num, form_look *look, int *changed) {
  npdf_value ap, states;
  npdf_value_init(&ap);
  npdf_value_init(&states);
  const npdf_value *v = npdf_value_dict_get_const(widget, "AP");
  if (v && npdf_resolve_copy(doc, v, &ap) && ap.kind == NPDF_VALUE_DICT) {
    const npdf_value *n = npdf_value_dict_get_const(&ap, "N");
    if (n) npdf_resolve_copy(doc, n, &states);
  }
  int ok = 1;
  size_t count = states.kind == NPDF_VALUE_DICT ? npdf_value_dict_length(&states) : 0;
  if (states.kind == NPDF_VALUE_STREAM) {
    count = 0; /* it looks the same in every state */
  } else if (!count) {
    char state[256];
    form_on_state(doc, widget, num, state, sizeof(state));
    const npdf_value *as = npdf_value_dict_get_const(widget, "AS");
    ok = (as || form_set_name(widget, "AS", "Off")) &&
         form_draw_state(wr, doc, widget, state, look) &&
         form_draw_state(wr, doc, widget, "Off", look);
    *changed = 1;
  }
  for (size_t i = 0; ok && i < count; ++i) {
    const npdf_dict_entry *_Nullable __bidi_indexable entries = npdf_value_dict_entries(&states);
    const char *_Nullable __null_terminated state = NULL;
    state = entries ? entries[i].key : NULL;
    if (!state || strcmp(state, "Off") == 0 || form_has_picture(doc, widget, state)) continue;
    ok = form_draw_state(wr, doc, widget, state, look);
    *changed = 1;
  }
  npdf_value_destroy(&states);
  npdf_value_destroy(&ap);
  return ok;
}

/* Draw annotation `num` (0 if it has no number) if it is a field that needs it. */
static int form_draw_widget(npdf_writer *wr, npdf_document *doc, npdf_value *widget,
                            uint32_t num, int all, form_look *look, int *changed) {
  char type[8] = {0};
  const npdf_value *sub = npdf_value_dict_get_const(widget, "Subtype");
  const char *_Nullable __null_terminated name =
      sub && sub->kind == NPDF_VALUE_NAME ? npdf_value_name(sub) : NULL;
  if (!name || strcmp(name, "Widget") != 0 || form_no_area(doc, widget) ||
      !npdf_annot_field_type(doc, widget, type))
    return 1;
  const int button = npdf_memcmp_bytes(type, "Btn", 4) == 0;
  const int text = npdf_memcmp_bytes(type, "Tx", 3) == 0 || npdf_memcmp_bytes(type, "Ch", 3) == 0;
  if (button && !(form_inherited_flags(doc, widget) & FORM_PUSH_BUTTON))
    return form_draw_button(wr, doc, widget, num, look, changed);
  const int bare = !npdf_value_dict_get_const(widget, "AP");
  if (!(text && (all || bare)) && !(button && bare)) return 1;
  *changed = 1;
  return form_draw(wr, doc, widget, NULL, look);
}

/* The same for all annotations of a page. */
static int form_draw_page(npdf_writer *wr, npdf_document *doc, uint32_t index, int all,
                          form_look *look, npdf_imap *seen, uint32_t *drawn) {
  npdf_value page, annots;
  npdf_value_init(&page);
  npdf_value_init(&annots);
  const npdf_value *list = NULL;
  if (npdf_document_get_page(doc, index, &page) && page.kind == NPDF_VALUE_DICT)
    list = npdf_value_dict_get_const(&page, "Annots");
  size_t n = list && npdf_resolve_copy(doc, list, &annots) && annots.kind == NPDF_VALUE_ARRAY
                 ? npdf_value_array_length(&annots) : 0;
  int ok = 1, list_changed = 0;
  for (size_t i = 0; ok && i < n; ++i) {
    npdf_value *annot = npdf_value_array_get(&annots, i);
    int changed = 0;
    if (annot && annot->kind == NPDF_VALUE_DICT) {
      ok = form_draw_widget(wr, doc, annot, 0, all, look, &changed);
      list_changed |= changed;
    } else if (annot && annot->kind == NPDF_VALUE_REFERENCE) {
      const uint32_t num = annot->ref.object_number;
      if (npdf_imap_contains(seen, num)) continue;
      ok = npdf_imap_set(seen, num, 0, 0);
      npdf_resolved_object ro;
      npdf_document_load_object(doc, num, annot->ref.generation, &ro);
      if (ok && ro.success && ro.value.kind == NPDF_VALUE_DICT)
        ok = form_draw_widget(wr, doc, &ro.value, num, all, look, &changed) &&
             (!changed || npdf_writer_replace_value(wr, num, &ro.value));
      npdf_resolved_object_destroy(&ro);
    }
    *drawn += (uint32_t)changed;
  }
  if (ok && list_changed) {
    /* As it is in the file: `page` has what it inherits too. */
    const uint32_t num = npdf_document_object_of_page(doc, index);
    npdf_resolved_object ro;
    npdf_document_load_object(doc, num, 0, &ro);
    ok = num && ro.success && ro.value.kind == NPDF_VALUE_DICT &&
         npdf_value_dict_set(&ro.value, "Annots", &annots) &&
         npdf_writer_replace_value(wr, num, &ro.value);
    npdf_resolved_object_destroy(&ro);
  }
  npdf_value_destroy(&annots);
  npdf_value_destroy(&page);
  return ok;
}

/* Draw the fields on all pages that have no picture, or all if the form asks for that. */
static int form_draw_all(npdf_writer *wr, npdf_document *doc, form_look *look,
                         uint32_t *drawn) {
  const npdf_value *flag = look->acroform.kind == NPDF_VALUE_DICT
                               ? npdf_value_dict_get_const(&look->acroform, "NeedAppearances")
                               : NULL;
  const int all = flag && flag->kind == NPDF_VALUE_BOOL && flag->boolean;
  int ok = 1;
  npdf_imap seen = {0};
  const uint32_t pages = npdf_document_page_count(doc);
  for (uint32_t p = 0; ok && p < pages; ++p)
    ok = form_draw_page(wr, doc, p, all, look, &seen, drawn);
  npdf_imap_destroy(&seen);
  if (ok && all && !look->redraw) ok = form_need_appearances(wr, doc, 0);
  return ok;
}

/* Run an edit on the current state (loaded bytes + pending update), so a second
 * edit of an object starts from its pending version. With `entries`, all fields
 * they name are filled and counted; without them and `name`, all are drawn that need it. */
static int form_edit(npdf_writer *w, const char *_Nullable __null_terminated _Noescape name,
                     const char *_Nullable __null_terminated _Noescape value,
                     const form_values *_Nullable entries, uint32_t *filled) {
  uint8_t *__single _Owned _Nullable bytes = NULL;
  size_t size = 0;
  if (!npdf_writer_current_bytes(w, &bytes, &size) || !bytes) {
    if (bytes) free(_Take(bytes));
    return 0;
  }
  if (!bytes) return 0;
  npdf_document_out opened = {0};
  int ok = npdf_writer_open_revision(w, npdf_bytes_view(bytes, size), size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (doc) {
    form_look look = {0};
    npdf_annot_acroform(doc, &look.acroform);
    if (ok && entries) {
      form_walk walk = {0};
      form_walk_init(&walk, UINT32_MAX);
      form_run(doc, &walk, w, entries, &look, NULL);
      *filled = walk.filled;
      ok = walk.filled > 0;
      form_walk_destroy(&walk);
    } else if (ok && name) {
      ok = value && form_fill(w, doc, name, value, &look);
    } else if (ok) {
      ok = form_draw_all(w, doc, &look, filled);
    }
    if (ok && look.redraw) ok = form_need_appearances(w, doc, 1);
    npdf_value_destroy(&look.acroform);
    npdf_document_close(doc);
  } else {
    ok = 0;
  }
  free(_Take(bytes));
  return ok;
}

int npdf_writer_set_field_value(npdf_writer *w, const char *__null_terminated _Noescape name,
                                const char *__null_terminated _Noescape value) {
  uint32_t filled = 0;
  return w && form_edit(w, name, value, NULL, &filled);
}

int npdf_writer_draw_fields(npdf_writer *w, uint32_t *_Nullable drawn) {
  uint32_t n = 0;
  int ok = w && form_edit(w, NULL, NULL, NULL, &n);
  if (drawn) *drawn = n;
  return ok;
}

/* ------------------------------------------------------------------ */
/* FDF                                                                 */
/* ------------------------------------------------------------------ */

/* Copy the value of object `num` (0 = direct); a text stream is read, and arrays
 * keep their strings and names. */
static int form_plain_object(npdf_document *doc, const npdf_value *r, uint32_t num,
                             uint16_t gen, npdf_value *out) {
  int ok = 0;
  if (r->kind == NPDF_VALUE_STREAM && num) {
    npdf_decoded_stream text = {0};
    if (npdf_document_decode_stream(doc, r, num, gen, &text))
      ok = npdf_value_set_string(out, npdf_bytes_view(text.data, text.size), text.size);
    npdf_decoded_stream_destroy(&text);
  } else if (r->kind == NPDF_VALUE_ARRAY) {
    npdf_value_set_array(out);
    ok = 1;
    for (size_t i = 0; ok && i < npdf_value_array_length(r); i++) {
      const npdf_value *item = npdf_value_array_get_const(r, i);
      npdf_value plain;
      npdf_value_init(&plain);
      if (item && npdf_resolve_copy(doc, item, &plain) &&
          (plain.kind == NPDF_VALUE_STRING || plain.kind == NPDF_VALUE_NAME))
        ok = npdf_value_array_push(out, &plain);
      npdf_value_destroy(&plain);
    }
  } else if (r->kind == NPDF_VALUE_STRING || r->kind == NPDF_VALUE_NAME ||
             r->kind == NPDF_VALUE_NUMBER) {
    ok = npdf_value_copy(out, r);
  }
  return ok;
}

static int form_plain_value(npdf_document *doc, const npdf_value *v, npdf_value *out) {
  if (v->kind != NPDF_VALUE_REFERENCE) return form_plain_object(doc, v, 0, 0, out);
  npdf_resolved_object ro;
  npdf_document_load_object(doc, v->ref.object_number, v->ref.generation, &ro);
  int ok = ro.success && form_plain_object(doc, &ro.value, v->ref.object_number,
                                           v->ref.generation, out);
  npdf_resolved_object_destroy(&ro);
  return ok;
}

/* Close and open <field> elements to get from field w->open to `name`; "" closes all. */
static void xfdf_open(form_walk *w, const char *__null_terminated _Noescape name) {
  const char *__bidi_indexable from = w->open;
  size_t nf = 0;
  while (nf < sizeof(w->open) - 1 && from[nf]) ++nf;
  size_t nt = strlen(name);
  const char *__bidi_indexable to = __null_terminated_to_indexable(name);
  /* `same`: where the first part of the name that differs starts. The last part always gets
   * an element of its own. */
  size_t same = 0;
  for (size_t i = 0; i < nf && i < nt && from[i] == to[i]; ++i) {
    if (to[i] == '.') same = i + 1;
    if (i + 1 == nf && i + 1 < nt && to[i + 1] == '.') same = i + 2;
  }
  if (nf && same <= nf) {
    npdf_buffer_puts(&w->fdf, "</field>");
    for (size_t i = same; i < nf; ++i)
      if (from[i] == '.') npdf_buffer_puts(&w->fdf, "</field>");
    npdf_buffer_puts(&w->fdf, "\n");
  }
  for (size_t i = same; nt && i <= nt; ++i) {
    char part[512];
    size_t k = 0;
    for (; i < nt && to[i] != '.' && k + 1 < sizeof(part); ++i) part[k++] = to[i];
    part[k] = '\0';
    npdf_buffer_puts(&w->fdf, "<field name=\"");
    npdf_buffer_xml(&w->fdf, part, 1);
    npdf_buffer_puts(&w->fdf, "\">");
  }
  snprintf(w->open, sizeof(w->open), "%s", name);
}

static void xfdf_value(npdf_buffer *out, const npdf_value *v) {
  npdf_buffer_puts(out, "<value>");
  if (v->kind == NPDF_VALUE_NAME) {
    const char *_Nullable __null_terminated name = npdf_value_name(v);
    if (name) npdf_buffer_xml(out, name, 1);
  } else if (v->kind == NPDF_VALUE_STRING) {
    size_t n = npdf_value_string_size(v);
    const uint8_t *s = npdf_value_string_data(v);
    char *_Nullable _Owned __null_terminated text = NULL;
    if (s && n) text = npdf_pdf_string(npdf_bytes_view(s, n), n);
    if (text) npdf_buffer_xml(out, text, 1);
    free(text);
  } else if (v->kind == NPDF_VALUE_NUMBER) {
    char number[32];
    snprintf(number, sizeof(number), "%.10g", npdf_value_as_real(v));
    npdf_buffer_puts(out, number);
  }
  npdf_buffer_puts(out, "</value>");
}

static void form_export(npdf_document *doc, const npdf_value *node,
                        const char *__null_terminated _Noescape name,
                        const char *__null_terminated _Noescape type, uint32_t flags,
                        form_walk *w) {
  if (flags & FORM_NO_EXPORT || strcmp(type, "Sig") == 0 ||
      (strcmp(type, "Btn") == 0 && flags & FORM_PUSH_BUTTON))
    return;
  const npdf_value *v = npdf_value_dict_get_const(node, "V");
  if (!v) return;
  npdf_value plain, entry;
  npdf_value_init(&plain);
  npdf_value_init(&entry);
  npdf_value_set_dict(&entry);
  if (!form_plain_value(doc, v, &plain)) {
    /* left out */
  } else if (w->exporting == 2) {
    xfdf_open(w, name);
    if (plain.kind == NPDF_VALUE_ARRAY) {
      for (size_t i = 0; i < npdf_value_array_length(&plain); ++i) {
        const npdf_value *item = npdf_value_array_get_const(&plain, i);
        if (item) xfdf_value(&w->fdf, item);
      }
    } else {
      xfdf_value(&w->fdf, &plain);
    }
  } else if (npdf_dict_set_text(&entry, "T", name) && npdf_value_dict_set(&entry, "V", &plain)) {
    ser_value(&entry, &w->fdf, 0, NULL);
    npdf_buffer_puts(&w->fdf, "\n");
  }
  npdf_value_destroy(&entry);
  npdf_value_destroy(&plain);
}

char *_Nullable _Owned __null_terminated npdf_document_export_fdf(
    npdf_document *doc, const char *_Nullable __null_terminated _Noescape pdf_name) {
  if (!doc) return NULL;
  form_walk w = {0};
  form_walk_init(&w, UINT32_MAX);
  w.exporting = 1;
  npdf_buffer_puts(&w.fdf, "%FDF-1.2\n%\xe2\xe3\xcf\xd3\n1 0 obj\n<</FDF ");
  npdf_value head;
  npdf_value_init(&head);
  npdf_value_set_dict(&head);
  if (pdf_name && npdf_dict_set_text(&head, "F", pdf_name)) {
    const npdf_value *f = npdf_value_dict_get_const(&head, "F");
    npdf_buffer_puts(&w.fdf, "<</F ");
    if (f) ser_value(f, &w.fdf, 0, NULL);
  } else {
    npdf_buffer_puts(&w.fdf, "<<");
  }
  npdf_value_destroy(&head);
  npdf_buffer_puts(&w.fdf, " /Fields [\n");
  form_run(doc, &w, NULL, NULL, NULL, NULL);
  npdf_buffer_puts(&w.fdf, "]>>>>\nendobj\ntrailer\n<</Root 1 0 R>>\n%%EOF\n");
  return npdf_buffer_take(&w.fdf);
}

#define XFDF_NS "http://ns.adobe.com/xfdf/"

char *_Nullable _Owned __null_terminated npdf_document_export_xfdf(
    npdf_document *doc, const char *_Nullable __null_terminated _Noescape pdf_name) {
  if (!doc) return NULL;
  form_walk w = {0};
  form_walk_init(&w, UINT32_MAX);
  w.exporting = 2;
  npdf_buffer_puts(&w.fdf, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<xfdf xmlns=\"" XFDF_NS
                           "\" xml:space=\"preserve\">\n");
  if (pdf_name) {
    npdf_buffer_puts(&w.fdf, "<f href=\"");
    npdf_buffer_xml(&w.fdf, pdf_name, 1);
    npdf_buffer_puts(&w.fdf, "\"/>\n");
  }
  npdf_buffer_puts(&w.fdf, "<fields>\n");
  form_run(doc, &w, NULL, NULL, NULL, NULL);
  xfdf_open(&w, "");
  npdf_buffer_puts(&w.fdf, "</fields>\n</xfdf>\n");
  return npdf_buffer_take(&w.fdf);
}

/* An FDF file being read. It has no cross-reference table that could be relied
 * on, so `objects` maps object numbers to where "N G obj" ends. */
typedef struct {
  npdf_imap objects;
  uint32_t nodes; /* field dictionaries seen */
  size_t budget;  /* bytes that may still be parsed, to stop on reference loops */
  int failed;     /* a limit was reached */
} fdf_reader;

#define FDF_MAX_FIELDS 100000u

static int fdf_space(uint8_t c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == 0;
}

/* Step back over spaces and one integer that ends before `*pos`. */
static int fdf_int_before(const uint8_t *__counted_by(size) d, size_t size, size_t *pos,
                          uint64_t *out) {
  size_t p = *pos;
  if (p > size) return 0;
  while (p > 0 && fdf_space(d[p - 1])) --p;
  if (p == *pos) return 0;
  uint64_t value = 0, unit = 1;
  size_t digits = 0;
  for (; p > 0 && d[p - 1] >= '0' && d[p - 1] <= '9' && digits < 10; --p, ++digits) {
    value += unit * (uint64_t)(d[p - 1] - '0');
    unit *= 10;
  }
  *pos = p;
  *out = value;
  return digits > 0;
}

static int fdf_word(const uint8_t *__counted_by(size) d, size_t size, size_t at,
                    const char *__null_terminated _Noescape word) {
  const char *__bidi_indexable w = __null_terminated_to_indexable(word);
  size_t n = strlen(word);
  if (at > size || size - at < n) return 0;
  for (size_t i = 0; i < n; ++i)
    if (d[at + i] != (uint8_t)w[i]) return 0;
  return 1;
}

static int fdf_parse(const uint8_t *__counted_by(size) d, size_t size, fdf_reader *r,
                     size_t at, npdf_value *out) {
  if (at >= size || r->failed) return 0;
  npdf_parser p;
  npdf_parser_init(&p, d + at, size - at);
  int ok = npdf_parse_object(&p, out);
  if (p.pos >= r->budget) {
    r->failed = 1;
    return 0;
  }
  r->budget -= p.pos;
  return ok;
}

/* Copy a value, following references. */
static int fdf_resolve(const uint8_t *__counted_by(size) d, size_t size, fdf_reader *r,
                       const npdf_value *v, npdf_value *out) {
  if (!npdf_value_copy(out, v)) return 0;
  for (int hops = 0; out->kind == NPDF_VALUE_REFERENCE; ++hops) {
    size_t at = 0;
    int found = 0;
    const npdf_imap_entry *e = npdf_imap_get(&r->objects, out->ref.object_number);
    if (e) {
      found = 1;
      at = (size_t)e->v0;
    }
    npdf_value_destroy(out);
    npdf_value_init(out);
    if (!found || hops >= 8 || !fdf_parse(d, size, r, at, out)) return 0;
  }
  return 1;
}

/* Collect the values of a /Fields or /Kids array under their full names. */
static void fdf_collect(const uint8_t *__counted_by(size) d, size_t size, fdf_reader *r,
                        const npdf_value *list, const char *__null_terminated _Noescape parent,
                        int depth, form_values *entries) {
  npdf_value items;
  npdf_value_init(&items);
  if (depth <= NPDF_FORM_MAX_DEPTH && fdf_resolve(d, size, r, list, &items) &&
      items.kind == NPDF_VALUE_ARRAY) {
    for (size_t i = 0; i < npdf_value_array_length(&items); ++i) {
      if (++r->nodes > FDF_MAX_FIELDS) r->failed = 1;
      if (r->failed) break;
      const npdf_value *item = npdf_value_array_get_const(&items, i);
      npdf_value field, text, value;
      npdf_value_init(&field);
      npdf_value_init(&text);
      npdf_value_init(&value);
      if (item && fdf_resolve(d, size, r, item, &field) && field.kind == NPDF_VALUE_DICT) {
        char partial[256], name[512];
        const npdf_value *t = npdf_value_dict_get_const(&field, "T");
        if (!t || !fdf_resolve(d, size, r, t, &text)) npdf_value_set_null(&text);
        form_text(&text, partial, sizeof(partial));
        if (partial[0] && parent[0])
          snprintf(name, sizeof(name), "%s.%s", parent, partial);
        else if (partial[0])
          snprintf(name, sizeof(name), "%s", partial);
        else
          snprintf(name, sizeof(name), "%s", parent);
        const npdf_value *v = npdf_value_dict_get_const(&field, "V");
        if (v && name[0] && fdf_resolve(d, size, r, v, &value) &&
            value.kind != NPDF_VALUE_NULL && !form_values_set(entries, name, &value))
          r->failed = 1;
        const npdf_value *kids = npdf_value_dict_get_const(&field, "Kids");
        if (kids) fdf_collect(d, size, r, kids, name, depth + 1, entries);
      }
      npdf_value_destroy(&value);
      npdf_value_destroy(&text);
      npdf_value_destroy(&field);
    }
  }
  npdf_value_destroy(&items);
}

/* Read the file into `entries`; returns 0 if it is not FDF, or if its objects
 * refer to each other without end. */
static int fdf_read(const uint8_t *__counted_by(size) d, size_t size, form_values *entries) {
  fdf_reader r = {0};
  /* Each object is needed about once. */
  r.budget = size > SIZE_MAX / 8 ? size : size * 4 + 65536;
  npdf_value root, trailer;
  npdf_value_init(&root);
  npdf_value_init(&trailer);
  size_t trailer_at = 0;
  for (size_t i = 0; i < size; ++i) {
    uint64_t gen, num;
    size_t p = i;
    if (d[i] == 'o' && fdf_word(d, size, i, "obj") && fdf_int_before(d, size, &p, &gen) &&
        fdf_int_before(d, size, &p, &num))
      npdf_imap_set(&r.objects, num, i + 3, 0);
    else if (d[i] == 't' && fdf_word(d, size, i, "trailer"))
      trailer_at = i + 7;
  }
  int ok = 0;
  const npdf_value *ref = NULL;
  if (trailer_at && fdf_parse(d, size, &r, trailer_at, &trailer) &&
      trailer.kind == NPDF_VALUE_DICT)
    ref = npdf_value_dict_get_const(&trailer, "Root");
  if (ref) {
    ok = fdf_resolve(d, size, &r, ref, &root);
  } else {
    npdf_value first;
    npdf_value_init(&first);
    npdf_value_set_reference(&first, 1, 0);
    ok = fdf_resolve(d, size, &r, &first, &root);
    npdf_value_destroy(&first);
  }
  npdf_value fdf;
  npdf_value_init(&fdf);
  const npdf_value *f =
      ok && root.kind == NPDF_VALUE_DICT ? npdf_value_dict_get_const(&root, "FDF") : NULL;
  ok = f && fdf_resolve(d, size, &r, f, &fdf) && fdf.kind == NPDF_VALUE_DICT;
  const npdf_value *fields = ok ? npdf_value_dict_get_const(&fdf, "Fields") : NULL;
  if (fields) fdf_collect(d, size, &r, fields, "", 0, entries);
  if (r.failed) ok = 0;
  npdf_value_destroy(&fdf);
  npdf_value_destroy(&trailer);
  npdf_value_destroy(&root);
  npdf_imap_destroy(&r.objects);
  return ok;
}

/* Collect the values of the <field> elements in `parent` under their full names. */
typedef struct {
  npdf_value list;
  uint32_t parent;
  int depth;
  int finish;
  char name[512];
} xfdf_task;

__unsafe static int xfdf_push(npdf_worklist *stack, uint32_t parent, int depth,
                              const char *__null_terminated _Noescape name, int finish,
                              npdf_value *list) {
  xfdf_task *t = (xfdf_task *)calloc(1, sizeof(*t));
  if (!t) return 0;
  npdf_value_init(&t->list);
  if (list) npdf_value_move(&t->list, list);
  t->parent = parent;
  t->depth = depth;
  t->finish = finish;
  if (name) {
    const char *__bidi_indexable src = __null_terminated_to_indexable(name);
    size_t n = strlen(name);
    if (n >= sizeof(t->name)) n = sizeof(t->name) - 1;
    char *__bidi_indexable dst = npdf_mut_chars_view(t->name, sizeof(t->name));
    for (size_t i = 0; i < n; ++i) dst[i] = src[i];
    dst[n] = 0;
  }
  if (!npdf_worklist_push(stack, (uintptr_t)t)) {
    npdf_value_destroy(&t->list);
    free(t);
    return 0;
  }
  return 1;
}

/* Collect the values of the <field> elements in `parent` under their full names. */
__unsafe static int xfdf_collect(const npdf_xml *xml, uint32_t parent,
                        const char *__null_terminated _Noescape above, int depth,
                        form_values *entries) {
  if (depth > NPDF_FORM_MAX_DEPTH) return 1;
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 16);
  if (!xfdf_push(&stack, parent, depth, above, 0, NULL)) {
    npdf_worklist_destroy(&stack);
    return 0;
  }
  int ok = 1;
  while (stack.count && ok) {
    xfdf_task *t = __unsafe_forge_single(xfdf_task *, (void *)npdf_worklist_pop(&stack));
    uint32_t cur = t->parent;
    int dep = t->depth;
    int finish = t->finish;
    char name[512];
    snprintf(name, sizeof(name), "%s", t->name);
    npdf_value holder;
    npdf_value_init(&holder);
    npdf_value list;
    npdf_value_init(&list);
    if (finish) {
      npdf_value_move(&list, &t->list);
      size_t n = npdf_value_array_length(&list);
      if (n == 1) {
        npdf_value one;
        npdf_value_init(&one);
        const npdf_value *v = npdf_value_array_get_const(&list, 0);
        ok = v && npdf_value_copy(&one, v) && form_values_set(entries, name, &one);
        npdf_value_destroy(&one);
      } else if (n) {
        ok = form_values_set(entries, name, &list);
      }
      npdf_value_destroy(&list);
      free(t);
      continue;
    }
    npdf_value_set_dict(&holder);
    npdf_value_set_array(&list);
    uint32_t first_child = npdf_xml_at(xml, cur).child;
    /* Collect <value> children in document order. */
    for (uint32_t i = first_child; ok && i != NPDF_XML_NONE;
         i = npdf_xml_at(xml, i).next) {
      if (npdf_xml_is(xml, i, XFDF_NS, "value") && name[0]) {
        const char *__null_terminated text = npdf_xml_text(xml, npdf_xml_at(xml, i).text);
        const npdf_value *v = NULL;
        ok = npdf_dict_set_text(&holder, "V", text);
        if (ok) v = npdf_value_dict_get_const(&holder, "V");
        npdf_value copy;
        npdf_value_init(&copy);
        ok = v && npdf_value_copy(&copy, v) && npdf_value_array_push(&list, &copy);
        npdf_value_destroy(&copy);
      }
    }
    if (ok) {
      if (!xfdf_push(&stack, cur, dep, name, 1, &list)) ok = 0;
    }
    /* Build child task list in reverse so they run first in document order. */
    if (ok) {
      uint32_t *ids = NULL;
      size_t n = 0, cap = 0;
      for (uint32_t i = first_child; i != NPDF_XML_NONE && dep < NPDF_FORM_MAX_DEPTH;
           i = npdf_xml_at(xml, i).next) {
        if (!npdf_xml_is(xml, i, XFDF_NS, "field")) continue;
        if (n == cap) {
          size_t nc = cap ? cap * 2 : 16;
          uint32_t *grown = (uint32_t *)realloc(ids, nc * sizeof(*ids));
          if (!grown) {
            free(ids);
            ids = NULL;
            n = 0;
            break;
          }
          ids = grown;
          cap = nc;
        }
        ids[n++] = i;
      }
      for (size_t k = n; k > 0 && ok; --k) {
        uint32_t i = ids[k - 1];
        uint32_t a = npdf_xml_find(xml, i, "", "name");
        const char *__null_terminated part =
            npdf_xml_text(xml, a == NPDF_XML_NONE ? 0 : npdf_xml_at(xml, a).text);
        char child_name[512];
        if (name[0] && part[0])
          snprintf(child_name, sizeof(child_name), "%s.%s", name, part);
        else if (part[0])
          snprintf(child_name, sizeof(child_name), "%s", part);
        else
          snprintf(child_name, sizeof(child_name), "%s", name);
        if (!xfdf_push(&stack, i, dep + 1, child_name, 0, NULL)) ok = 0;
      }
      free(ids);
    }
    npdf_value_destroy(&holder);
    npdf_value_destroy(&list);
    free(t);
  }
  while (stack.count) {
    xfdf_task *t = __unsafe_forge_single(xfdf_task *, (void *)npdf_worklist_pop(&stack));
    npdf_value_destroy(&t->list);
    free(t);
  }
  npdf_worklist_destroy(&stack);
  return ok;
}

static int xfdf_read(const uint8_t *__counted_by(size) d, size_t size, form_values *entries) {
  npdf_xml xml = {0};
  int ok = npdf_xml_parse(d, size, &xml) && npdf_xml_is(&xml, 0, XFDF_NS, "xfdf");
  uint32_t fields = ok ? npdf_xml_find(&xml, 0, XFDF_NS, "fields") : NPDF_XML_NONE;
  if (fields != NPDF_XML_NONE) ok = xfdf_collect(&xml, fields, "", 0, entries);
  npdf_xml_destroy(&xml);
  return ok;
}

int npdf_writer_import_fdf(npdf_writer *w, const uint8_t *__counted_by(size) fdf,
                           size_t size, uint32_t *_Nullable filled,
                           uint32_t *_Nullable skipped) {
  if (filled) *filled = 0;
  if (skipped) *skipped = 0;
  if (!w || !fdf || size == 0) return 0;
  form_values entries = {0};
  npdf_value_init(&entries.list);
  npdf_value_set_array(&entries.list);
  uint32_t done = 0;
  /* FDF starts with "%FDF"; XFDF is XML. */
  size_t at = 0;
  while (at < size && at < 64 && fdf[at] != '<' && fdf[at] != '%') ++at;
  int ok = at < size && fdf[at] == '<' ? xfdf_read(fdf, size, &entries)
                                       : fdf_read(fdf, size, &entries);
  uint32_t names = ok ? (uint32_t)npdf_imap_count(&entries.index) : 0;
  if (ok && names) ok = form_edit(w, NULL, NULL, &entries, &done);
  npdf_value_destroy(&entries.list);
  npdf_imap_destroy(&entries.index);
  if (filled) *filled = done;
  if (skipped) *skipped = names > done ? names - done : 0;
  return ok;
}
