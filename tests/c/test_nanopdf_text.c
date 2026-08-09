/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_text.c — differential text-extraction test: pure-C11 core
 * (npdf-text) vs. the C++ core (nanopdf-capi nanopdf_page_extract_text).
 *
 * Extracts page text with both implementations, keeps only [a-z0-9]
 * characters (dropping whitespace/kerning/encoding artifacts), and asserts a
 * bigram-Jaccard similarity above a threshold.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "npdf.h"
#include "npdf-text.h"
#include "nanopdf_c.h"
#include "nanopdf_parse.h"
#include "nanopdf_text.h"

static int failures = 0;

#define CHECK(cond, fmt, ...)                                        \
  do {                                                               \
    if (!(cond)) {                                                   \
      failures++;                                                    \
      fprintf(stderr, "FAIL %s:%d: " fmt "\n", __FILE__, __LINE__,   \
              ##__VA_ARGS__);                                        \
    }                                                                \
  } while (0)

static int read_file(const char *path, uint8_t **out, size_t *out_size) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  rewind(f);
  uint8_t *b = (uint8_t *)malloc(sz ? (size_t)sz : 1);
  if (!b) { fclose(f); return 0; }
  fread(b, 1, (size_t)sz, f);
  fclose(f);
  *out = b;
  *out_size = (size_t)sz;
  return 1;
}

/* Keep [a-z0-9] plus CJK ideographs (U+4E00..U+9FFF, 3-byte UTF-8 E4..E9),
 * lowercased. Returns a malloc'd string. */
static char *normalize(const char *in, size_t in_len) {
  char *out = (char *)malloc(in_len * 2 + 1);
  size_t n = 0;
  for (size_t i = 0; i < in_len; ++i) {
    unsigned char c = (unsigned char)in[i];
    if (c >= 'A' && c <= 'Z') out[n++] = (char)(c + 32);
    else if (c >= 'a' && c <= 'z') out[n++] = (char)c;
    else if (c >= '0' && c <= '9') out[n++] = (char)c;
    else if (c >= 0xE4 && c <= 0xE9 && i + 2 < in_len) {
      /* 3-byte UTF-8 CJK (U+4E00..U+9FFF); keep the full sequence */
      out[n++] = (char)c;
      out[n++] = (char)in[i + 1];
      out[n++] = (char)in[i + 2];
      i += 2;
    }
  }
  out[n] = '\0';
  return out;
}

static double bigram_jaccard(const char *a, const char *b) {
  size_t la = strlen(a), lb = strlen(b);
  if (la < 2 && lb < 2) return (la == lb) ? 1.0 : 0.0;
  if (la == 0 || lb == 0) return 0.0;

  /* Build bigram sets as 32-bit hashes. */
  uint32_t *A = (uint32_t *)malloc((la > 0 ? la - 1 : 0) * sizeof(uint32_t));
  uint32_t *B = (uint32_t *)malloc((lb > 0 ? lb - 1 : 0) * sizeof(uint32_t));
  size_t na = 0, nb = 0;
  for (size_t i = 0; i + 1 < la; ++i) {
    A[na++] = (uint32_t)(((unsigned)a[i] << 8) | (unsigned)a[i + 1]);
  }
  for (size_t i = 0; i + 1 < lb; ++i) {
    B[nb++] = (uint32_t)(((unsigned)b[i] << 8) | (unsigned)b[i + 1]);
  }
  /* intersection (naive; fine for extracted page text) */
  size_t inter = 0;
  for (size_t i = 0; i < na; ++i) {
    for (size_t j = 0; j < nb; ++j) {
      if (A[i] == B[j]) { inter++; break; }
    }
  }
  size_t uni = na + nb - inter;
  free(A);
  free(B);
  if (uni == 0) return 1.0;
  return (double)inter / (double)uni;
}

/* --- C11 side --- */

