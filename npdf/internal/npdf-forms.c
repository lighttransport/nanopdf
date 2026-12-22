/* SPDX-License-Identifier: Apache-2.0
 * npdf-forms.c — AcroForm read and fill (see npdf-forms.h).
 */
#include "npdf-forms.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-imap.h"
#include "npdf-object.h"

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
  const char *__bidi_indexable p = __unsafe_null_terminated_to_indexable(s);
  for (; *p; p++) {
    unsigned char c = (unsigned char)*p;
    if (c < 0x21 || c > 0x7E || ser_is_delim(c)) {
      char esc[3] = {'#', hex[c >> 4], hex[c & 15]};
      npdf_buffer_append(b, esc, 3);
    } else {
      npdf_buffer_append(b, p, 1);
    }
  }
}

__unsafe static void ser_string(npdf_buffer *b, const npdf_value *v) {
  static const char hex[] = "0123456789ABCDEF";
  size_t n = npdf_value_string_size(v);
  npdf_buffer_puts(b, "<");
  if (n) {
    const uint8_t *__bidi_indexable d = NPDF_VIEW(const uint8_t *, npdf_value_string_data(v), n);
    for (size_t i = 0; i < n; i++) {
      char h[2] = {hex[d[i] >> 4], hex[d[i] & 15]};
      npdf_buffer_append(b, h, 2);
    }
  }
  npdf_buffer_puts(b, ">");
}

static int ser_value(const npdf_value *v, npdf_buffer *b, int depth) {
  if (depth > NPDF_SERIALIZE_MAX_DEPTH) return 0;
  switch (v->kind) {
    case NPDF_VALUE_NULL:
      npdf_buffer_puts(b, "null");
      return 1;
    case NPDF_VALUE_BOOL:
      npdf_buffer_puts(b, v->boolean ? "true" : "false");
      return 1;
    case NPDF_VALUE_NUMBER: {
      char num[64];
      if (v->is_integer) {
        snprintf(num, sizeof(num), "%lld", (long long)v->integer);
      } else {
        /* Fixed notation (PDF has no exponents), trailing zeros trimmed. */
        double d = v->real;
        if (!(d == d) || d > 1e15 || d < -1e15) d = 0;
        snprintf(num, sizeof(num), "%.6f", d);
        size_t len = strlen(num);
        while (len > 1 && num[len - 1] == '0') num[--len] = '\0';
        if (len > 1 && num[len - 1] == '.') num[--len] = '\0';
      }
      npdf_buffer_puts(b, num);
      return 1;
    }
    case NPDF_VALUE_STRING:
      ser_string(b, v);
      return 1;
    case NPDF_VALUE_NAME: {
      const char *_Nullable __null_terminated n = npdf_value_name(v);
      if (n)
        ser_name(b, n);
      else
        npdf_buffer_puts(b, "/");
      return 1;
    }
    case NPDF_VALUE_ARRAY: {
      npdf_buffer_puts(b, "[");
      size_t n = npdf_value_array_length(v);
      for (size_t i = 0; i < n; i++) {
        const npdf_value *item = npdf_value_array_get_const(v, i);
        if (!item) return 0;
        if (i) npdf_buffer_puts(b, " ");
        if (!ser_value(item, b, depth + 1)) return 0;
      }
      npdf_buffer_puts(b, "]");
      return 1;
    }
    case NPDF_VALUE_DICT: {
      npdf_buffer_puts(b, "<<");
      size_t n = npdf_value_dict_length(v);
      const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(v);
      for (size_t i = 0; i < n && e; i++) {
        const char *_Nullable __null_terminated key = NULL;
        __unsafe { key = e[i].key; }
        if (!key) continue;
        if (i) npdf_buffer_puts(b, " ");
        ser_name(b, key);
        npdf_buffer_puts(b, " ");
        if (!ser_value(&e[i].value, b, depth + 1)) return 0;
      }
      npdf_buffer_puts(b, ">>");
      return 1;
    }
    case NPDF_VALUE_REFERENCE: {
      char ref[48];
      snprintf(ref, sizeof(ref), "%u %u R", v->ref.object_number, (unsigned)v->ref.generation);
      npdf_buffer_puts(b, ref);
      return 1;
    }
    default:
      return 0; /* streams and unknown kinds */
  }
}

