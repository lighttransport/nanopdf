/* SPDX-License-Identifier: Apache-2.0
 * Editing, filling and signing encrypted files: what is added reads back with
 * either password, and is not in the file in the clear.
 *
 * Fixtures: tests/fixtures/encryption/form-*.pdf (scripts/gen-encryption-fixtures.py),
 * passwords "usr" and "own". With an argument, saves the PDFs there.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-shrink.h"
#include "npdf-sign-pkcs12.h"
#include "sign_cms_helper.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                             \
  do {                                                                          \
    if (!(cond)) {                                                              \
      failures++;                                                               \
      fprintf(stderr, "FAIL %s:%d: %s: %s\n", __FILE__, __LINE__, name, #cond); \
    }                                                                           \
  } while (0)

static int read_file(const char *path, npdf_font_blob *out) {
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

static void save(const char *_Nullable dir, const char *__null_terminated _Noescape name,
                 const uint8_t *__counted_by(size) data, size_t size) {
  if (!dir) return;
  char path[1024];
  snprintf(path, sizeof(path), "%s/%s.pdf", dir, name);
  FILE *f = fopen(path, "wb");
  if (!f) return;
  fwrite(data, 1, size, f);
  fclose(f);
}

static int value_is(npdf_document *doc, const char *field, const char *want) {
  for (uint32_t i = 0; i < npdf_document_form_field_count(doc); ++i) {
    npdf_form_field_info f;
    if (!npdf_document_get_form_field(doc, i, &f) || strcmp(f.name, field)) continue;
    if (!strcmp(f.value, want)) return 1;
    fprintf(stderr, "%s = \"%s\"\n", field, f.value);
    return 0;
  }
  return 0;
}

/* The four numbers of the last /ByteRange. */
static int byte_range(const uint8_t *__counted_by(size) pdf, size_t size,
                      size_t *__counted_by(4) br) {
  size_t at = 0;
  for (size_t i = 0; i + 12 < size; ++i)
    if (npdf_memcmp_bytes(pdf + i, "/ByteRange [", 12) == 0) at = i + 12;
  for (size_t k = 0; at && k < 4; ++k) {
    while (at < size && pdf[at] == ' ') ++at;
    for (br[k] = 0; at < size && pdf[at] >= '0' && pdf[at] <= '9'; ++at)
      br[k] = br[k] * 10 + (size_t)(pdf[at] - '0');
  }
  return at != 0;
}

/* The helper is plain C. */
__unsafe static int verifies(const uint8_t *__counted_by(size) pdf, size_t size,
                             const size_t *__counted_by(4) br) {
  sign_helper_expect_signer("\xe5\xb1\xb1\xe7\x94\xb0 \xe5\xa4\xaa\xe9\x83\x8e");
  return sign_helper_verify_pdf(pdf, size, br);
}

static int contains(const uint8_t *__counted_by(size) data, size_t size,
                    const char *__null_terminated _Noescape text) {
  size_t n = strlen(text);
  const char *__bidi_indexable t = __null_terminated_to_indexable(text);
  for (size_t i = 0; i + n <= size; ++i)
    if (npdf_memcmp_bytes(data + i, t, n) == 0) return 1;
  return 0;
}

static npdf_document *_Owned _Nullable open_with(const uint8_t *__counted_by(size) data,
                                                 size_t size,
                                                 const char *__null_terminated password) {
  npdf_document_out opened = {0};
  npdf_document_open_password(data, size, password, &opened);
  return _Take(opened.doc);
}

