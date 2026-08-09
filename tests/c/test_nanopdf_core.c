/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_core.c — C11 smoke test for the pure-C11 PDF core (npdf).
 *
 * Parses a real PDF from disk, verifies the xref was built, resolves the
 * trailer /Root catalog, walks the page tree, and decodes a content stream.
 * Pure C11: links only the pure-C11 `nanopdf-c` core + miniz.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-text.h"

static int tests_run = 0;
static int tests_failed = 0;

#define CHECK(cond)                                              \
  do {                                                           \
    tests_run++;                                                 \
    if (!(cond)) {                                               \
      tests_failed++;                                            \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                            \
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

static void walk_pages(npdf_document *doc, npdf_value *node,
                       uint32_t *page_count, int depth) {
  if (depth > 24) {
    return;
  }
  const npdf_value *type_v = npdf_value_dict_get_const(node, "Type");
  if (type_v && type_v->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(type_v), "Page") == 0) {
    (*page_count)++;
    return;
  }

  const npdf_value *kids_v = npdf_value_dict_get_const(node, "Kids");
  if (!kids_v || kids_v->kind != NPDF_VALUE_ARRAY) {
    return;
  }
  size_t n = npdf_value_array_length(kids_v);
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *kid = npdf_value_array_get((npdf_value *)kids_v, i);
    if (!kid || kid->kind != NPDF_VALUE_REFERENCE) {
      continue;
    }
    npdf_resolved_object ro = npdf_document_load_object(
        doc, kid->as.ref.object_number, kid->as.ref.generation);
    if (!ro.success) {
      continue;
    }
    if (ro.value.kind == NPDF_VALUE_DICT) {
      walk_pages(doc, &ro.value, page_count, depth + 1);
    }
    npdf_resolved_object_destroy(&ro);
  }
}

/* Find the first /Type /Page dictionary in the tree. Fills `out` (owned). */
static int find_first_page(npdf_document *doc, npdf_value *node, npdf_value *out,
                           int depth) {
  if (depth > 24) {
    return 0;
  }
  const npdf_value *type_v = npdf_value_dict_get_const(node, "Type");
  if (type_v && type_v->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(type_v), "Page") == 0) {
    npdf_value_copy(out, node);
    return 1;
  }
  const npdf_value *kids_v = npdf_value_dict_get_const(node, "Kids");
  if (!kids_v || kids_v->kind != NPDF_VALUE_ARRAY) {
    return 0;
  }
  size_t n = npdf_value_array_length(kids_v);
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *kid = npdf_value_array_get((npdf_value *)kids_v, i);
    if (!kid || kid->kind != NPDF_VALUE_REFERENCE) {
      continue;
    }
    npdf_resolved_object ro = npdf_document_load_object(
        doc, kid->as.ref.object_number, kid->as.ref.generation);
    if (!ro.success) {
      continue;
    }
    int found = 0;
    if (ro.value.kind == NPDF_VALUE_DICT) {
      found = find_first_page(doc, &ro.value, out, depth + 1);
    }
    npdf_resolved_object_destroy(&ro);
    if (found) {
      return 1;
    }
  }
  return 0;
}

