/* SPDX-License-Identifier: Apache-2.0
 * Every scheme of the standard security handler, opened with the empty
 * password or a given one: streams and strings must read as in the unencrypted original.
 * Fixtures: scripts/gen-encryption-fixtures.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-writer.h"
#include "npdf.h"

static _Atomic int failures = 0;
#define CHECK(cond, name)                                              \
  do {                                                                 \
    if (!(cond)) {                                                     \
      failures++;                                                      \
      fprintf(stderr, "FAIL %s:%d: %s: " #cond "\n", __FILE__, __LINE__, \
              name);                                                   \
    }                                                                  \
  } while (0)

typedef struct {
  size_t size;
  uint8_t *_Owned _Nullable __counted_by_or_null(size) data;
} buffer;

static int read_fixture(const char *__null_terminated name, buffer *out) {
  char path[256];
  snprintf(path, sizeof(path), "tests/fixtures/encryption/%s.pdf", name);
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long end = ftell(f);
  rewind(f);
  size_t size = end > 0 ? (size_t)end : 0;
  uint8_t *b = (uint8_t *)malloc(size ? size : 1);
  size_t got = b ? fread(b, 1, size, f) : 0;
  fclose(f);
  if (!b || got != size || !size) {
    free(b);
    return 0;
  }
  free(_Take(out->data));
  out->size = size;
  out->data = b;
  return 1;
}

static uint64_t page_hash(npdf_document *doc) {
  uint64_t hash = 0;
  npdf_render_context *ctx = npdf_render_context_create(doc, 1u << 20);
  if (!ctx) return 0;
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  size_t size = 0;
  int ok = npdf_render_context_page(ctx, 0, 1.0, 0, NPDF_PIXEL_FORMAT_RGB, &px,
                                    &w, &h, &size);
  if (ok) {
    if (px) {
      const uint8_t *__bidi_indexable v = npdf_bytes_view(px, size);
      hash = 1469598103934665603ull;
      for (size_t i = 0; i < size; ++i)
        hash = (hash ^ v[i]) * 1099511628211ull;
    }
  }
  free(px);
  npdf_render_context_destroy(ctx);
  return hash;
}

static int title_is_plain(npdf_document *doc) {
  static const uint8_t want[] = "Encrypted title";
  npdf_value info;
  npdf_value_init(&info);
  int same = 0;
  if (npdf_document_get_info(doc, &info)) {
    const npdf_value *title = npdf_value_dict_get_const(&info, "Title");
    const uint8_t *data = title ? npdf_value_string_data(title) : NULL;
    size_t size = title ? npdf_value_string_size(title) : 0;
    same = data && size == sizeof(want) - 1 &&
           npdf_memcmp_bytes(npdf_bytes_view(data, size), want, size) == 0;
  }
  npdf_value_destroy(&info);
  return same;
}

static int metadata_is_plain(npdf_document *doc) {
  npdf_resolved_object root = {0}, xmp = {0};
  int same = 0;
  const npdf_value *trailer = npdf_document_trailer(doc);
  const npdf_value *ref =
      trailer ? npdf_value_dict_get_const(trailer, "Root") : NULL;
  if (ref && npdf_document_load_object(doc, ref->ref.object_number, 0, &root))
    ref = npdf_value_dict_get_const(&root.value, "Metadata");
  else
    ref = NULL;
  if (ref && npdf_document_load_object(doc, ref->ref.object_number, 0, &xmp) &&
      xmp.value.kind == NPDF_VALUE_STREAM) {
    npdf_decoded_stream d;
    npdf_document_decode_stream(doc, &xmp.value, 0, 0, &d);
    if (d.success && d.data && d.size > 10)
      same = npdf_memcmp_bytes(d.data, "<x:xmpmeta", 10) == 0;
    npdf_decoded_stream_destroy(&d);
  }
  npdf_resolved_object_destroy(&xmp);
  npdf_resolved_object_destroy(&root);
  return same;
}

/* expect: 1 readable, 0 needs a password */
static void check_file(const char *__null_terminated name, uint64_t want,
                       int expect, uint64_t *_Nullable hash_out) {
  buffer file = {0};
  CHECK(read_fixture(name, &file), name);
  if (!file.data) return;
  npdf_document_out opened = {0};
  int ok = npdf_document_open(npdf_bytes_view(file.data, file.size), file.size,
                              &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  CHECK(ok && doc, name);
  if (doc) {
    CHECK(npdf_document_is_encrypted(doc) == !expect, name);
    if (expect) {
      uint64_t hash = page_hash(doc);
      CHECK(hash != 0 && (!want || hash == want), name);
      CHECK(title_is_plain(doc), name);
      if (hash_out) *hash_out = hash;
      CHECK(metadata_is_plain(doc), name);
    }
    int encrypted = npdf_document_has_encryption(doc);
    npdf_document_close(doc);
    /* Appending to an encrypted file is refused, not written in the clear. */
    npdf_writer *_Owned _Nullable w = npdf_writer_create();
    if (w) {
      CHECK(npdf_writer_load_existing(w, npdf_bytes_view(file.data, file.size),
                                      file.size) == !encrypted,
            name);
      npdf_writer_destroy(w);
    }
  }
  free(_Take(file.data));
}

/* A file that needs a password: only the right ones open it. */
static void check_password(const char *__null_terminated name,
                           const char *__null_terminated user, uint64_t want) {
  static const char *const tries[] = {"", "wrong", "us", "own"};
  buffer file = {0};
  CHECK(read_fixture(name, &file), name);
  if (!file.data) return;
  for (int i = 0; i < 5; ++i) {
    npdf_document_out opened = {0};
    int ok = npdf_document_open_password(npdf_bytes_view(file.data, file.size),
                                         file.size, i < 4 ? tries[i] : user, &opened);
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    CHECK(ok && doc, name);
    if (!doc) continue;
    CHECK(npdf_document_has_encryption(doc), name);
    CHECK(npdf_document_is_encrypted(doc) == (i < 3), name);
    if (i >= 3) {
      CHECK(page_hash(doc) == want && title_is_plain(doc) && metadata_is_plain(doc),
            name);
      /* the owner may do anything, the user what /P says */
      CHECK((npdf_document_permissions(doc) == UINT32_MAX) == (i == 3), name);
    }
    npdf_document_close(doc);
  }
  free(_Take(file.data));
}

int main(void) {
  uint64_t plain = 0;
  check_file("plain", 0, 1, &plain);
  check_file("rc4-40-r2", plain, 1, NULL);
  check_file("rc4-128-r3", plain, 1, NULL);
  check_file("rc4-128-r4", plain, 1, NULL);
  check_file("aes-128-r4", plain, 1, NULL);
  check_file("aes-128-r4-objstm", plain, 1, NULL);
  check_file("aes-128-r4-clear-metadata", plain, 1, NULL);
  check_file("aes-256-r5", plain, 1, NULL);
  check_file("aes-256-r6", plain, 1, NULL);
  check_file("aes-256-r6-objstm", plain, 1, NULL);
  check_file("aes-256-r6-clear-metadata", plain, 1, NULL);
  check_file("owner-r6", plain, 1, NULL);
  check_file("locked-r6", plain, 0, NULL);
  check_file("locked-aes-128-r4", plain, 0, NULL);
  check_password("locked-rc4-40-r2", "usr", plain);
  check_password("locked-rc4-128-r3", "usr", plain);
  check_password("locked-aes-128-r4", "usr", plain);
  check_password("locked-aes-256-r5", "usr", plain);
  check_password("locked-r6", "usr", plain);
  check_password("accents-aes-128-r4", "caf\u00e9\u20ac", plain);
  check_password("accents-r6", "caf\u00e9\u20ac", plain);
  if (failures) return 1;
  printf("encryption: OK\n");
  return 0;
}
