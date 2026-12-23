/* SPDX-License-Identifier: Apache-2.0
 * Collecting revocation data for a signature and storing it in the PDF, as an app would,
 * with files in place of a network (scripts/gen-signature-fixtures.py, "store").
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-dss.h"
#include "npdf-sign-verify.h"
#include "npdf-writer.h"

static _Thread_local int failures = 0;

#define CHECK(cond)                                              \
  do {                                                           \
    if (!(cond)) {                                               \
      printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond);  \
      failures++;                                                \
    }                                                            \
  } while (0)

#define IN_2029 INT64_C(1861920000)

typedef struct {
  uint8_t *_Owned _Nullable __counted_by(size) data;
  size_t size;
} file_blob;

static int read_file(const char *__null_terminated _Noescape name, file_blob *out) {
  char path[256];
  snprintf(path, sizeof(path), "tests/fixtures/%s", name);
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  const size_t cap = 1 << 20;
  uint8_t *_Owned _Nullable __bidi_indexable data = (uint8_t *)malloc(cap);
  size_t n = 0;
  if (data) n = fread(data, 1, cap, f);
  fclose(f);
  if (!data) return 0;
  free(_Take(out->data));
  out->data = _Take(data);
  out->size = n;
  return 1;
}

static int find_range(const uint8_t *__counted_by(size) d, size_t size, size_t range[4]) {
  static const char kKey[] = "/ByteRange";
  for (size_t i = 0; i + 100 < size; ++i) {
    if (npdf_memcmp_bytes(d + i, kKey, 10) != 0) continue;
    i += 10;
    for (int k = 0; k < 4; ++k) {
      while (i < size && (d[i] < '0' || d[i] > '9')) ++i;
      range[k] = 0;
      while (i < size && d[i] >= '0' && d[i] <= '9') range[k] = range[k] * 10 + (d[i++] - '0');
    }
    return 1;
  }
  return 0;
}

/* The answer from the "network", appended to `to`. The issuer comes in a bundle if the
 * lists are used. */
static int download(const npdf_signature_fetch *f, int with_ocsp, npdf_validation_data *to) {
  file_blob got = {0};
  int ok = 0;
  if (strcmp(f->url, "http://ca.test/middle.cer") == 0) {
    ok = f->kind == NPDF_FETCH_CERTIFICATE &&
         (with_ocsp ? read_file("signatures/store-middle-certificate.der", &got)
                    : read_file("signatures/store-middle.p7c", &got));
  } else if (strcmp(f->url, "http://ca.test/ocsp") == 0) {
    CHECK(f->body_size > 60 && f->body[0] == 0x30 && f->body[1] == f->body_size - 2);
    ok = with_ocsp && f->kind == NPDF_FETCH_OCSP &&
         read_file("signatures/store-middle-ocsp.der", &got);
  } else if (strcmp(f->url, "http://ca.test/middle.crl") == 0) {
    ok = !with_ocsp && f->kind == NPDF_FETCH_CRL &&
         read_file("signatures/store-middle-crl.der", &got);
  } else if (strcmp(f->url, "http://ca.test/root.crl") == 0) {
    ok = f->kind == NPDF_FETCH_CRL && read_file("signatures/store-root-crl.der", &got);
  } else {
    printf("unexpected address %s\n", f->url);
    failures++;
  }
  if (ok && got.data) ok = npdf_validation_data_add(to, got.data, got.size);
  free(_Take(got.data));
  return ok;
}