int npdf_value_serialize(const npdf_value *v, npdf_buffer *out) {
  if (!v || !out) return 0;
  return ser_value(v, out, 0) && !out->failed;
}

/* ------------------------------------------------------------------ */
/* field walk                                                          */
/* ------------------------------------------------------------------ */

/* Copy a PDF text string as UTF-8 into a fixed buffer. */
__unsafe static void form_text(const npdf_value *_Nullable v, char *__counted_by(cap) out,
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
  const uint8_t *__bidi_indexable bytes = NPDF_VIEW(const uint8_t *, npdf_value_string_data(v), n);
  char *_Nullable _Owned __null_terminated s = npdf_pdf_string(bytes, n);
  if (!s) return;
  snprintf(out, cap, "%s", s);
  free(s);
}

typedef struct {
  /* query: index (UINT32_MAX = count only) or name (NULL = by index) */
  uint32_t target;
  const char *_Nullable _Unchecked __null_terminated want_name;
  uint32_t counter;
  int found;
  npdf_form_field_info info;
} form_walk;

static int form_has_child_fields(const npdf_value *kids_resolved_any) {
  return kids_resolved_any != NULL;
}

/* Visit field dictionary `node` (object `num`, 0 when direct). */
static void form_visit(npdf_document *doc, const npdf_value *node, uint32_t num,
                       const char *__null_terminated _Noescape parent,
                       const char *__null_terminated _Noescape ft,
                       uint32_t ff, int depth, npdf_imap *visited, form_walk *w) {
  if (!node || node->kind != NPDF_VALUE_DICT || depth > NPDF_FORM_MAX_DEPTH || w->found) return;
  char name[512];
  char partial[256];
  form_text(npdf_value_dict_get_const(node, "T"), partial, sizeof(partial));
  if (partial[0] && parent[0])
    snprintf(name, sizeof(name), "%s.%s", parent, partial);
  else if (partial[0])
    snprintf(name, sizeof(name), "%s", partial);
  else
    snprintf(name, sizeof(name), "%s", parent);

  char my_ft[8];
  snprintf(my_ft, sizeof(my_ft), "%s", ft);
  const npdf_value *ftv = npdf_value_dict_get_const(node, "FT");
  if (ftv && ftv->kind == NPDF_VALUE_NAME) {
    const char *_Nullable __null_terminated f = npdf_value_name(ftv);
    if (f) snprintf(my_ft, sizeof(my_ft), "%s", f);
  }
  uint32_t my_ff = ff;
  const npdf_value *ffv = npdf_value_dict_get_const(node, "Ff");
  if (ffv && ffv->kind == NPDF_VALUE_NUMBER) my_ff = (uint32_t)npdf_value_as_integer(ffv);

  /* Children that are fields (carry /T); kids without /T are widgets. */
  const npdf_value *kids = npdf_value_dict_get_const(node, "Kids");
  int has_field_kids = 0;
  if (kids && kids->kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(kids);
    for (size_t i = 0; i < n && !w->found; i++) {
      const npdf_value *kid = npdf_value_array_get_const(kids, i);
      if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
      npdf_resolved_object ro;
      npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, &ro);
      if (ro.success && ro.value.kind == NPDF_VALUE_DICT &&
          npdf_value_dict_get_const(&ro.value, "T")) {
        has_field_kids = 1;
        uint64_t key = (uint64_t)kid->ref.object_number;
        if (!npdf_imap_contains(visited, key)) {
          npdf_imap_set(visited, key, 0, 0);
          form_visit(doc, &ro.value, kid->ref.object_number, name, my_ft, my_ff, depth + 1,
                     visited, w);
        }
      }
      npdf_resolved_object_destroy(&ro);
    }
  }
  if (has_field_kids || w->found || !name[0]) return;
  (void)form_has_child_fields;

  int match = 0;
  if (w->target == UINT32_MAX - 1) {
    const char *_Nullable __null_terminated want = NULL;
    __unsafe { want = w->want_name; }
    match = want && strcmp(want, name) == 0;
  } else {
    match = w->counter == w->target;
  }
  if (match) {
    __unsafe {
      snprintf(w->info.name, sizeof(w->info.name), "%s", name);
      snprintf(w->info.type, sizeof(w->info.type), "%s", my_ft);
      form_text(npdf_value_dict_get_const(node, "V"), w->info.value, sizeof(w->info.value));
    }
    w->info.object_number = num;
    w->info.flags = my_ff;
    w->found = 1;
    return;
  }
  if (w->counter < UINT32_MAX - 2) w->counter++;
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

