/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_structure.c — tagged-PDF structure tree (npdf-structure.h).
 *
 * Fixture: tests/fixtures/structure/tagged.pdf
 * (scripts/gen-structure-fixture.py, which documents the expected tree).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-structure.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                                 \
  } while (0)

static int read_file(const char *path, uint8_t *_Owned _Nullable *out,
                     size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  if (sz <= 0) {
    fclose(f);
    return 0;
  }
  uint8_t *b = (uint8_t *)malloc((size_t)sz);
  if (!b) {
    fclose(f);
    return 0;
  }
  size_t got = fread(b, 1, (size_t)sz, f);
  fclose(f);
  if (*out) free(_Take(*out));
  *out = b;
  *out_size = got;
  return got == (size_t)sz;
}

/* Element `i`'s /S and role-mapped standard type. */
static int is_type(const npdf_struct_tree *t, const npdf_struct_element *e,
                   const char *__null_terminated type, const char *__null_terminated standard) {
  return strcmp(npdf_struct_tree_text(t, e->type), type) == 0 &&
         strcmp(npdf_struct_tree_text(t, e->standard_type), standard) == 0;
}

static void check_tree(const npdf_struct_tree *t) {
  /* The Document element's /K lists itself again: skipped, not repeated. */
  CHECK(npdf_struct_tree_count(t) == 8);
  if (npdf_struct_tree_count(t) != 8) return;
  npdf_struct_element e;

  CHECK(npdf_struct_tree_get(t, 0, &e));
  CHECK(is_type(t, &e, "Document", "Document"));
  CHECK(e.parent == NPDF_STRUCT_NONE && e.depth == 0 && e.child_count == 5);
  CHECK(strcmp(npdf_struct_tree_text(t, e.lang), "en-US") == 0);
  CHECK(strcmp(npdf_struct_tree_text(t, e.id), "doc1") == 0);
  CHECK(e.object_number == 7);

  CHECK(npdf_struct_tree_get(t, 1, &e));
  CHECK(is_type(t, &e, "Heading", "H1"));
  CHECK(e.parent == 0 && e.depth == 1 && e.page_index == 0);
  CHECK(e.mcid_count == 1 && e.first_mcid == 0);

  CHECK(npdf_struct_tree_get(t, 2, &e));
  CHECK(is_type(t, &e, "Para", "P")); /* Para -> Custom -> P */
  CHECK(e.mcid_count == 2 && e.first_mcid == 1);
  CHECK(e.page_index == NPDF_STRUCT_NONE); /* no /Pg on it or its parent */
  CHECK(strcmp(npdf_struct_tree_text(t, e.title), "Intro") == 0);
  CHECK(strcmp(npdf_struct_tree_text(t, e.expansion), "expansion") == 0);
  CHECK(strcmp(npdf_struct_tree_text(t, e.actual_text), "Body \xe2\x80\x94 text") == 0);

  CHECK(npdf_struct_tree_get(t, 3, &e));
  CHECK(is_type(t, &e, "Figure", "Figure"));
  CHECK(e.page_index == 1 && e.objr_count == 1 && e.mcid_count == 0 && e.first_mcid == -1);
  CHECK(strcmp(npdf_struct_tree_text(t, e.alt_text), "Graph \xc3\xa9") == 0);

  CHECK(npdf_struct_tree_get(t, 4, &e));
  CHECK(is_type(t, &e, "Table", "Table") && e.child_count == 1);
  CHECK(npdf_struct_tree_get(t, 5, &e));
  CHECK(is_type(t, &e, "TR", "TR") && e.parent == 4 && e.depth == 2);
  CHECK(npdf_struct_tree_get(t, 6, &e));
  CHECK(is_type(t, &e, "TD", "TD") && e.parent == 5 && e.depth == 3);
  CHECK(e.mcid_count == 1 && e.first_mcid == 3);

  CHECK(npdf_struct_tree_get(t, 7, &e));
  CHECK(is_type(t, &e, "Fancy", "")); /* not in the RoleMap */
  CHECK(strcmp(npdf_struct_tree_text(t, e.alt_text), "") == 0);

  CHECK(!npdf_struct_tree_get(t, 8, &e));
  CHECK(strcmp(npdf_struct_tree_text(t, 0xFFFFFFF0u), "") == 0);
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "tests/fixtures/structure/tagged.pdf";
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size) || !data) {
    fprintf(stderr, "cannot open %s\n", path);
    if (data) free(_Take(data));
    return 1;
  }
  if (!data) return 1;
  npdf_document_out opened = {0};
  const uint8_t *__bidi_indexable data_v = npdf_bytes_view(data, size);
  CHECK(npdf_document_open(data_v, size, &opened));
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (!doc) {
    free(data);
    return 1;
  }

  CHECK(npdf_document_is_tagged(doc) == 1);
  npdf_struct_tree *_Owned _Nullable tree = npdf_document_load_struct_tree(doc);
  CHECK(tree != NULL);
  if (tree) {
    check_tree(tree);
    npdf_struct_tree_destroy(tree);
  }

  npdf_value entry = {0}, attrs = {0};
  CHECK(npdf_document_struct_parent(doc, 0, &entry));
  CHECK(npdf_value_array_length(&entry) == 3);
  npdf_value_destroy(&entry);
  CHECK(npdf_document_struct_parent(doc, 1, &entry) && entry.kind == NPDF_VALUE_DICT);
  npdf_value_destroy(&entry);
  CHECK(!npdf_document_struct_parent(doc, 2, &entry));
  static const uint8_t binary_id[] = {'x', 0, 'y'};
  CHECK(npdf_document_struct_id(doc, binary_id, 3, &entry));
  npdf_value_destroy(&entry);
  CHECK(!npdf_document_struct_id(doc, binary_id, 1, &entry));
  CHECK(npdf_document_struct_id(doc, (const uint8_t *)"doc1", 4, &entry));
  CHECK(npdf_document_struct_attributes(doc, &entry, &attrs));
  CHECK(npdf_value_array_length(&attrs) == 2);
  for (size_t i = 0; i < 2; ++i) {
    const npdf_value *a = npdf_value_array_get_const(&attrs, i);
    const npdf_value *width = a ? npdf_value_dict_get_const(a, "Width") : NULL;
    CHECK(width && npdf_value_as_integer(width) == (i ? 77 : 45));
  }
  npdf_value_destroy(&attrs);
  npdf_value_destroy(&entry);
  npdf_document_close(doc);
  free(data);
  printf("structure: %s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
