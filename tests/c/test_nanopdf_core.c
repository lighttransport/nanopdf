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
#include "npdf-content.h"
#include "npdf-flate.h"
#include "npdf-parser.h"
#include "npdf-text.h"

static _Atomic int tests_run = 0;
static _Atomic int tests_failed = 0;

#define CHECK(cond)                                              \
  do {                                                           \
    tests_run++;                                                 \
    if (!(cond)) {                                               \
      tests_failed++;                                            \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                            \
  } while (0)

static int read_file(const char *path, uint8_t *_Owned _Nullable *out_data,
                     size_t *out_size) {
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
  free(_Take(*out_data));
  *out_data = buf;
  *out_size = got;
  return 1;
}

__unsafe static const uint8_t *__bidi_indexable data_view(const uint8_t *p,
                                                            size_t n) {
  return NPDF_VIEW(const uint8_t *, p, n ? n : 1);
}

__unsafe static int bytes_equal(const uint8_t *a, const uint8_t *b,
                                 size_t n) {
  return npdf_memcmp_bytes(NPDF_VIEW(const uint8_t *, a, n),
                NPDF_VIEW(const uint8_t *, b, n), n) == 0;
}

static void test_large_dictionary_duplicate_index(void) {
  char source[4096];
  size_t used = 0;
  int written = snprintf(source, sizeof(source), "<< ");
  CHECK(written > 0);
  if (written <= 0) return;
  used = (size_t)written;
  for (int i = 0; i < 70; ++i) {
    written = snprintf(source + used, sizeof(source) - used, "/K%d %d ", i,
                       i);
    CHECK(written > 0 && (size_t)written < sizeof(source) - used);
    if (written <= 0 || (size_t)written >= sizeof(source) - used) return;
    used += (size_t)written;
  }
  written = snprintf(source + used, sizeof(source) - used, "/K3 999 >>");
  CHECK(written > 0 && (size_t)written < sizeof(source) - used);
  if (written <= 0 || (size_t)written >= sizeof(source) - used) return;
  used += (size_t)written;

  npdf_parser parser;
  npdf_parser_init(&parser, (const uint8_t *)source, used);
  npdf_value dictionary;
  npdf_value_init(&dictionary);
  CHECK(npdf_parse_object(&parser, &dictionary));
  CHECK(dictionary.kind == NPDF_VALUE_DICT);
  CHECK(npdf_value_dict_length(&dictionary) == 70);
  const npdf_value *duplicate =
      npdf_value_dict_get_const(&dictionary, "K3");
  CHECK(duplicate && duplicate->kind == NPDF_VALUE_NUMBER);
  if (duplicate && duplicate->kind == NPDF_VALUE_NUMBER) {
    CHECK(npdf_value_as_integer(duplicate) == 999);
  }
  npdf_value_destroy(&dictionary);
}

static void test_number_fast_path(void) {
  static const uint8_t inputs[][32] = {
      "9223372036854775807 ", "-9223372036854775808 ",
      ".5 ", "-1.25 ", "1e2 "};
  static const int64_t integers[] = {INT64_MAX, INT64_MIN};
  for (size_t i = 0; i < 2; ++i) {
    npdf_parser parser;
    npdf_parser_init(&parser, inputs[i], strlen((const char *)inputs[i]));
    npdf_value value;
    npdf_value_init(&value);
    CHECK(npdf_parse_number(&parser, &value));
    CHECK(value.kind == NPDF_VALUE_NUMBER && value.is_integer);
    CHECK(npdf_value_as_integer(&value) == integers[i]);
    npdf_value_destroy(&value);
  }
  static const double reals[] = {0.5, -1.25, 100.0};
  for (size_t i = 0; i < 3; ++i) {
    npdf_parser parser;
    const uint8_t *input = inputs[i + 2];
    npdf_parser_init(&parser, input, strlen((const char *)input));
    npdf_value value;
    npdf_value_init(&value);
    CHECK(npdf_parse_number(&parser, &value));
    CHECK(value.kind == NPDF_VALUE_NUMBER && !value.is_integer);
    CHECK(npdf_value_as_real(&value) == reals[i]);
    npdf_value_destroy(&value);
  }
}

static void test_content_number_fast_path(void) {
  static const char source[] = "12 -1.25 .5 1e2 1234567890123456 cm";
  static const double expected[] = {12.0, -1.25, 0.5, 100.0,
                                    1234567890123456.0};
  npdf_parser parser;
  npdf_parser_init(&parser, (const uint8_t *)source, sizeof(source) - 1);
  for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
    npdf_content_token token;
    CHECK(npdf_content_next(&parser, &token));
    CHECK(token.kind == NPDF_CTOK_NUMBER);
    CHECK(token.number == expected[i]);
    npdf_content_token_destroy(&token);
  }
  npdf_content_token op;
  CHECK(npdf_content_next(&parser, &op));
  CHECK(op.kind == NPDF_CTOK_OPERATOR && op.op_len == 2);
  __unsafe {
    CHECK(op.op != NULL);
    if (op.op) {
      CHECK(strncmp(op.op, "cm", 2) == 0);
    }
  }
  npdf_content_token_destroy(&op);
}

