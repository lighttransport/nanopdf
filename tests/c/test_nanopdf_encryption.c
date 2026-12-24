/* SPDX-License-Identifier: Apache-2.0
 * Every scheme of the standard security handler, opened with the empty
 * password or a given one: streams and strings must read as in the unencrypted original.
 * Fixtures: scripts/gen-encryption-fixtures.py.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-pdfa.h"
#include "npdf-shrink.h"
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
    npdf_document_close(doc);
    /* A file that needs a password cannot be changed without it. */
    npdf_writer *_Owned _Nullable w = npdf_writer_create();
    if (w) {
      CHECK(npdf_writer_load_existing(w, npdf_bytes_view(file.data, file.size), file.size) ==
                expect,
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

/* The file with room to shrink: a long comment, then the last lines again. */
static int read_padded(const char *__null_terminated name, buffer *out) {
  buffer file = {0};
  if (!read_fixture(name, &file) || !file.data || file.size < 64) {
    free(_Take(file.data));
    return 0;
  }
  size_t tail = file.size - 9;
  while (tail && npdf_memcmp_bytes(file.data + tail, "startxref", 9) != 0) --tail;
  size_t size = file.size + 4096 + (file.size - tail);
  uint8_t *b = (uint8_t *)malloc(size);
  if (b) {
    npdf_memcpy_bytes(b, file.data, file.size);
    npdf_memset_bytes(b + file.size, '%', 4095);
    b[file.size + 4095] = '\n';
    npdf_memcpy_bytes(b + file.size + 4096, file.data + tail, file.size - tail);
  }
  free(_Take(file.data));
  if (!b) return 0;
  free(_Take(out->data));
  out->size = size;
  out->data = b;
  return 1;
}

/* A shrunk file that `password` opens, or not if `want` is 0. */
static void check_opens(const char *__null_terminated name,
                        const uint8_t *__counted_by(size) data, size_t size,
                        const char *__null_terminated password, uint64_t want,
                        uint32_t permissions) {
  npdf_document_out opened = {0};
  npdf_document_open_password(data, size, password, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  CHECK(doc != NULL, name);
  if (!doc) return;
  CHECK(npdf_document_has_encryption(doc), name);
  CHECK(npdf_document_is_encrypted(doc) == !want, name);
  if (want) {
    CHECK(page_hash(doc) == want && title_is_plain(doc) && metadata_is_plain(doc), name);
    if (permissions) CHECK(npdf_document_permissions(doc) == permissions, name);
  }
  npdf_document_close(doc);
}

/* A copy without encryption, however small the file was. */
static void check_removed(const char *__null_terminated name,
                          const uint8_t *__counted_by(size) data, size_t size,
                          const char *__null_terminated password, uint64_t want) {
  npdf_shrink_options opt = {0};
  opt.keep_streams = opt.keep_fonts = opt.remove_encryption = 1;
  npdf_shrink_report report = {0};
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t out_size = 0;
  CHECK(npdf_shrink_password(data, size, password, &opt, &out, &out_size, &report), name);
  CHECK(out && !report.unchanged, name);
  if (out) {
    npdf_document_out opened = {0};
    CHECK(npdf_document_open(npdf_bytes_view(out, out_size), out_size, &opened), name);
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    if (doc) {
      CHECK(!npdf_document_has_encryption(doc) && !npdf_document_is_repaired(doc), name);
      CHECK(page_hash(doc) == want && title_is_plain(doc) && metadata_is_plain(doc), name);
      npdf_document_close(doc);
    }
  }
  free(_Take(out));
}

/* The plain original encrypted as another file is, with a password of that. */
static void check_like(const char *__null_terminated name, const char *__null_terminated user,
                       const char *__null_terminated owner, uint64_t want) {
  buffer file = {0}, plain = {0};
  CHECK(read_fixture(name, &file) && read_fixture("plain", &plain), name);
  npdf_document_out like = {0};
  if (file.data && plain.data)
    npdf_document_open_password(npdf_bytes_view(file.data, file.size), file.size, user, &like);
  npdf_document *_Owned _Nullable doc = _Take(like.doc);
  CHECK(doc, name);
  if (doc && plain.data) {
    const uint32_t permissions = npdf_document_permissions(doc);
    for (int round = 0; round < 2; ++round) {
      npdf_shrink_options opt = {0};
      opt.keep_streams = opt.keep_fonts = round;
      opt.encrypt_like = doc;
      npdf_shrink_report report = {0};
      uint8_t *__single _Owned _Nullable out = NULL;
      size_t size = 0;
      CHECK(npdf_shrink(npdf_bytes_view(plain.data, plain.size), plain.size, &opt, &out, &size,
                        &report) && out && !report.unchanged, name);
      if (out) {
        const uint8_t *__bidi_indexable v = npdf_bytes_view(out, size);
        check_opens(name, v, size, user, want, permissions);
        check_opens(name, v, size, owner, want, 0);
        if (user[0]) check_opens(name, v, size, "", 0, 0);
      }
      free(_Take(out));
    }
  }
  if (doc) npdf_document_close(doc);
  free(_Take(file.data));
  free(_Take(plain.data));
}

/* New passwords, in place of those the file has. */
static void check_new(const char *__null_terminated name, const char *__null_terminated password,
                      uint64_t want) {
  buffer file = {0};
  CHECK(read_fixture(name, &file), name);
  if (!file.data) return;
  for (int round = 0; round < 3; ++round) {
    npdf_new_passwords new_ones = {0};
    if (round != 2) new_ones.user_password = "caf\u00e9";
    if (round) new_ones.owner_password = "boss";
    new_ones.permissions = 4; /* printing */
    npdf_shrink_options opt = {0};
    opt.keep_streams = opt.keep_fonts = round == 0;
    opt.new_passwords = &new_ones;
    npdf_shrink_report report = {0};
    uint8_t *__single _Owned _Nullable out = NULL;
    size_t size = 0;
    const uint8_t *__bidi_indexable from = npdf_bytes_view(file.data, file.size);
    CHECK(!npdf_shrink_password(from, file.size, password, &opt, &out, &size, &report), name);
    CHECK(!out && report.error, name); /* random bytes are missing */
    for (int i = 0; i < 32; ++i) new_ones.random[i] = (uint8_t)(i * 7 + round);
    CHECK(npdf_shrink_password(from, file.size, password, &opt, &out, &size, &report) && out &&
          !report.unchanged, name);
    if (out) {
      const uint8_t *__bidi_indexable v = npdf_bytes_view(out, size);
      const uint32_t permissions = 0xFFFFF0C4u;
      check_opens(name, v, size, round == 2 ? "" : "caf\u00e9", want, round ? permissions : 0);
      if (round) check_opens(name, v, size, "boss", want, 0);
      if (round < 2) check_opens(name, v, size, "", 0, 0);
      if (round < 2) check_opens(name, v, size, "usr", 0, 0);
      const char *_Nullable __null_terminated dir = getenv("NEW_OUT");
      if (dir) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s-%d.pdf", dir, name, round);
        FILE *f = fopen(path, "wb");
        if (f) {
          fwrite(v, 1, size, f);
          fclose(f);
        }
      }
    }
    free(_Take(out));
  }
  free(_Take(file.data));
}

/* A smaller file stays encrypted, and opens with the same passwords only. */
static void check_shrink(const char *__null_terminated name, const char *__null_terminated user,
                         const char *__null_terminated owner, uint64_t want) {
  buffer file = {0};
  CHECK(read_padded(name, &file), name);
  if (!file.data) return;
  npdf_document_out before = {0};
  npdf_document_open_password(npdf_bytes_view(file.data, file.size), file.size, user, &before);
  uint32_t permissions = 0;
  if (before.doc) {
    npdf_document *_Owned _Nullable doc = _Take(before.doc);
    if (doc) {
      permissions = npdf_document_permissions(doc);
      npdf_document_close(doc);
    }
  }
  for (int round = 0; round < 4; ++round) {
    npdf_shrink_options opt = {0};
    opt.classic = round & 1;
    npdf_shrink_report report = {0};
    uint8_t *__single _Owned _Nullable out = NULL;
    size_t size = 0;
    int ok = 0;
    if (round & 2)
      ok = npdf_shrink_password(npdf_bytes_view(file.data, file.size), file.size, user, &opt, &out,
                                &size, &report);
    else
      ok = npdf_shrink_password(npdf_bytes_view(file.data, file.size), file.size, owner, &opt,
                                &out, &size, &report);
    CHECK(ok && out && !report.unchanged && size < file.size, name);
    if (out) {
      const uint8_t *__bidi_indexable v = npdf_bytes_view(out, size);
      check_opens(name, v, size, user, want, permissions);
      check_opens(name, v, size, owner, want, 0);
      if (user[0] && owner[0]) check_opens(name, v, size, "wrong", 0, 0);
    }
    free(_Take(out));
  }
  check_removed(name, npdf_bytes_view(file.data, file.size), file.size, user, want);
  check_removed(name, npdf_bytes_view(file.data, file.size), file.size, owner, want);
  free(_Take(file.data));
}

/* Without the password there is a reason, and no result. */
static void check_locked(const char *__null_terminated name) {
  buffer file = {0};
  CHECK(read_fixture(name, &file), name);
  if (!file.data) return;
  npdf_shrink_report report = {0};
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t size = 0;
  CHECK(!npdf_shrink(npdf_bytes_view(file.data, file.size), file.size, NULL, &out, &size, &report),
        name);
  CHECK(!out, name);
  __unsafe {
    CHECK(report.error && strcmp(report.error, "the file needs a password") == 0, name);
  }
  free(_Take(out));

  npdf_pdfa_report pdfa = {0};
  CHECK(npdf_pdfa_check(npdf_bytes_view(file.data, file.size), file.size, 2, 'B', &pdfa), name);
  CHECK(pdfa.locked && !pdfa.passed && pdfa.total == 1, name);
  CHECK(npdf_pdfa_check_password(npdf_bytes_view(file.data, file.size), file.size, "usr", 2, 'B',
                                 &pdfa),
        name);
  CHECK(!pdfa.locked && !pdfa.passed && pdfa.total > 1, name);
  npdf_pdfa_report_destroy(&pdfa);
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
  static const char *const kOpen[] = {
      "rc4-40-r2",        "rc4-128-r3",  "rc4-128-r4", "aes-128-r4",
      "aes-128-r4-objstm", "aes-128-r4-clear-metadata", "aes-256-r5", "aes-256-r6",
      "aes-256-r6-objstm", "aes-256-r6-clear-metadata"};
  for (int i = 0; i < 10; ++i) check_shrink(kOpen[i], "", "own", plain);
  for (int i = 0; i < 10; ++i) check_like(kOpen[i], "", "own", plain);
  check_shrink("owner-r6", "usr", "", plain);
  static const char *const kLocked[] = {"locked-rc4-40-r2", "locked-rc4-128-r3",
                                        "locked-aes-128-r4", "locked-aes-256-r5", "locked-r6"};
  for (int i = 0; i < 5; ++i) {
    check_shrink(kLocked[i], "usr", "own", plain);
    check_locked(kLocked[i]);
    check_like(kLocked[i], "usr", "own", plain);
  }
  check_shrink("accents-aes-128-r4", "caf\u00e9\u20ac", "own", plain);
  check_shrink("accents-r6", "caf\u00e9\u20ac", "own", plain);
  check_new("plain", "", plain);
  check_new("aes-128-r4-objstm", "", plain);
  check_new("locked-rc4-40-r2", "usr", plain);
  check_new("locked-r6", "own", plain);
  if (failures) return 1;
  printf("encryption: OK\n");
  return 0;
}