/* The stored data of a file, and whether its signature is then good for good. */
static void check_stored(const uint8_t *__counted_by(size) pdf, size_t size,
                         const char *__null_terminated password,
                         const uint8_t *__counted_by(roots_size) roots, size_t roots_size,
                         size_t items) {
  npdf_document_out opened = {0};
  npdf_validation_data stored = {0};
  npdf_document_open_password(pdf, size, password, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  CHECK(doc != NULL);
  if (doc) {
    CHECK(npdf_document_page_count(doc) > 0);
    CHECK(npdf_document_validation_data(doc, &stored) == items);
    npdf_document_close(doc);
  }
  if (roots_size) {
    size_t range[4] = {0, 0, 0, 0};
    CHECK(find_range(pdf, size, range));
    npdf_signature_trust trust;
    CHECK(npdf_signature_check_trust(pdf, size, range, NULL, 0, roots, roots_size, stored.data,
                                     stored.size, IN_2029, &trust) == 1);
    CHECK(trust.revocation == NPDF_REVOCATION_NONE && trust.proven);
    if (trust.reason[0] || trust.revocation_note[0])
      printf("\"%s\" \"%s\"\n", trust.reason, trust.revocation_note);
  }
  free(_Take(stored.data));
}

static void test_collect_and_store(int with_ocsp) {
  file_blob file = {0}, roots = {0};
  npdf_validation_data data = {0};
  size_t range[4] = {0, 0, 0, 0};
  if (!read_file("signatures/store.pdf", &file) || !file.data ||
      !read_file("signatures/store-root.pem", &roots) || !roots.data) {
    CHECK(!"fixtures");
    free(_Take(file.data));
    free(_Take(roots.data));
    return;
  }
  CHECK(find_range(file.data, file.size, range));
  npdf_signature_fetch asked[8];
  /* First only what leads to the signer's issuer is known, and the timestamp's list. */
  size_t n = npdf_signature_fetches(file.data, file.size, range, NULL, 0, roots.data, roots.size,
                                    NULL, 0, IN_2029, asked, 8);
  CHECK(n == 2 && asked[0].kind == NPDF_FETCH_CERTIFICATE && asked[1].kind == NPDF_FETCH_CRL);
  CHECK(npdf_signature_fetches(file.data, file.size, range, NULL, 0, roots.data, roots.size,
                               NULL, 0, IN_2029, asked, 1) == 1);
  int rounds = 0;
  while (n && rounds < 5) {
    ++rounds;
    for (size_t i = 0; i < n; ++i) download(&asked[i], with_ocsp, &data);
    n = npdf_signature_fetches(file.data, file.size, range, NULL, 0, roots.data, roots.size,
                               data.data, data.size, IN_2029, asked, 8);
  }
  CHECK(n == 0 && rounds == 2);

  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t out_size = 0, added = 0;
  if (w && data.data) {
    CHECK(npdf_writer_load_existing(w, file.data, file.size));
    CHECK(npdf_writer_add_validation_data(w, data.data, data.size, &added) && added == 3);
    /* The same again, before it is written. */
    CHECK(npdf_writer_add_validation_data(w, data.data, data.size, &added) && added == 0);
    CHECK(npdf_writer_write_incremental(w, &out, &out_size));
  }
  if (w) npdf_writer_destroy(w);
  if (out) {
    const uint8_t *__bidi_indexable o = npdf_bytes_view(out, out_size);
    CHECK(out_size > file.size && npdf_memcmp_bytes(o, file.data, file.size) == 0);
    npdf_signature_check *check = (npdf_signature_check *)malloc(sizeof(*check));
    if (check) CHECK(npdf_signature_verify(o, out_size, range, check) == NPDF_SIGNATURE_VALID);
    free(check);
    check_stored(o, out_size, "", roots.data, roots.size, 3);
    /* More in another update: what is there stays. */
    file_blob more = {0};
    npdf_writer *_Owned _Nullable again = npdf_writer_create();
    uint8_t *__single _Owned _Nullable last = NULL;
    size_t last_size = 0;
    CHECK(read_file("signatures/crl-good.der", &more));
    if (again && more.data) {
      CHECK(npdf_writer_load_existing(again, o, out_size));
      CHECK(npdf_writer_add_validation_data(again, more.data, more.size, &added) && added == 1);
      CHECK(npdf_writer_write_incremental(again, &last, &last_size));
    }
    if (again) npdf_writer_destroy(again);
    if (last) check_stored(npdf_bytes_view(last, last_size), last_size, "", roots.data,
                           roots.size, 4);
    free(_Take(last));
    free(_Take(more.data));
  }
  free(_Take(out));
  free(_Take(data.data));
  free(_Take(file.data));
  free(_Take(roots.data));
}

/* Only the three kinds of answers are taken. */
static void test_refused(void) {
  static const uint8_t kPage[] = "<html>not found</html>";
  static const uint8_t kError[] = {0x30, 3, 0x0A, 1, 6}; /* OCSP: unauthorized */
  static const uint8_t kEmpty[] = {0x30, 0};
  npdf_validation_data data = {0};
  CHECK(!npdf_validation_data_add(&data, kPage, sizeof(kPage) - 1));
  CHECK(!npdf_validation_data_add(&data, kError, sizeof(kError)));
  CHECK(!npdf_validation_data_add(&data, kEmpty, sizeof(kEmpty)));
  CHECK(!npdf_validation_data_add(&data, kEmpty, 0));
  file_blob list = {0};
  CHECK(read_file("signatures/crl-good.der", &list));
  if (list.data) {
    CHECK(!npdf_validation_data_add(&data, list.data, list.size - 1)); /* cut off */
    CHECK(data.size == 0);
    CHECK(npdf_validation_data_add(&data, list.data, list.size) && data.size == list.size);
  }
  free(_Take(list.data));
  free(_Take(data.data));
}

/* Bundles give the same as the files that are in them. */
static void test_bundles(void) {
  npdf_validation_data data = {0}, parts = {0};
  file_blob all = {0}, one = {0};
  CHECK(read_file("signatures/store-all-ber.p7c", &all));
  if (read_file("signatures/store-middle-certificate.der", &one) && one.data)
    CHECK(npdf_validation_data_add(&parts, one.data, one.size));
  if (read_file("signatures/store-root-crl.der", &one) && one.data)
    CHECK(npdf_validation_data_add(&parts, one.data, one.size));
  if (read_file("signatures/store-middle-crl.der", &one) && one.data)
    CHECK(npdf_validation_data_add(&parts, one.data, one.size));
  if (all.data) {
    CHECK(npdf_validation_data_add(&data, all.data, all.size));
    CHECK(data.data && parts.data && data.size == parts.size &&
          npdf_memcmp_bytes(data.data, parts.data, data.size) == 0);
    data.size = 0;
    for (size_t n = 0; n < all.size; ++n) /* cut off */
      if (npdf_validation_data_add(&data, all.data, n)) CHECK(!"cut off");
    CHECK(data.size == 0);
  }
  /* A signature without certificates is no answer. */
  static const uint8_t kNone[] = {0x30, 23,   6,    9, 0x2A, 0x86, 0x48, 0x86, 0xF7,
                                  0x0D, 1,    7,    2, 0xA0, 10,   0x30, 8,    2,
                                  1,    1,    0x31, 0, 0xA0, 1,    0};
  CHECK(!npdf_validation_data_add(&data, kNone, sizeof(kNone)) && data.size == 0);
  free(_Take(all.data));
  free(_Take(one.data));
  free(_Take(parts.data));
  free(_Take(data.data));
}

/* In a locked file that is signed, the stored data is locked as well. */
static void test_locked(void) {
  file_blob file = {0}, list = {0};
  CHECK(read_file("encryption/locked-signed-r6.pdf", &file));
  CHECK(read_file("signatures/crl-good.der", &list));
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t out_size = 0, added = 0;
  if (w && file.data && list.data) {
    CHECK(npdf_writer_load_existing_password(w, file.data, file.size, "usr"));
    CHECK(npdf_writer_add_validation_data(w, list.data, list.size, &added) && added == 1);
    CHECK(npdf_writer_write_incremental(w, &out, &out_size));
  }
  if (w) npdf_writer_destroy(w);
  if (out) {
    static const uint8_t kNone[1] = {0};
    check_stored(npdf_bytes_view(out, out_size), out_size, "usr", kNone, 0, 1);
  }
  free(_Take(out));
  free(_Take(list.data));
  free(_Take(file.data));
}

int main(void) {
  test_collect_and_store(1);
  test_collect_and_store(0);
  test_refused();
  test_bundles();
  test_locked();
  if (failures) return 1;
  printf("validation data: OK\n");
  return 0;
}