static void form_run(npdf_document *doc, form_walk *w) {
  npdf_value acro;
  npdf_value_init(&acro);
  uint32_t acro_num = 0;
  if (form_acroform(doc, &acro, &acro_num)) {
    npdf_value fields;
    npdf_value_init(&fields);
    const npdf_value *f = npdf_value_dict_get_const(&acro, "Fields");
    if (f && npdf_resolve_copy(doc, f, &fields) && fields.kind == NPDF_VALUE_ARRAY) {
      npdf_imap visited;
      npdf_imap_init(&visited);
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
          form_visit(doc, &ro.value, ref->ref.object_number, "", "", 0, 0, &visited, w);
        npdf_resolved_object_destroy(&ro);
      }
      npdf_imap_destroy(&visited);
    }
    npdf_value_destroy(&fields);
  }
  npdf_value_destroy(&acro);
}

static void form_walk_init(form_walk *w, uint32_t target) {
  w->target = target;
  w->want_name = NULL;
  w->counter = 0;
  w->found = 0;
  w->info.name[0] = '\0';
  w->info.type[0] = '\0';
  w->info.value[0] = '\0';
  w->info.object_number = 0;
  w->info.flags = 0;
}

uint32_t npdf_document_form_field_count(npdf_document *doc) {
  if (!doc) return 0;
  form_walk w = {0};
  form_walk_init(&w, UINT32_MAX);
  form_run(doc, &w);
  return w.counter;
}

int npdf_document_get_form_field(npdf_document *doc, uint32_t index,
                                 npdf_form_field_info *out) {
  if (!doc || !out || index >= UINT32_MAX - 2) return 0;
  form_walk w = {0};
  form_walk_init(&w, index);
  form_run(doc, &w);
  if (!w.found) return 0;
  *out = w.info;
  return 1;
}

/* ------------------------------------------------------------------ */
/* fill                                                                */
/* ------------------------------------------------------------------ */

__unsafe int npdf_writer_replace_value(npdf_writer *wr, uint32_t num, const npdf_value *v) {
  npdf_buffer b = {0};
  int ok = npdf_value_serialize(v, &b) && b.data;
  if (ok)
    ok = npdf_writer_replace_object(wr, num, 0, NPDF_VIEW(const uint8_t *, b.data, b.size),
                                    b.size);
  free(b.data);
  return ok;
}

__unsafe uint32_t npdf_writer_add_value(npdf_writer *wr, const npdf_value *v) {
  npdf_buffer b = {0};
  uint32_t num = 0;
  if (npdf_value_serialize(v, &b) && b.data)
    num = npdf_writer_add_object(wr, NPDF_VIEW(const uint8_t *, b.data, b.size), b.size);
  free(b.data);
  return num;
}

__unsafe int npdf_dict_set_text(npdf_value *dict, const char *__null_terminated key,
                                  const char *__null_terminated utf8) {
  size_t len = strlen(utf8);
  const uint8_t *__bidi_indexable p = NPDF_VIEW(const uint8_t *, utf8, len ? len : 1);
  int ascii = 1;
  for (size_t i = 0; i < len; i++)
    if (p[i] >= 0x80) ascii = 0;
  npdf_value s;
  npdf_value_init(&s);
  if (ascii) {
    if (!npdf_value_set_string(&s, p, len)) return 0;
  } else {
    /* UTF-8 -> UTF-16BE with BOM (surrogate pairs for > U+FFFF). */
    uint8_t *u = (uint8_t *)malloc(2 + len * 4);
    if (!u) return 0;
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
    int ok = npdf_value_set_string(&s, u, o);
    free(u);
    if (!ok) return 0;
  }
  int ok = npdf_value_dict_set(dict, key, &s);
  npdf_value_destroy(&s);
  return ok;
}