static int find_page(npdf_document *doc, npdf_value *node, npdf_value *out,
                     uint32_t want, uint32_t *cur, int depth) {
  if (depth > 24) return 0;
  const npdf_value *t = npdf_value_dict_get_const(node, "Type");
  if (t && t->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(t), "Page") == 0) {
    if (*cur == want) { npdf_value_copy(out, node); return 1; }
    (*cur)++;
    return 0;
  }
  const npdf_value *kids = npdf_value_dict_get_const(node, "Kids");
  if (!kids || kids->kind != NPDF_VALUE_ARRAY) return 0;
  size_t n = npdf_value_array_length(kids);
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *k = npdf_value_array_get((npdf_value *)kids, i);
    if (!k || k->kind != NPDF_VALUE_REFERENCE) continue;
    npdf_resolved_object ro = npdf_document_load_object(
        doc, k->as.ref.object_number, k->as.ref.generation);
    if (!ro.success) { npdf_resolved_object_destroy(&ro); continue; }
    if (ro.value.kind == NPDF_VALUE_DICT) {
      if (find_page(doc, &ro.value, out, want, cur, depth + 1)) {
        npdf_resolved_object_destroy(&ro);
        return 1;
      }
    }
    npdf_resolved_object_destroy(&ro);
  }
  return 0;
}

static char *extract_c11(const uint8_t *data, size_t size, uint32_t page) {
  npdf_document *doc = NULL;
  if (!npdf_document_open(data, size, &doc)) return NULL;
  if (npdf_document_is_encrypted(doc)) {
    npdf_document_close(doc);
    return NULL;
  }
  uint32_t root = npdf_document_root_object(doc);
  npdf_resolved_object root_obj = npdf_document_load_object(doc, root, 0);
  const npdf_value *pv = npdf_value_dict_get_const(&root_obj.value, "Pages");
  npdf_value page_dict;
  npdf_value_init(&page_dict);
  if (pv && pv->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object pages =
        npdf_document_load_object(doc, pv->as.ref.object_number, 0);
    if (pages.success && pages.value.kind == NPDF_VALUE_DICT) {
      uint32_t cur = 0;
      find_page(doc, &pages.value, &page_dict, page, &cur, 0);
    }
    npdf_resolved_object_destroy(&pages);
  }
  char *text = NULL;
  size_t len = 0;
  if (page_dict.kind == NPDF_VALUE_DICT) {
    npdf_page_extract_text(doc, &page_dict, &text, &len);
  }
  npdf_value_destroy(&page_dict);
  npdf_resolved_object_destroy(&root_obj);
  npdf_document_close(doc);
  return text;
}

static char *extract_cpp(const uint8_t *data, size_t size, uint32_t page) {
  nanopdf_context_options co;
  nanopdf_parse_options po;
  nanopdf_default_context_options(&co);
  nanopdf_default_parse_options(&po);
  nanopdf_context *ctx = NULL;
  nanopdf_document *doc = NULL;
  if (nanopdf_context_create(&co, &ctx) != NANOPDF_STATUS_OK) return NULL;
  if (nanopdf_document_open_memory(ctx, data, size, &po, &doc) !=
      NANOPDF_STATUS_OK) {
    nanopdf_context_destroy(ctx);
    return NULL;
  }
  char *text = NULL;
  if (nanopdf_page_extract_text(doc, page, &text) != NANOPDF_STATUS_OK) {
    text = NULL;
  }
  nanopdf_document_close(doc);
  nanopdf_context_destroy(ctx);
  return text;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "data/dcsdd.pdf";
  uint32_t page = argc > 2 ? (uint32_t)atoi(argv[2]) : 0;
  double threshold = argc > 3 ? atof(argv[3]) : 0.7;

  uint8_t *data = NULL;
  size_t size = 0;
  if (!read_file(path, &data, &size)) {
    fprintf(stderr, "cannot open %s\n", path);
    return 1;
  }

  char *t11 = extract_c11(data, size, page);
  char *tpp = extract_cpp(data, size, page);

  if (!t11 && !tpp) {
    printf("text: both cores extracted nothing\n");
    free(data);
    return 0;
  }
  CHECK(t11 != NULL, "c11 failed to extract text (cpp extracted it)");
  CHECK(tpp != NULL, "cpp failed to extract text (c11 extracted it)");
  if (t11 && tpp) {
    char *n11 = normalize(t11, strlen(t11));
    char *npp = normalize(tpp, strlen(tpp));
    printf("text chars: c11=%zu cpp=%zu (normalized)\n", strlen(n11),
           strlen(npp));
    if (strlen(npp) > 0) {
      double sim = bigram_jaccard(n11, npp);
      printf("similarity: %.3f\n", sim);
      CHECK(sim >= threshold, "text similarity below %.2f (got %.3f)",
            threshold, sim);
    } else {
      printf("cpp page has no text; skipping comparison\n");
    }
    free(n11);
    free(npp);
  }

  free(t11);
  free(tpp);
  free(data);

  printf(failures == 0 ? "text differential: OK\n" : "text differential: %d "
         "failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}