/* Every change made by edit() below. */
static void check_edits(const char *__null_terminated name, npdf_document *doc) {
  CHECK(!npdf_document_is_encrypted(doc));
  CHECK(value_is(doc, "name", "Clandestine value"));
  CHECK(value_is(doc, "secret", "not exported")); /* as before */
  CHECK(npdf_document_page_count(doc) == 2);
  npdf_xmp xmp = {0};
  CHECK(npdf_document_get_xmp(doc, &xmp));
  CHECK(xmp.title && strcmp(xmp.title, "New title") == 0);
  npdf_xmp_destroy(&xmp);
  char *__single _Owned _Nullable text = NULL;
  size_t n = 0;
  CHECK(npdf_document_extract_page_text(doc, 1, &text, &n));
  CHECK(text && contains(npdf_bytes_view(text, n), n, "Clandestine page"));
  free(text);

  npdf_value page;
  npdf_value_init(&page);
  int found = 0;
  if (npdf_document_get_page(doc, 0, &page)) {
    uint32_t count = npdf_page_annotation_count(doc, &page);
    for (uint32_t i = 0; i < count; ++i) {
      npdf_annotation a = {0};
      if (npdf_page_get_annotation(doc, &page, i, &a) && a.contents)
        found |= strcmp(a.contents, "Clandestine note") == 0;
      npdf_annotation_destroy(&a);
    }
  }
  npdf_value_destroy(&page);
  CHECK(found);
}

static void check_result(const char *__null_terminated name, const uint8_t *__counted_by(size) pdf,
                         size_t size) {
  CHECK(!contains(pdf, size, "Clandestine"));
  CHECK(!contains(pdf, size, "436C616E64")); /* the same in hexadecimal */
  npdf_document *_Owned _Nullable user = open_with(pdf, size, "usr");
  CHECK(user != NULL);
  if (user) {
    check_edits(name, user);
    npdf_document_close(user);
  }
  npdf_document *_Owned _Nullable owner = open_with(pdf, size, "own");
  CHECK(owner != NULL);
  if (owner) {
    check_edits(name, owner);
    npdf_document_close(owner);
  }
  npdf_document *_Owned _Nullable locked = open_with(pdf, size, "");
  CHECK(locked && npdf_document_is_encrypted(locked));
  if (locked) npdf_document_close(locked);
}

static int edit(npdf_writer *w, const char *__null_terminated name,
                const uint8_t *__counted_by(font_size) font, size_t font_size) {
  static const double rect[4] = {20, 250, 60, 280};
  int ok = npdf_writer_set_field_value(w, "name", "First") &&
           npdf_writer_set_field_value(w, "name", "Clandestine value");
  CHECK(ok);
  ok = npdf_writer_add_annotation(w, 0, "Square", rect, NULL, "Clandestine note") != 0;
  CHECK(ok);
  npdf_xmp xmp = {0};
  ok = npdf_xmp_set(&xmp, NPDF_XMP_TITLE, "New title") && npdf_writer_set_metadata(w, &xmp);
  npdf_xmp_destroy(&xmp);
  CHECK(ok);
  int f = npdf_writer_add_unicode_font(w, "NotoSansJP", font, font_size);
  char *_Owned _Nullable __null_terminated shown =
      npdf_writer_font_text(w, f, "Clandestine page", NULL);
  CHECK(f && shown);
  if (shown) {
    char content[256];
    int n = snprintf(content, sizeof(content), "BT /F1 12 Tf 20 100 Td %s Tj ET", shown);
    ok = n > 0 && n < (int)sizeof(content) &&
         npdf_writer_add_page(w, 200, 200, (const uint8_t *)content, (size_t)n);
    CHECK(ok);
  }
  free(shown);
  return ok;
}

/* A plain copy to look at, only if asked for: its signature is void. */
static void check_unlocked(const char *__null_terminated name,
                           const uint8_t *__counted_by(size) data, size_t size) {
  npdf_shrink_options opt = {0};
  opt.keep_streams = opt.keep_fonts = opt.remove_encryption = 1;
  for (int allowed = 0; allowed < 2; ++allowed) {
    uint8_t *__single _Owned _Nullable plain = NULL;
    size_t plain_size = 0;
    opt.allow_signed = allowed;
    CHECK(npdf_shrink_password(data, size, "usr", &opt, &plain, &plain_size, NULL) == allowed);
    if (plain) {
      npdf_document_out opened = {0};
      CHECK(npdf_document_open(npdf_bytes_view(plain, plain_size), plain_size, &opened));
      npdf_document *_Owned _Nullable doc = _Take(opened.doc);
      if (doc) {
        CHECK(!npdf_document_has_encryption(doc) && npdf_document_page_count(doc) > 0);
        npdf_document_close(doc);
      }
    }
    free(plain);
  }
}