static void test_content_name_inline_and_long_fallback(void) {
  static const char source[] =
      "/Short#20Name "
      "/ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789Long";
  npdf_parser parser;
  npdf_parser_init(&parser, (const uint8_t *)source, sizeof(source) - 1);

  npdf_content_token token;
  CHECK(npdf_content_next(&parser, &token));
  CHECK(token.kind == NPDF_CTOK_NAME);
  __unsafe {
    CHECK(token.name != NULL);
    if (token.name) {
      CHECK(strcmp(token.name, "Short Name") == 0);
    }
    CHECK(!token.name_owned);
  }
  npdf_content_token_destroy(&token);

  CHECK(npdf_content_next(&parser, &token));
  CHECK(token.kind == NPDF_CTOK_NAME);
  __unsafe {
    CHECK(token.name != NULL);
    if (token.name) {
      CHECK(strlen(token.name) > sizeof(token.name_inline) - 1);
    }
    CHECK(token.name_owned);
  }
  npdf_content_token_destroy(&token);
}

static void test_flate_fast_path_and_failure_cleanup(void) {
  static const uint8_t compressed[] = {
      0x78, 0x9c, 0xcb, 0x4b, 0xcc, 0xcb, 0x2f, 0x48,
      0x49, 0x53, 0x48, 0xcb, 0x49, 0x2c, 0x49, 0x55,
      0x48, 0x4b, 0x2c, 0x2e, 0x51, 0x28, 0x48, 0x2c,
      0xc9, 0x00, 0x00, 0x69, 0x43, 0x08, 0xae};
  static const uint8_t expected[] = "nanopdf flate fast path";
  npdf_flate_out fout = {0};
  CHECK(npdf_flate_inflate(compressed, sizeof(compressed), &fout));
  CHECK(fout.size == sizeof(expected) - 1);
  if (fout.size == sizeof(expected) - 1) {
    CHECK(fout.data != NULL);
    if (fout.data) {
      CHECK(bytes_equal(fout.data, expected, fout.size));
    }
  }
  free(_Take(fout.data));

  uint8_t damaged[sizeof(compressed)];
  npdf_memcpy_bytes(damaged, compressed, sizeof(damaged));
  damaged[sizeof(damaged) - 1] ^= 0xff;
  npdf_flate_out bad = {0};
  CHECK(!npdf_flate_inflate(damaged, sizeof(damaged), &bad));
  CHECK(bad.data == NULL);
  CHECK(bad.size == 0);
  free(_Take(bad.data));
}