int main(int argc, char **argv) {
  const char *pdf_path =
      argc > 1 ? argv[1] : "data/checkerboard.pdf";

  uint8_t *data = NULL;
  size_t size = 0;
  CHECK(read_file(pdf_path, &data, &size));
  if (!data) {
    fprintf(stderr, "cannot open %s\n", pdf_path);
    return 1;
  }

  npdf_document *doc = NULL;
  CHECK(npdf_document_open(data, size, &doc));
  if (!doc) {
    fprintf(stderr, "npdf_document_open failed\n");
    free(data);
    return 1;
  }

  /* Header + trailer. */
  int maj = npdf_document_version_major(doc);
  int min = npdf_document_version_minor(doc);
  CHECK(maj >= 1 && min >= 0);
  printf("version: %d.%d\n", maj, min);

  const npdf_value *trailer = npdf_document_trailer(doc);
  CHECK(trailer != NULL);

  CHECK(npdf_document_xref_count(doc) > 0);
  printf("xref entries: %zu\n", npdf_document_xref_count(doc));

  uint32_t root_num = npdf_document_root_object(doc);
  CHECK(root_num != 0);
  printf("root object: %u\n", root_num);

  /* Document-level page-tree API. */
  uint32_t doc_pages = npdf_document_page_count(doc);
  CHECK(doc_pages >= 1);
  printf("document page count: %u\n", doc_pages);
  {
    npdf_value page;
    npdf_value_init(&page);
    CHECK(npdf_document_get_page(doc, 0, &page));
    if (page.kind == NPDF_VALUE_DICT) {
      const npdf_value *media_v = npdf_value_dict_get_const(&page, "MediaBox");
      CHECK(media_v != NULL);
    }
    npdf_value_destroy(&page);

    char *text = NULL;
    size_t text_len = 0;
    int ok = npdf_document_extract_page_text(doc, 0, &text, &text_len);
    CHECK(ok);
    CHECK(text != NULL);
    free(text);

    npdf_text_run *runs = NULL;
    uint32_t run_count = 0;
    npdf_value page2;
    npdf_value_init(&page2);
    CHECK(npdf_document_get_page(doc, 0, &page2));
    ok = npdf_page_extract_text_runs(doc, &page2, &runs, &run_count);
    CHECK(ok);
    CHECK(run_count == 0 || runs != NULL);
    for (uint32_t i = 0; i < run_count; ++i) {
      npdf_text_run_destroy(&runs[i]);
    }
    free(runs);
    npdf_value_destroy(&page2);
  }

  if (npdf_document_is_encrypted(doc)) {
    /* Encrypted PDFs require the security handler + decryption, which is a
     * later migration phase. Structural parsing still works. */
    printf("encrypted PDF: skipping page/decode checks\n");
    npdf_document_close(doc);
    free(data);
    printf("\n%d checks, %d failed\n", tests_run, tests_failed);
    return tests_failed == 0 ? 0 : 1;
  }

  /* Resolve the catalog. */
  npdf_resolved_object root = npdf_document_load_object(doc, root_num, 0);
  CHECK(root.success);
  CHECK(root.value.kind == NPDF_VALUE_DICT);
  if (root.success && root.value.kind == NPDF_VALUE_DICT) {
    const npdf_value *type_v = npdf_value_dict_get_const(&root.value, "Type");
    CHECK(type_v != NULL);
    if (type_v && type_v->kind == NPDF_VALUE_NAME) {
      printf("catalog type: %s\n", npdf_value_name(type_v));
      CHECK(strcmp(npdf_value_name(type_v), "Catalog") == 0);
    }
    const npdf_value *pages_v = npdf_value_dict_get_const(&root.value, "Pages");
    CHECK(pages_v != NULL);
    if (pages_v && pages_v->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object pages = npdf_document_load_object(
          doc, pages_v->as.ref.object_number, pages_v->as.ref.generation);
      CHECK(pages.success);
      CHECK(pages.value.kind == NPDF_VALUE_DICT);
      if (pages.success && pages.value.kind == NPDF_VALUE_DICT) {
        uint32_t page_count = 0;
        walk_pages(doc, &pages.value, &page_count, 0);
        printf("pages: %u\n", page_count);
        CHECK(page_count >= 1);

        /* Find the first page and decode its content stream. */
        npdf_value first_page;
        npdf_value_init(&first_page);
        if (find_first_page(doc, &pages.value, &first_page, 0)) {
          const npdf_value *media_v =
              npdf_value_dict_get_const(&first_page, "MediaBox");
          if (media_v && media_v->kind == NPDF_VALUE_ARRAY) {
            CHECK(npdf_value_array_length(media_v) == 4);
            const npdf_value *w =
                npdf_value_array_get((npdf_value *)media_v, 2);
            const npdf_value *h =
                npdf_value_array_get((npdf_value *)media_v, 3);
            if (w && h && w->kind == NPDF_VALUE_NUMBER &&
                h->kind == NPDF_VALUE_NUMBER) {
              printf("page size: %.0fx%.0f\n", npdf_value_as_real(w),
                     npdf_value_as_real(h));
            }
          }
          const npdf_value *contents_v =
              npdf_value_dict_get_const(&first_page, "Contents");
          CHECK(contents_v != NULL);
          if (contents_v && contents_v->kind == NPDF_VALUE_REFERENCE) {
            npdf_resolved_object content = npdf_document_load_object(
                doc, contents_v->as.ref.object_number,
                contents_v->as.ref.generation);
            CHECK(content.success);
            if (content.success && content.value.kind == NPDF_VALUE_STREAM) {
              npdf_decoded_stream dec = npdf_document_decode_stream(
                  doc, &content.value, contents_v->as.ref.object_number,
                  contents_v->as.ref.generation);
              CHECK(dec.success);
              printf("first content stream decoded: %zu bytes\n", dec.size);
              npdf_decoded_stream_destroy(&dec);
            }
            npdf_resolved_object_destroy(&content);
          }
        }
        npdf_value_destroy(&first_page);
      }
      npdf_resolved_object_destroy(&pages);
    }
  }
  npdf_resolved_object_destroy(&root);

  /* Info dictionary. */
  uint32_t info_num = npdf_document_info_object(doc);
  if (info_num != 0) {
    npdf_resolved_object info = npdf_document_load_object(doc, info_num, 0);
    CHECK(info.success);
    if (info.success && info.value.kind == NPDF_VALUE_DICT) {
      const npdf_value *title = npdf_value_dict_get_const(&info.value, "Title");
      if (title && title->kind == NPDF_VALUE_STRING) {
        printf("info title: %.*s\n", (int)npdf_value_string_size(title),
               (const char *)npdf_value_string_data(title));
      }
    }
    npdf_resolved_object_destroy(&info);
  }

  /* Load the same catalog again — must hit the object cache. */
  npdf_resolved_object root2 = npdf_document_load_object(doc, root_num, 0);
  CHECK(root2.success);
  CHECK(root2.value.kind == NPDF_VALUE_DICT);
  npdf_resolved_object_destroy(&root2);

  npdf_document_close(doc);
  free(data);

  printf("\n%d checks, %d failed\n", tests_run, tests_failed);
  return tests_failed == 0 ? 0 : 1;
}