static void check_file(const char *__null_terminated name,
                       const uint8_t *__counted_by(font_size) font, size_t font_size,
                       const uint8_t *__counted_by(p12_size) p12, size_t p12_size,
                       const char *_Nullable dir) {
  char path[256];
  snprintf(path, sizeof(path), "tests/fixtures/encryption/form-%s.pdf", name);
  npdf_font_blob pdf = {0};
  CHECK(read_file(path, &pdf));
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (!w || !pdf.data) {
    if (w) npdf_writer_destroy(w);
    free(_Take(pdf.data));
    return;
  }
  CHECK(!npdf_writer_load_existing(w, pdf.data, pdf.size));
  CHECK(!npdf_writer_load_existing_password(w, pdf.data, pdf.size, "wrong"));
  CHECK(npdf_writer_load_existing_password(w, pdf.data, pdf.size, "usr"));
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t size = 0;
  int ok = edit(w, name, font, font_size) && npdf_writer_write_incremental(w, &out, &size);
  npdf_writer_destroy(w);
  CHECK(ok && out);
  if (out) {
    const uint8_t *__bidi_indexable v = npdf_bytes_view(out, size);
    /* The original bytes are untouched. */
    CHECK(size > pdf.size && npdf_memcmp_bytes(v, pdf.data, pdf.size) == 0);
    check_result(name, v, size);
    save(dir, name, v, size);
  }

  /* Sign the edited file, in the form's own field and visibly. */
  npdf_writer *_Owned _Nullable s = npdf_writer_create();
  if (s && out) {
    CHECK(npdf_writer_load_existing_password(s, npdf_bytes_view(out, size), size, "own"));
    npdf_signature_options o = {0};
    o.field_name = "sign here";
    o.reason = "Clandestine reason";
    o.signing_time = "D:20260102030405Z";
    uint8_t *__single _Owned _Nullable sealed = NULL;
    size_t sealed_size = 0;
    CHECK(npdf_writer_sign_pkcs12(s, &o, p12, p12_size, "test", &sealed, &sealed_size) ==
          NPDF_SIGN_OK);
    if (sealed) {
      const uint8_t *__bidi_indexable v = npdf_bytes_view(sealed, sealed_size);
      size_t br[4] = {0, 0, 0, 0};
      CHECK(byte_range(v, sealed_size, br) && br[2] + br[3] == sealed_size);
      int valid = verifies(v, sealed_size, br);
      CHECK(valid);
      check_result(name, v, sealed_size);
      char file[64];
      snprintf(file, sizeof(file), "%s-signed", name);
      save(dir, file, v, sealed_size);
      check_unlocked(name, v, sealed_size);
    }
    free(sealed);
  }
  if (s) npdf_writer_destroy(s);
  free(out);
  free(_Take(pdf.data));
}

int main(int argc, char **argv) {
  const char *__null_terminated name = "fixtures";
  npdf_font_blob font = {0}, p12 = {0};
  CHECK(read_file("fonts/noto-sans-jp/NotoSansJP-Regular.otf", &font));
  CHECK(read_file("tests/fixtures/forms/signer.p12", &p12));
  const char *_Nullable dir = argc > 1 ? argv[1] : NULL;
  if (font.data && p12.data) {
    check_file("rc4-40-r2", font.data, font.size, p12.data, p12.size, dir);
    check_file("rc4-128-r3", font.data, font.size, p12.data, p12.size, dir);
    check_file("aes-128-r4", font.data, font.size, p12.data, p12.size, dir);
    check_file("aes-256-r6", font.data, font.size, p12.data, p12.size, dir);
  }
  free(_Take(font.data));
  free(_Take(p12.data));
  if (failures) return 1;
  printf("encrypted edit: OK\n");
  return 0;
}