static int form_set_name(npdf_value *dict, const char *__null_terminated key,
                         const char *__null_terminated name) {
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

/* /AS for a widget: `state` if its /AP /N has that appearance, else /Off. */
static int form_widget_state(npdf_document *doc, npdf_value *widget,
                             const char *__null_terminated state) {
  const char *__null_terminated as = "Off";
  const npdf_value *ap = npdf_value_dict_get_const(widget, "AP");
  npdf_value apv, nv;
  npdf_value_init(&apv);
  npdf_value_init(&nv);
  if (ap && npdf_resolve_copy(doc, ap, &apv) && apv.kind == NPDF_VALUE_DICT) {
    const npdf_value *n = npdf_value_dict_get_const(&apv, "N");
    if (n && npdf_resolve_copy(doc, n, &nv) && nv.kind == NPDF_VALUE_DICT &&
        npdf_value_dict_get_const(&nv, state))
      as = state;
  }
  npdf_value_destroy(&nv);
  npdf_value_destroy(&apv);
  return form_set_name(widget, "AS", as);
}

/* Set /NeedAppearances true on the AcroForm (its own object, or the catalog
 * when the AcroForm dictionary is direct). */
static int form_need_appearances(npdf_writer *wr, npdf_document *doc) {
  npdf_value t;
  npdf_value_init(&t);
  npdf_value_set_bool(&t, 1);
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

static int form_fill(npdf_writer *wr, npdf_document *doc, const char *__null_terminated name,
                     const char *__null_terminated value) {
  form_walk w = {0};
  form_walk_init(&w, UINT32_MAX - 1);
  w.want_name = name;
  form_run(doc, &w);
  if (!w.found || w.info.object_number == 0) return 0;

  npdf_resolved_object ro;
  npdf_document_load_object(doc, w.info.object_number, 0, &ro);
  int ok = ro.success && ro.value.kind == NPDF_VALUE_DICT;
  int is_btn = strcmp(w.info.type, "Btn") == 0;
  if (ok && strcmp(w.info.type, "Sig") == 0) ok = 0;
  if (ok && is_btn) {
    ok = value[0] != '\0' && form_set_name(&ro.value, "V", value);
    /* Merged field/widget, or separate widget kids. */
    if (ok && npdf_value_dict_get_const(&ro.value, "AP"))
      ok = form_widget_state(doc, &ro.value, value);
    const npdf_value *kids = npdf_value_dict_get_const(&ro.value, "Kids");
    if (ok && kids && kids->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(kids);
      for (size_t i = 0; i < n && ok; i++) {
        const npdf_value *kid = npdf_value_array_get_const(kids, i);
        if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
        npdf_resolved_object ko;
        npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, &ko);
        if (ko.success && ko.value.kind == NPDF_VALUE_DICT) {
          ok = form_widget_state(doc, &ko.value, value);
          if (ok) ok = npdf_writer_replace_value(wr, kid->ref.object_number, &ko.value);
        }
        npdf_resolved_object_destroy(&ko);
      }
    }
  } else if (ok) {
    ok = npdf_dict_set_text(&ro.value, "V", value);
  }
  if (ok) ok = npdf_writer_replace_value(wr, w.info.object_number, &ro.value);
  npdf_resolved_object_destroy(&ro);
  if (ok) ok = form_need_appearances(wr, doc);
  return ok;
}

int npdf_writer_set_field_value(npdf_writer *w, const char *__null_terminated _Noescape name,
                                const char *__null_terminated _Noescape value) {
  if (!w) return 0;
  /* Read the current state (loaded bytes + pending update), so a second edit
   * of an object starts from its pending version. */
  uint8_t *__single _Owned _Nullable bytes = NULL;
  size_t size = 0;
  if (!npdf_writer_current_bytes(w, &bytes, &size) || !bytes) {
    if (bytes) free(_Take(bytes));
    return 0;
  }
  if (!bytes) return 0;
  npdf_document_out opened = {0};
  int ok = npdf_document_open(npdf_bytes_view(bytes, size), size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (doc) {
    if (ok) ok = form_fill(w, doc, name, value);
    npdf_document_close(doc);
  } else {
    ok = 0;
  }
  free(_Take(bytes));
  return ok;
}
