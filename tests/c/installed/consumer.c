/* SPDX-License-Identifier: Apache-2.0 */
#ifdef NPDF_CORE_ONLY
#include <npdf.h>
#else
#include <npdf-signing.h>
#endif
#include <stdlib.h>
#include <string.h>

static int logged;
static void record(npdf_log_level level, const char *tag, const char *message) {
  if (level == NANOPDF_LOG_INFO && !strcmp(tag, "test") &&
      !strcmp(message, "page 1")) logged++;
}

int main(void) {
  npdf_log_set_handler(record);
  npdf_log_info("test", "page %d", 1);
  npdf_log_message(NANOPDF_LOG_INFO, "test", "page 1");
  npdf_log_set_handler(NULL);
  if (logged != 2) return 1;

  static const uint8_t content[] = "0 0 16 16 re f\n";
  npdf_writer *writer = npdf_writer_create();
  uint8_t *pdf = NULL, *pixels = NULL;
  size_t size = 0, bytes = 0;
  if (!writer || !npdf_writer_add_page(writer, 16, 16, content, sizeof(content)-1) ||
      !npdf_writer_write(writer, &pdf, &size)) return 2;
  npdf_writer_destroy(writer);

  npdf_document_out open = {0};
  if (!npdf_document_open(pdf, size, &open)) return 3;
  npdf_document *doc = open.doc;
  npdf_value dict = {0};
  npdf_image *images = NULL;
  uint32_t image_count = 0;
  if (!npdf_document_get_page(doc, 0, &dict) ||
      !npdf_page_collect_images(doc, &dict, &images, &image_count) ||
      images || image_count) return 10;
  images = npdf_page_collect_images(doc, &dict, &image_count);
  if (images || image_count) return 11;
  npdf_images_destroy(images, image_count);
  npdf_value_destroy(&dict);
  npdf_render_context *context = npdf_render_context_create(doc, 0);
  uint32_t width = 0, height = 0;
  if (!context || !npdf_render_context_page(context, 0, 1, 0, NPDF_PIXEL_FORMAT_RGB,
      &pixels, &width, &height, &bytes) || width != 16 || height != 16 ||
      bytes != 768 || pixels[0] != 0) return 4;
  free(pixels);
  npdf_render_context_destroy(context);

  char *text = NULL, id[65];
  npdf_document_fingerprint(doc, id);
  if (strlen(id) != 64 || !npdf_document_extract_page_text(doc, 0, &text, &bytes)) return 5;
  free(text);
  npdf_metadata *metadata = NULL;
  npdf_rag_session *session = NULL;
  npdf_page_layout *page = NULL;
  npdf_chunk *chunks = NULL;
  size_t count = 0;
  if (!npdf_document_get_metadata(doc, &metadata) ||
      !npdf_rag_session_create(doc, NULL, &session) ||
      npdf_rag_next_page(session, &page) != 1 ||
      !npdf_page_make_chunks(page, metadata, NULL, &chunks, &count)) return 6;
  if (count || chunks) return 7;
  npdf_chunks_destroy(chunks, count);
  npdf_chunks *list = NULL;
  if (!npdf_page_make_chunk_list(page, metadata, NULL, &list) ||
      !list || list->count) return 8;
  npdf_chunk_list_destroy(list);
  npdf_page_layout_destroy(page);
  npdf_rag_session_destroy(session);
  npdf_metadata_destroy(metadata);
  npdf_document_close(doc);
#ifdef NPDF_CORE_ONLY
  free(pdf);
  return 0;
#else
  char name[256];
  npdf_sign_status status = npdf_pkcs12_signer_name(pdf, size, "", name);
  free(pdf);
  return status == NPDF_SIGN_BAD_CERTIFICATE_FILE ? 0 : 9;
#endif
}
