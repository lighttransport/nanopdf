/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_differential.c — differential test: pure-C11 core (npdf)
 * vs. the C++ core (via the nanopdf-capi C API wrapper).
 *
 * For each corpus PDF this loads the document with both implementations and
 * asserts they agree on page count and first-page dimensions whenever the
 * pure-C11 core can resolve the page tree.
 *
 * Encryption note: the C++ core authenticates the standard security handler
 * with the empty password, so it can decrypt RC4/AES streams. The pure-C11
 * core does not implement decryption yet; encrypted documents whose page tree
 * lives in (encrypted) object streams are skipped with a note.
 *
 * Both static libraries embed miniz.c; the identical definitions are merged
 * with --allow-multiple-definition (see CMakeLists.txt).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "nanopdf_c.h"
#include "nanopdf_parse.h"

static int failures = 0;

#define CHECK(cond, fmt, ...)                                        \
  do {                                                               \
    if (!(cond)) {                                                   \
      failures++;                                                    \
      fprintf(stderr, "FAIL %s:%d: " fmt "\n", __FILE__, __LINE__,   \
              ##__VA_ARGS__);                                        \
    }                                                                \
  } while (0)

static int read_file(const char *path, uint8_t **out_data, size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    return 0;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return 0;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return 0;
  }
  rewind(f);
  uint8_t *buf = (uint8_t *)malloc((size_t)sz > 0 ? (size_t)sz : 1);
  if (!buf) {
    fclose(f);
    return 0;
  }
  size_t got = fread(buf, 1, (size_t)sz, f);
  fclose(f);
  *out_data = buf;
  *out_size = got;
  return 1;
}

/* --- pure-C11 core side --- */

static int c11_walk(npdf_document *doc, npdf_value *node, uint32_t *count,
                    double *w, double *h, int depth) {
  if (depth > 24) {
    return 0;
  }
  const npdf_value *type_v = npdf_value_dict_get_const(node, "Type");
  if (type_v && type_v->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(type_v), "Page") == 0) {
    if (*count == 0) {
      const npdf_value *media = npdf_value_dict_get_const(node, "MediaBox");
      if (media && media->kind == NPDF_VALUE_ARRAY &&
          npdf_value_array_length(media) >= 4) {
        const npdf_value *wv = npdf_value_array_get_const(media, 2);
        const npdf_value *hv = npdf_value_array_get_const(media, 3);
        if (wv && hv && wv->kind == NPDF_VALUE_NUMBER &&
            hv->kind == NPDF_VALUE_NUMBER) {
          *w = npdf_value_as_real(wv);
          *h = npdf_value_as_real(hv);
        }
      }
    }
    (*count)++;
    return 1;
  }
  const npdf_value *kids_v = npdf_value_dict_get_const(node, "Kids");
  if (!kids_v || kids_v->kind != NPDF_VALUE_ARRAY) {
    return 0;
  }
  int any = 0;
  size_t n = npdf_value_array_length(kids_v);
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *kid = npdf_value_array_get_const(kids_v, i);
    if (!kid || kid->kind != NPDF_VALUE_REFERENCE) {
      continue;
    }
    npdf_resolved_object ro;
    npdf_document_load_object(
        doc, kid->ref.object_number, kid->ref.generation, &ro);
    if (!ro.success) {
      continue;
    }
    if (ro.value.kind == NPDF_VALUE_DICT) {
      any |= c11_walk(doc, &ro.value, count, w, h, depth + 1);
    }
    npdf_resolved_object_destroy(&ro);
  }
  return any;
}

typedef struct {
  int ok;
  int has_encrypt;
  int walkable;
  uint32_t pages;
  double w;
  double h;
  uint32_t outlines;
  uint32_t page_labels;
  uint32_t annotations;
} c11_result;

static c11_result run_pure_c11(const uint8_t *data, size_t size) {
  c11_result r;
  npdf_memset_bytes(&r, 0, sizeof(r));

  npdf_document_out _doc_out = {0};
  npdf_document *doc = NULL;
  if (!npdf_document_open(data, size, &_doc_out)) {
  doc = _doc_out.doc;
    return r;
  }
  r.ok = 1;
  r.has_encrypt = npdf_document_encrypt_object(doc) != 0;
  r.outlines = npdf_document_outline_count(doc);
  r.page_labels = npdf_document_page_label_count(doc);
  {
    uint32_t pc = npdf_document_page_count(doc);
    for (uint32_t i = 0; i < pc && i < 64; ++i) {
      npdf_value pg;
      npdf_value_init(&pg);
      if (npdf_document_get_page(doc, i, &pg)) {
        r.annotations += npdf_page_annotation_count(doc, &pg);
      }
      npdf_value_destroy(&pg);
    }
  }

  uint32_t root_num = npdf_document_root_object(doc);
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  if (root.success && root.value.kind == NPDF_VALUE_DICT) {
    const npdf_value *pages_v = npdf_value_dict_get_const(&root.value, "Pages");
    if (pages_v && pages_v->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object pages;
      npdf_document_load_object(
          doc, pages_v->ref.object_number, pages_v->ref.generation, &pages);
      if (pages.success && pages.value.kind == NPDF_VALUE_DICT) {
        r.walkable = c11_walk(doc, &pages.value, &r.pages, &r.w, &r.h, 0) != 0;
      }
      npdf_resolved_object_destroy(&pages);
    }
  }
  npdf_resolved_object_destroy(&root);
  npdf_document_close(doc);
  return r;
}

