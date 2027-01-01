/* SPDX-License-Identifier: Apache-2.0
 * npdf-attachments.c — embedded files of the /Names /EmbeddedFiles name tree
 * (ISO 32000-1 7.11.4). C11 port of src/pdf-attachments.cc.
 *
 * The tree is walked on demand for each query (documents carry few
 * attachments); Kids are followed once each (cycle and DAG-amplification
 * guard) to depth 64, like the named-destination tree.
 */
#include "npdf-attachments.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-imap.h"
#include "npdf-object.h"
#include "npdf-worklist.h"
#include "npdf-text-util.h"

#define NPDF_ATTACH_MAX_DEPTH 64


/* Walk state: count entries, or stop at entry `target` and copy it out. */
typedef struct {
  uint32_t target; /* UINT32_MAX: count only */
  uint32_t counter;
  int found;
  npdf_value key;      /* copy of the name-tree key (string) */
  npdf_value filespec; /* copy of the value (dict or reference) */
} npdf_attach_walk;

__unsafe static void npdf_attach_visit(npdf_document *doc, const npdf_value *node, int depth,
                              npdf_imap *visited, npdf_attach_walk *w,
                              const char *_Nullable __null_terminated _Noescape name) {
  (void)depth;
  if (!node || node->kind != NPDF_VALUE_DICT || w->found) return;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  npdf_worklist_init(&cleanup, (size_t)1 << 20);
  if (!npdf_worklist_push(&stack, (uintptr_t)node)) goto done;
  while (stack.count && !w->found) {
    const npdf_value *cur =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&stack));
    if (!cur || cur->kind != NPDF_VALUE_DICT) continue;
    const npdf_value *kids = npdf_value_dict_get_const(cur, "Kids");
    if (kids && kids->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(kids);
      for (size_t i = n; i > 0 && !w->found; --i) {
        const npdf_value *kid = npdf_value_array_get_const(kids, i - 1);
        if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
        if (npdf_imap_contains(visited, (uint64_t)kid->ref.object_number)) continue;
        if (!npdf_imap_set(visited, (uint64_t)kid->ref.object_number, 0, 0)) break;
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
            !npdf_worklist_push(&stack, (uintptr_t)&ro->value)) {
          npdf_resolved_object_destroy(ro);
          free(ro);
        }
      }
      continue;
    }
    const npdf_value *names = npdf_value_dict_get_const(cur, "Names");
    if (!names || names->kind != NPDF_VALUE_ARRAY) continue;
    size_t n = npdf_value_array_length(names);
    for (size_t i = 0; i + 1 < n && !w->found; i += 2) {
      const npdf_value *key = npdf_value_array_get_const(names, i);
      const npdf_value *val = npdf_value_array_get_const(names, i + 1);
      if (!key || key->kind != NPDF_VALUE_STRING || !val) continue;
      if (name) {
        size_t len = npdf_value_string_size(key);
        char *_Owned _Nullable __null_terminated text =
            npdf_pdf_string(npdf_bytes_view(npdf_value_string_data(key), len), len);
        int match = text && strcmp(name, text) == 0;
        free(text);
        if (match) {
          w->found = 1;
          break;
        }
      } else if (w->counter == w->target) {
        npdf_value_copy(&w->key, key);
        npdf_value_copy(&w->filespec, val);
        w->found = 1;
        break;
      }
      if (w->counter == UINT32_MAX - 1) break;
      w->counter++;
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

/* Walk the tree; with target < count, w->filespec holds that entry. */
static void npdf_attach_run(npdf_document *doc, npdf_attach_walk *w,
                            const char *_Nullable __null_terminated _Noescape name) {
  uint32_t root_num = npdf_document_root_object(doc);
  if (root_num == 0) return;
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  if (root.success && root.value.kind == NPDF_VALUE_DICT) {
    npdf_value names_v, tree_v;
    npdf_value_init(&names_v);
    npdf_value_init(&tree_v);
    const npdf_value *names = npdf_value_dict_get_const(&root.value, "Names");
    if (names && npdf_resolve_copy(doc, names, &names_v) && names_v.kind == NPDF_VALUE_DICT) {
      const npdf_value *tree = npdf_value_dict_get_const(&names_v, "EmbeddedFiles");
      npdf_imap visited = {0};
      if (tree && tree->kind == NPDF_VALUE_REFERENCE)
        npdf_imap_set(&visited, (uint64_t)tree->ref.object_number, 0, 0);
      if (tree && npdf_resolve_copy(doc, tree, &tree_v))
        npdf_attach_visit(doc, &tree_v, 0, &visited, w, name);
      npdf_imap_destroy(&visited);
    }
    npdf_value_destroy(&tree_v);
    npdf_value_destroy(&names_v);
  }
  npdf_resolved_object_destroy(&root);
}

static void npdf_attach_zero_stream(npdf_decoded_stream *_Empties p) {
  free(_Take(p->data));
  _Set(p->data, p->size, NULL, 0);
  p->success = 0;
  p->error = NULL;
}

uint32_t npdf_document_attachment_count(npdf_document *doc) {
  if (!doc) return 0;
  npdf_attach_walk w;
  w.target = UINT32_MAX;
  w.counter = 0;
  w.found = 0;
  npdf_value_init(&w.key);
  npdf_value_init(&w.filespec);
  npdf_attach_run(doc, &w, NULL);
  npdf_value_destroy(&w.key);
  npdf_value_destroy(&w.filespec);
  return w.counter;
}

int npdf_document_find_attachment(npdf_document *doc, const char *__null_terminated _Noescape name,
                                  uint32_t *index) {
  if (!doc || !name || !index) return 0;
  npdf_attach_walk w = {0};
  npdf_attach_run(doc, &w, name);
  if (w.found) *index = w.counter;
  npdf_value_destroy(&w.key);
  npdf_value_destroy(&w.filespec);
  return w.found;
}

/* Resolve /FS independently of the name tree. A file may be reachable
 * through both routes, and annotation order must stay stable. */
static int annotation_file(npdf_document *doc, uint32_t page, uint32_t index, npdf_value *fs) {
  npdf_value p = {0}, annots = {0}, annot = {0};
  int ok = 0;
  if (npdf_document_get_page(doc, page, &p)) {
    const npdf_value *a = npdf_value_dict_get_const(&p, "Annots");
    if (a && npdf_resolve_copy(doc, a, &annots) && annots.kind == NPDF_VALUE_ARRAY) {
      const npdf_value *item = npdf_value_array_get_const(&annots, index);
      if (item && npdf_resolve_copy(doc, item, &annot) && annot.kind == NPDF_VALUE_DICT) {
        const npdf_value *type = npdf_value_dict_get_const(&annot, "Subtype");
        const char *_Nullable __null_terminated subtype = type ? npdf_value_name(type) : NULL;
        const npdf_value *spec = npdf_value_dict_get_const(&annot, "FS");
        ok = subtype && !strcmp(subtype, "FileAttachment") && spec &&
             npdf_resolve_copy(doc, spec, fs) && fs->kind == NPDF_VALUE_DICT;
      }
    }
  }
  npdf_value_destroy(&annot);
  npdf_value_destroy(&annots);
  npdf_value_destroy(&p);
  return ok;
}

/* Resolve entry `index` to its file-specification dictionary. */
static int npdf_attach_lookup(npdf_document *doc, uint32_t index, npdf_value *key,
                              npdf_value *filespec) {
  npdf_attach_walk w;
  w.target = index;
  w.counter = 0;
  w.found = 0;
  npdf_value_init(&w.key);
  npdf_value_init(&w.filespec);
  npdf_attach_run(doc, &w, NULL);
  int ok = 0;
  if (w.found) {
    npdf_value_move(key, &w.key);
    ok = npdf_resolve_copy(doc, &w.filespec, filespec) && filespec->kind == NPDF_VALUE_DICT;
  }
  npdf_value_destroy(&w.key);
  npdf_value_destroy(&w.filespec);
  return ok;
}

/* Copy a PDF text string (PDFDocEncoding or UTF-16 with BOM) as UTF-8. */
static void npdf_attach_text(const npdf_value *v, char *__counted_by(cap) out,
                             size_t cap) {
  if (cap == 0) return;
  out[0] = '\0';
  if (!v || v->kind != NPDF_VALUE_STRING) return;
  size_t n = npdf_value_string_size(v);
  if (n == 0) return;
  const uint8_t *__bidi_indexable bytes = npdf_bytes_view(npdf_value_string_data(v), n);
  char *_Nullable _Owned __null_terminated s = npdf_pdf_string(bytes, n);
  if (!s) return;
  snprintf(out, cap, "%s", s);
  free(s);
}

static void npdf_attach_name(const npdf_value *v, char *__counted_by(cap) out, size_t cap) {
  if (cap == 0) return;
  out[0] = '\0';
  if (v && v->kind == NPDF_VALUE_NAME) {
    const char *__null_terminated n = npdf_value_name(v);
    if (n) snprintf(out, cap, "%s", n);
  }
}

/* The embedded file stream: /EF /UF, else /EF /F. `out` gets an owned copy. */
static int npdf_attach_stream(npdf_document *doc, const npdf_value *filespec,
                              npdf_value *out) {
  npdf_value ef;
  npdf_value_init(&ef);
  int ok = 0;
  const npdf_value *ef_v = npdf_value_dict_get_const(filespec, "EF");
  if (ef_v && npdf_resolve_copy(doc, ef_v, &ef) && ef.kind == NPDF_VALUE_DICT) {
    const npdf_value *f = npdf_value_dict_get_const(&ef, "UF");
    if (!f) f = npdf_value_dict_get_const(&ef, "F");
    ok = f && npdf_resolve_copy(doc, f, out) && out->kind == NPDF_VALUE_STREAM;
  }
  npdf_value_destroy(&ef);
  return ok;
}

/* /CheckSum: 16-byte MD5 string -> 32 lowercase hex digits. */
static void npdf_attach_checksum(const npdf_value *ck, char out[33]) {
  static const char hex[] = "0123456789abcdef";
  out[0] = '\0';
  if (!ck || ck->kind != NPDF_VALUE_STRING || npdf_value_string_size(ck) != 16) return;
  const uint8_t *__bidi_indexable b = npdf_bytes_view(npdf_value_string_data(ck), 16);
  for (size_t i = 0; i < 16; i++) {
    out[2 * i] = hex[b[i] >> 4];
    out[2 * i + 1] = hex[b[i] & 15u];
  }
  out[32] = '\0';
}

static int attachment_info(npdf_document *doc, uint32_t page, uint32_t index,
                                      npdf_attachment_info *out) {
  if (!out) return 0;
  npdf_memset_bytes(out, 0, sizeof(*out));
  out->size = -1;
  if (!doc) return 0;
  npdf_value key, fs, stream, params;
  npdf_value_init(&key);
  npdf_value_init(&fs);
  npdf_value_init(&stream);
  npdf_value_init(&params);
  int ok = page == UINT32_MAX ? npdf_attach_lookup(doc, index, &key, &fs)
                              : annotation_file(doc, page, index, &fs);
  if (ok) {
    npdf_attach_text(&key, out->key, sizeof(out->key));
    const npdf_value *fname = npdf_value_dict_get_const(&fs, "UF");
    if (!fname || fname->kind != NPDF_VALUE_STRING) fname = npdf_value_dict_get_const(&fs, "F");
    npdf_attach_text(fname, out->filename, sizeof(out->filename));
    npdf_attach_text(npdf_value_dict_get_const(&fs, "Desc"), out->description,
                     sizeof(out->description));
    npdf_attach_name(npdf_value_dict_get_const(&fs, "AFRelationship"), out->relationship,
                     sizeof(out->relationship));
    if (npdf_attach_stream(doc, &fs, &stream)) {
      out->has_data = 1;
      const npdf_value *sd = npdf_value_stream_dict_const(&stream);
      if (sd) {
        npdf_attach_name(npdf_value_dict_get_const(sd, "Subtype"), out->mime_type,
                         sizeof(out->mime_type));
        const npdf_value *pv = npdf_value_dict_get_const(sd, "Params");
        if (pv && npdf_resolve_copy(doc, pv, &params) && params.kind == NPDF_VALUE_DICT) {
          const npdf_value *size_v = npdf_value_dict_get_const(&params, "Size");
          if (size_v && size_v->kind == NPDF_VALUE_NUMBER && npdf_value_as_integer(size_v) >= 0)
            out->size = npdf_value_as_integer(size_v);
          npdf_attach_text(npdf_value_dict_get_const(&params, "CreationDate"),
                           out->creation_date, sizeof(out->creation_date));
          npdf_attach_text(npdf_value_dict_get_const(&params, "ModDate"),
                           out->modification_date, sizeof(out->modification_date));
          npdf_attach_checksum(npdf_value_dict_get_const(&params, "CheckSum"),
                               out->checksum);
        }
      }
    }
  }
  npdf_value_destroy(&params);
  npdf_value_destroy(&stream);
  npdf_value_destroy(&fs);
  npdf_value_destroy(&key);
  return ok;
}

static int attachment_data(npdf_document *doc, uint32_t page, uint32_t index,
                                      npdf_decoded_stream *out) {
  if (!out) return 0;
  npdf_attach_zero_stream(out);
  out->error = "attachment not found";
  if (!doc) return 0;
  npdf_value key, fs, stream;
  npdf_value_init(&key);
  npdf_value_init(&fs);
  npdf_value_init(&stream);
  if (page == UINT32_MAX ? npdf_attach_lookup(doc, index, &key, &fs)
                              : annotation_file(doc, page, index, &fs)) {
    if (npdf_attach_stream(doc, &fs, &stream)) {
      npdf_document_decode_stream(doc, &stream, stream.object_number, stream.generation, out);
    } else {
      out->error = "attachment has no embedded file stream";
    }
  }
  npdf_value_destroy(&stream);
  npdf_value_destroy(&fs);
  npdf_value_destroy(&key);
  return out->success;
}

int npdf_document_get_attachment_info(npdf_document *doc, uint32_t index,
                                      npdf_attachment_info *out) {
  return attachment_info(doc, UINT32_MAX, index, out);
}

int npdf_document_get_annotation_attachment_info(npdf_document *doc, uint32_t page, uint32_t index,
                                                 npdf_attachment_info *out) {
  return page != UINT32_MAX && attachment_info(doc, page, index, out);
}

int npdf_document_get_attachment_data(npdf_document *doc, uint32_t index,
                                      npdf_decoded_stream *out) {
  return attachment_data(doc, UINT32_MAX, index, out);
}

int npdf_document_get_annotation_attachment_data(npdf_document *doc, uint32_t page, uint32_t index,
                                                 npdf_decoded_stream *out) {
  return page != UINT32_MAX && attachment_data(doc, page, index, out);
}