static void walk_pages(npdf_document *doc, npdf_value *node,
                       uint32_t *page_count, int depth) {
  if (depth > 24) {
    return;
  }
  const npdf_value *type_v = npdf_value_dict_get_const(node, "Type");
  if (type_v && type_v->kind == NPDF_VALUE_NAME) {
    const char *type_name = npdf_value_name(type_v);
    if (type_name && strcmp(type_name, "Page") == 0) {
      (*page_count)++;
      return;
    }
  }

  const npdf_value *kids_v = npdf_value_dict_get_const(node, "Kids");
  if (!kids_v || kids_v->kind != NPDF_VALUE_ARRAY) {
    return;
  }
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
      npdf_resolved_object_destroy(&ro);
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
  if (type_v && type_v->kind == NPDF_VALUE_NAME) {
    const char *type_name = npdf_value_name(type_v);
    if (type_name && strcmp(type_name, "Page") == 0) {
      npdf_value_copy(out, node);
      return 1;
    }
  }
  const npdf_value *kids_v = npdf_value_dict_get_const(node, "Kids");
  if (!kids_v || kids_v->kind != NPDF_VALUE_ARRAY) {
    return 0;
  }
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
      npdf_resolved_object_destroy(&ro);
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

__unsafe static void destroy_runs(npdf_text_run *_Owned _Nullable runs, uint32_t count) {
  if (runs) {
    npdf_text_run *__bidi_indexable rv = NPDF_VIEW(
        npdf_text_run *, runs, count ? count : 1);
    for (uint32_t i = 0; i < count; ++i) {
      npdf_text_run_destroy(&rv[i]);
    }
  }
  free(runs);
}

int main(int argc, char **argv) {
  test_large_dictionary_duplicate_index();
  test_number_fast_path();
  test_content_number_fast_path();
  test_content_name_inline_and_long_fallback();
  test_flate_fast_path_and_failure_cleanup();
  const char *pdf_path =
      argc > 1 ? argv[1] :
      "tests/fixtures/visual/synthetic_text_search_selection.pdf";

  size_t size = 0;
  uint8_t *__single _Owned _Nullable data = NULL;
  CHECK(read_file(pdf_path, &data, &size));
  if (!data) {
    fprintf(stderr, "cannot open %s\n", pdf_path);
    return 1;
  }

  npdf_document_out _doc_out = {0};
  npdf_document *_Owned doc = NULL;
  int opened = npdf_document_open(data_view(data, size), size, &_doc_out);
  CHECK(opened);
  doc = _Take(_doc_out.doc);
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

    char *__single _Owned _Nullable text = NULL;
    size_t text_len = 0;
    int ok = npdf_document_extract_page_text(doc, 0, &text, &text_len);
    CHECK(ok);
    CHECK(text != NULL);
    free(text);

    npdf_text_run *__single _Owned _Nullable runs = NULL;
    uint32_t run_count = 0;
    npdf_value page2;
    npdf_value_init(&page2);
    CHECK(npdf_document_get_page(doc, 0, &page2));
    ok = npdf_page_extract_text_runs(doc, &page2, &runs, &run_count);
    CHECK(ok);
    CHECK(run_count == 0 || runs != NULL);
    if (runs) {
      destroy_runs(_Take(runs), run_count);
    } else {
      free(_Take(runs));
    }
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
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  CHECK(root.success);
  CHECK(root.value.kind == NPDF_VALUE_DICT);
  if (root.success && root.value.kind == NPDF_VALUE_DICT) {
    const npdf_value *type_v = npdf_value_dict_get_const(&root.value, "Type");
    CHECK(type_v != NULL);
    if (type_v && type_v->kind == NPDF_VALUE_NAME) {
      const char *type_name = npdf_value_name(type_v);
      if (type_name) {
        printf("catalog type: %s\n", type_name);
        CHECK(strcmp(type_name, "Catalog") == 0);
      }
    }
    const npdf_value *pages_v = npdf_value_dict_get_const(&root.value, "Pages");
    CHECK(pages_v != NULL);
    if (pages_v && pages_v->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object pages;
      npdf_document_load_object(
          doc, pages_v->ref.object_number, pages_v->ref.generation, &pages);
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
                npdf_value_array_get_const(media_v, 2);
            const npdf_value *h =
                npdf_value_array_get_const(media_v, 3);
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
            npdf_resolved_object content;
            npdf_document_load_object(
                doc, contents_v->ref.object_number,
                contents_v->ref.generation, &content);
            CHECK(content.success);
            if (content.success && content.value.kind == NPDF_VALUE_STREAM) {
              npdf_decoded_stream dec;
              npdf_document_decode_stream(
                  doc, &content.value, contents_v->ref.object_number,
                  contents_v->ref.generation, &dec);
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
    npdf_resolved_object info;
    npdf_document_load_object(doc, info_num, 0, &info);
    CHECK(info.success);
    if (info.success && info.value.kind == NPDF_VALUE_DICT) {
      const npdf_value *title = npdf_value_dict_get_const(&info.value, "Title");
      if (title && title->kind == NPDF_VALUE_STRING) {
        const uint8_t *tdata = npdf_value_string_data(title);
        if (tdata) {
          printf("info title: ");
          __unsafe {
            fwrite((const void *)tdata, 1, npdf_value_string_size(title), stdout);
          }
          printf("\n");
        }
      }
    }
    npdf_resolved_object_destroy(&info);
  }

  /* Load the same catalog again — must hit the object cache. */
  npdf_resolved_object root2;
  npdf_document_load_object(doc, root_num, 0, &root2);
  CHECK(root2.success);
  CHECK(root2.value.kind == NPDF_VALUE_DICT);
  npdf_resolved_object_destroy(&root2);

  npdf_document_close(doc);
  free(data);

  printf("\n%d checks, %d failed\n", tests_run, tests_failed);
  return tests_failed == 0 ? 0 : 1;
}