/* --- C++ core side (via nanopdf-capi C API) --- */

typedef struct {
  int ok;
  int encrypted;
  uint32_t pages;
  double w;
  double h;
  uint32_t outlines;
  uint32_t page_labels;
  uint32_t annotations;
} cpp_result;
static cpp_result run_cpp_capi(const uint8_t *data, size_t size) {
  cpp_result r;
  npdf_memset_bytes(&r, 0, sizeof(r));

  nanopdf_context_options context_options;
  nanopdf_parse_options parse_options;
  nanopdf_context *context = NULL;
  nanopdf_document *document = NULL;

  nanopdf_default_context_options(&context_options);
  nanopdf_default_parse_options(&parse_options);

  if (nanopdf_context_create(&context_options, &context) != NANOPDF_STATUS_OK) {
    return r;
  }
  if (nanopdf_document_open_memory(context, data, size, &parse_options,
                                   &document) != NANOPDF_STATUS_OK) {
    r.encrypted =
        nanopdf_context_last_status(context) == NANOPDF_STATUS_ENCRYPTED;
    nanopdf_context_destroy(context);
    return r;
  }
  r.ok = 1;
  r.pages = nanopdf_document_page_count(document);
  r.outlines = nanopdf_document_bookmark_count(document);
  r.page_labels = nanopdf_document_page_label_count(document);
  {
    uint32_t pc = nanopdf_document_page_count(document);
    for (uint32_t i = 0; i < pc && i < 64; ++i) {
      r.annotations += nanopdf_page_annotation_count(document, i);
    }
  }
  nanopdf_page_info info;
  if (nanopdf_document_get_page_info(document, 0, &info) == NANOPDF_STATUS_OK) {
    r.w = info.width;
    r.h = info.height;
  }
  nanopdf_document_close(document);
  nanopdf_context_destroy(context);
  return r;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] :
      "tests/fixtures/visual/test_winding.pdf";

  uint8_t *data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    return 1;
  }

  c11_result c11 = run_pure_c11(data, size);
  cpp_result cpp = run_cpp_capi(data, size);

  printf("c11: open=%d encrypt=%d walkable=%d pages=%u size=%.3fx%.3f\n",
         c11.ok, c11.has_encrypt, c11.walkable, c11.pages, c11.w, c11.h);
  printf("cpp: open=%d encrypted=%d pages=%u size=%.3fx%.3f\n", cpp.ok,
         cpp.encrypted, cpp.pages, cpp.w, cpp.h);

  if (!c11.ok && !cpp.ok) {
    printf("note: both cores failed to open the document\n");
  } else if (c11.ok && !cpp.ok) {
    if (c11.has_encrypt) {
      printf("note: cpp declined the encrypted document but c11 opened it "
             "structurally\n");
    } else {
      CHECK(0, "c11 opened an unencrypted document that cpp could not");
    }
  } else if (!c11.ok && cpp.ok) {
    CHECK(0, "c11 failed to open but cpp opened it");
  } else {
    if (!c11.walkable) {
      if (c11.has_encrypt) {
        printf("skip: page tree requires decryption (not yet in C core)\n");
      } else {
        CHECK(0, "c11 cannot resolve the page tree of an unencrypted document");
      }
    } else {
      CHECK(c11.pages == cpp.pages, "page count mismatch (c11=%u cpp=%u)",
            c11.pages, cpp.pages);
      CHECK(c11.pages >= 1, "no pages found by c11 core");
      if (c11.pages >= 1) {
        CHECK(c11.w > 0 && c11.h > 0, "c11 first page has no size");
        CHECK((c11.w - cpp.w) < 0.01 && (cpp.w - c11.w) < 0.01,
              "first page width mismatch (c11=%.3f cpp=%.3f)", c11.w, cpp.w);
        CHECK((c11.h - cpp.h) < 0.01 && (cpp.h - c11.h) < 0.01,
              "first page height mismatch (c11=%.3f cpp=%.3f)", c11.h, cpp.h);
      }
      CHECK(c11.outlines == cpp.outlines,
            "outline count mismatch (c11=%u cpp=%u)", c11.outlines,
            cpp.outlines);
      CHECK(c11.page_labels == cpp.page_labels,
            "page label count mismatch (c11=%u cpp=%u)", c11.page_labels,
            cpp.page_labels);
      CHECK(c11.annotations == cpp.annotations,
            "annotation count mismatch (c11=%u cpp=%u)", c11.annotations,
            cpp.annotations);
    }
  }

  free(data);
  if (failures == 0) {
    printf("differential: OK\n");
    return 0;
  }
  printf("differential: %d failure(s)\n", failures);
  return 1;
}
