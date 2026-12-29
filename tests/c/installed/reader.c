/* SPDX-License-Identifier: Apache-2.0 */
#include <npdf-rag.h>
#include <npdf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
  fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; \
} } while (0)

int main(int argc, char **argv) {
  static const uint8_t invalid[] = "%PDF-1.4\n%%EOF\n";
  npdf_document_out result = {0};
  CHECK(!npdf_document_open(invalid, sizeof(invalid)-1, &result));

  CHECK(argc == 2);
  FILE *file = fopen(argv[1], "rb");
  CHECK(file);
  uint8_t data[4096];
  size_t size = fread(data, 1, sizeof(data), file);
  CHECK(feof(file) && !ferror(file));
  fclose(file);
  CHECK(npdf_document_open(data, size, &result));
  npdf_document *doc = result.doc;
  const char expected[] = "Editable annotation test";
  char *text = NULL;
  size_t length = 0;
  CHECK(npdf_document_extract_page_text(doc, 0, &text, &length));
  CHECK(length >= strlen(expected) && text && strstr(text, expected));
  free(text);

  npdf_value dict = {0};
  npdf_text_run *runs = NULL;
  uint32_t run_count = 0;
  CHECK(npdf_document_get_page(doc, 0, &dict));
  CHECK(npdf_page_extract_text_runs(doc, &dict, &runs, &run_count));
  CHECK(run_count && runs && runs[0].text);
  uint32_t first_count = run_count;
  CHECK(npdf_page_extract_text_runs(doc, &dict, &runs, &run_count));
  CHECK(run_count == first_count);
  npdf_text_runs_destroy(runs, run_count);
  npdf_value_destroy(&dict);

  npdf_metadata *metadata = NULL;
  npdf_rag_session *session = NULL;
  npdf_page_layout *page = NULL;
  npdf_chunks *list = NULL;
  npdf_chunk *flat = NULL;
  size_t count = 0;
  CHECK(npdf_document_get_metadata(doc, &metadata) && metadata->page_count == 1);
  CHECK(!npdf_metadata_outline_at(metadata, metadata->outline_count));
  CHECK(!npdf_metadata_page_label_at(metadata, metadata->page_label_count));
  CHECK(npdf_rag_session_create(doc, NULL, &session));
  npdf_document_out other = {0};
  CHECK(npdf_document_open(data, size, &other));
  CHECK(npdf_rag_next_page_for_document(session, other.doc, &page) == -1 && !page);
  npdf_document_close(other.doc);
  CHECK(npdf_rag_next_page_for_document(session, doc, &page) == 1);
  CHECK(page && page->page_index == 0 && page->text && strstr(page->text, expected));
  CHECK(npdf_page_make_chunk_list(page, metadata, NULL, &list));
  CHECK(list && list->count == 1 && list->items && list->items[0]);
  CHECK(npdf_page_make_chunks(page, metadata, NULL, &flat, &count));
  CHECK(count == 1 && flat);
  CHECK(npdf_rag_next_page_for_document(session, doc, &page) == 0 && !page);
  npdf_rag_session_destroy(session);
  npdf_metadata_destroy(metadata);
  npdf_document_close(doc);

  /* Both chunk representations own their strings independently of the page. */
  CHECK(list->items[0]->text && strstr(list->items[0]->text, expected));
  char *json = npdf_chunk_to_json(list->items[0]);
  npdf_chunk_list_destroy(list);
  char *legacy = npdf_chunk_to_json(flat);
  CHECK(json && legacy && !strcmp(json, legacy));
  npdf_rag_free(json);
  npdf_rag_free(legacy);
  npdf_chunks_destroy(flat, count);
  return 0;
}
