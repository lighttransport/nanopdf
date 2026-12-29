/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_attachments.c — embedded files (npdf-attachments.h).
 *
 * Fixture: tests/fixtures/attachments/attachments.pdf
 * (scripts/gen-attachment-fixture.py). Three entries across a two-level name
 * tree that also contains a Kids cycle back to the root.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-attachments.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                 \
  do {                                                              \
    if (!(cond)) {                                                  \
      failures++;                                                   \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                               \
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

static void check_data(npdf_document *doc) {
  npdf_decoded_stream d = {0};
  CHECK(npdf_document_get_attachment_data(doc, 0, &d));
  const char *want = "hello attachment\nhello attachment\nhello attachment\n";
  CHECK(d.success && d.size == strlen(want) && d.data &&
        memcmp(d.data, want, d.size) == 0);
  npdf_decoded_stream_destroy(&d);

  CHECK(npdf_document_get_attachment_data(doc, 1, &d));
  int bytes_ok = 0;
  if (d.success && d.size == 256 && d.data) {
    const uint8_t *__bidi_indexable bytes = d.data;
    bytes_ok = 1;
    for (size_t i = 0; bytes_ok && i < 256; i++) bytes_ok = bytes[i] == (uint8_t)i;
  }
  CHECK(bytes_ok);
  npdf_decoded_stream_destroy(&d);

  CHECK(!npdf_document_get_attachment_data(doc, 2, &d)); /* no /EF */
  npdf_decoded_stream_destroy(&d);
  CHECK(!npdf_document_get_attachment_data(doc, 3, &d)); /* out of range */
  npdf_decoded_stream_destroy(&d);
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "tests/fixtures/attachments/attachments.pdf";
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

  /* The Kids cycle back to the root must not repeat entries. */
  CHECK(npdf_document_attachment_count(doc) == 3);

  npdf_attachment_info info;
  CHECK(npdf_document_get_attachment_info(doc, 0, &info));
  CHECK(strcmp(info.key, "a.txt") == 0);
  CHECK(strcmp(info.filename, "a.txt") == 0);
  CHECK(strcmp(info.description, "Gr\xc3\xbc\xc3\x9f" "e") == 0); /* "Grüße" */
  CHECK(strcmp(info.mime_type, "text/plain") == 0);
  CHECK(strcmp(info.creation_date, "D:20240102030405Z") == 0);
  CHECK(strcmp(info.modification_date, "D:20250607080910Z") == 0);
  CHECK(strcmp(info.checksum, "ec4e23f7c723b899f3a87d47f6d51d3c") == 0);
  CHECK(info.size == 51);
  CHECK(info.has_data == 1);

  CHECK(npdf_document_get_attachment_info(doc, 1, &info));
  CHECK(strcmp(info.key, "b.bin") == 0);
  CHECK(strcmp(info.filename, "\xe6\x97\xa5\xe6\x9c\xac.bin") == 0); /* "日本.bin" */
  CHECK(strcmp(info.relationship, "Data") == 0);
  CHECK(info.size == -1);
  CHECK(info.has_data == 1);

  CHECK(npdf_document_get_attachment_info(doc, 2, &info));
  CHECK(strcmp(info.filename, "c.lnk") == 0);
  CHECK(info.has_data == 0);
  CHECK(!npdf_document_get_attachment_info(doc, 3, &info));

  uint32_t index = 42;
  CHECK(npdf_document_find_attachment(doc, "b.bin", &index) && index == 1);
  CHECK(!npdf_document_find_attachment(doc, "B.bin", &index) && index == 1);
  CHECK(!npdf_document_find_attachment(doc, "only.txt", &index));
  CHECK(npdf_document_get_annotation_attachment_info(doc, 0, 0, &info));
  CHECK(!info.key[0] && !strcmp(info.filename, "only.txt") && info.size == 51);
  CHECK(!npdf_document_get_annotation_attachment_info(doc, 0, 1, &info));
  CHECK(!npdf_document_get_annotation_attachment_info(doc, 0, 2, &info));
  npdf_decoded_stream embedded = {0};
  CHECK(npdf_document_get_annotation_attachment_data(doc, 0, 0, &embedded));
  CHECK(embedded.size == 51 && embedded.data && embedded.data[0] == 'h');
  npdf_decoded_stream_destroy(&embedded);
  check_data(doc);

  npdf_document_close(doc);
  free(data);
  printf("attachments: %s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
