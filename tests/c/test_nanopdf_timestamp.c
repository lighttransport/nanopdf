/* SPDX-License-Identifier: Apache-2.0
 * Timestamps for a whole document and in a signature, with a function in place of the authority
 * (sign_cms_helper.c).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-dss.h"
#include "npdf-forms.h"
#include "npdf-sign-pkcs12.h"
#include "npdf-sign-verify.h"
#include "npdf-timestamp.h"
#include "sign_cms_helper.h"

static _Thread_local int failures = 0;

#define CHECK(cond)                                              \
  do {                                                           \
    if (!(cond)) {                                               \
      printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #cond);  \
      failures++;                                                \
    }                                                            \
  } while (0)

#define NONCE UINT64_C(0xF123456789ABCDEF)
#define MID_2035 INT64_C(2067000000)
#define IN_2028 INT64_C(1830297600) /* 2028-01-01 */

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

static void take_output(file_blob *to, const uint8_t *__counted_by(size) from, size_t size) {
  uint8_t *_Owned _Nullable __bidi_indexable data = (uint8_t *)malloc(size);
  if (!data) return;
  npdf_memcpy_bytes(data, from, size);
  free(_Take(to->data));
  to->data = _Take(data);
  to->size = size;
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

/* The authority. */
__unsafe static size_t answer(const uint8_t *__counted_by(size) request, size_t size,
                              const char *__null_terminated when,
                              uint8_t *__counted_by(cap) out, size_t cap) {
  return sign_helper_timestamp(request, size, when, out, cap);
}
__unsafe static size_t authority_root(uint8_t *__counted_by(cap) out, size_t cap) {
  return sign_helper_root(out, cap);
}

/* Prepare `file` for a timestamp, after storing `stored`, if given. */
static int prepare(file_blob *file, const char *__null_terminated password,
                   const npdf_validation_data *_Nullable stored, size_t capacity,
                   size_t range[4]) {
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t size = 0;
  int ok = 0;
  if (w) {
    ok = file->data && npdf_writer_load_existing_password(w, file->data, file->size, password);
    if (ok && stored && stored->data)
      ok = npdf_writer_add_validation_data(w, stored->data, stored->size, NULL);
    ok = ok && npdf_writer_prepare_timestamp(w, capacity, &out, &size, range);
    npdf_writer_destroy(w);
  }
  if (out) {
    if (ok) take_output(file, npdf_bytes_view(out, size), size);
  }
  free(_Take(out));
  return ok;
}

static int stamp(file_blob *file, const char *__null_terminated password,
                 const npdf_validation_data *_Nullable stored,
                 const char *__null_terminated when, size_t range[4]) {
  uint8_t request[128], response[8192];
  if (!prepare(file, password, stored, 0, range) || !file->data) return 0;
  const size_t n = npdf_timestamp_request(file->data, file->size, range, NONCE, request, 128);
  const size_t got = n ? answer(request, n, when, response, sizeof(response)) : 0;
  return got && npdf_timestamp_embed(file->data, file->size, range, response, got, NONCE) ==
                    NPDF_TIMESTAMP_OK;
}

static int is_good_timestamp(const file_blob *file, const size_t range[4],
                             const char *__null_terminated when, int covers_file) {
  npdf_signature_check *check = (npdf_signature_check *)malloc(sizeof(*check));
  if (!check) return 0;
  int ok = file->data &&
           npdf_signature_verify(file->data, file->size, range, check) == NPDF_SIGNATURE_VALID &&
           check->is_timestamp && check->covers_file == covers_file &&
           strcmp(check->signing_time, when) == 0 &&
           strcmp(check->signer, "nanopdf test timestamps") == 0;
  free(check);
  return ok;
}

/* A signature from before 2030 with revocation data from 2028, looked at in 2035: only the
 * timestamp from 2028 shows that all was good. */
static void test_long_term(void) {
  file_blob file = {0}, part = {0}, roots = {0};
  npdf_validation_data data = {0};
  size_t range[4] = {0, 0, 0, 0};
  uint8_t root[4096];
  CHECK(read_file("signatures/store.pdf", &file) && read_file("signatures/store-root.pem", &roots));
  if (read_file("signatures/store-middle-certificate.der", &part) && part.data)
    CHECK(npdf_validation_data_add(&data, part.data, part.size));
  if (read_file("signatures/store-middle-crl.der", &part) && part.data)
    CHECK(npdf_validation_data_add(&data, part.data, part.size));
  if (read_file("signatures/store-root-crl.der", &part) && part.data)
    CHECK(npdf_validation_data_add(&data, part.data, part.size));
  const size_t root_size = authority_root(root, sizeof(root));
  uint8_t *_Owned _Nullable __bidi_indexable both = (uint8_t *)malloc(roots.size + root_size);
  if (both && roots.data && file.data && data.data) {
    npdf_memcpy_bytes(both, roots.data, roots.size);
    npdf_memcpy_bytes(both + roots.size, root, root_size);
    npdf_signature_range all[3] = {0};
    CHECK(find_range(file.data, file.size, all[0].byte_range));
    CHECK(stamp(&file, "", &data, "20280101000000Z", range));
    for (int i = 0; i < 4; ++i) all[1].byte_range[i] = range[i];
    CHECK(is_good_timestamp(&file, range, "20280101000000Z", 1));

    npdf_signature_trust trust;
    const size_t both_size = roots.size + root_size;
    CHECK(npdf_signature_check_trust(file.data, file.size, all[0].byte_range, all, 2, both,
                                     both_size, data.data, data.size, MID_2035, &trust) == 1);
    CHECK(trust.proven && trust.time < IN_2028);
    /* Nothing is stored about the new timestamp itself. */
    CHECK(strcmp(trust.revocation_note, "no current information about the certificate of "
                                        "nanopdf test timestamps") == 0);
    /* Without it, the data about the older timestamp is out of date. */
    npdf_signature_check_trust(file.data, file.size, all[0].byte_range, all, 1, both, both_size,
                               data.data, data.size, MID_2035, &trust);
    CHECK(strcmp(trust.revocation_note,
                 "no current information about the certificate of Test Timestamps") == 0);

    /* A second one covers the first. */
    size_t next[4] = {0, 0, 0, 0};
    CHECK(stamp(&file, "", NULL, "20340101000000Z", next));
    CHECK(is_good_timestamp(&file, next, "20340101000000Z", 1));
    CHECK(is_good_timestamp(&file, range, "20280101000000Z", 0));
    npdf_document_out opened = {0};
    npdf_document_open(file.data, file.size, &opened);
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    CHECK(doc != NULL);
    if (doc) {
      int found = 0;
      for (uint32_t i = 0; i < npdf_document_form_field_count(doc); ++i) {
        npdf_form_field_info f;
        if (!npdf_document_get_form_field(doc, i, &f)) continue;
        if (!strcmp(f.name, "Timestamp1")) found |= 1;
        if (!strcmp(f.name, "Timestamp2")) found |= 2;
      }
      CHECK(found == 3 && npdf_document_form_field_count(doc) == 3);
      npdf_document_close(doc);
    }
  } else {
    CHECK(!"fixtures");
  }
  free(both);
  free(_Take(data.data));
  free(_Take(part.data));
  free(_Take(roots.data));
  free(_Take(file.data));
}

/* Answers that must not get into the file. */
static void test_refused(void) {
  file_blob file = {0};
  size_t range[4] = {0, 0, 0, 0};
  uint8_t request[128], response[8192];
  CHECK(read_file("encryption/plain.pdf", &file) && prepare(&file, "", NULL, 0, range));
  if (file.data) {
    uint8_t *__bidi_indexable pdf = file.data;
    const size_t size = file.size;
    CHECK(npdf_timestamp_request(pdf, size, range, NONCE, request, 20) == 0);
    size_t n = npdf_timestamp_request(pdf, size, range, 5, request, 128);
    size_t got = answer(request, n, "20280101000000Z", response, sizeof(response));
    CHECK(n && got);
    /* For another nonce, cut off, changed, not an answer. */
    CHECK(npdf_timestamp_embed(pdf, size, range, response, got, NONCE) == NPDF_TIMESTAMP_BAD);
    CHECK(npdf_timestamp_embed(pdf, size, range, response, got - 1, 5) == NPDF_TIMESTAMP_BAD);
    response[got - 5] ^= 1;
    CHECK(npdf_timestamp_embed(pdf, size, range, response, got, 5) == NPDF_TIMESTAMP_BAD);
    response[got - 5] ^= 1;
    static const uint8_t kPage[] = "<html>busy</html>";
    static const uint8_t kNo[] = {0x30, 5, 0x30, 3, 2, 1, 2};
    CHECK(npdf_timestamp_embed(pdf, size, range, kPage, sizeof(kPage), 0) == NPDF_TIMESTAMP_BAD);
    CHECK(npdf_timestamp_embed(pdf, size, range, kNo, sizeof(kNo), 0) == NPDF_TIMESTAMP_REFUSED);
    /* For another document. */
    pdf[20] ^= 1;
    CHECK(npdf_timestamp_embed(pdf, size, range, response, got, 5) == NPDF_TIMESTAMP_BAD);
    pdf[20] ^= 1;
    /* After all that, the place is still free. */
    CHECK(npdf_timestamp_embed(pdf, size, range, response, got, 5) == NPDF_TIMESTAMP_OK);
    CHECK(npdf_timestamp_embed(pdf, size, range, response, got, 5) == NPDF_TIMESTAMP_ERROR);
  }
  /* Too little room. */
  CHECK(read_file("encryption/plain.pdf", &file) && prepare(&file, "", NULL, 100, range));
  if (file.data) {
    size_t n = npdf_timestamp_request(file.data, file.size, range, 0, request, 128);
    size_t got = answer(request, n, "20280101000000Z", response, sizeof(response));
    CHECK(npdf_timestamp_embed(file.data, file.size, range, response, got, 0) ==
          NPDF_TIMESTAMP_TOO_LARGE);
  }
  free(_Take(file.data));
}

/* A locked file that is signed: both stay good in the file as it is stored. */
static void test_locked(void) {
  file_blob file = {0};
  size_t first[4] = {0, 0, 0, 0}, range[4] = {0, 0, 0, 0};
  CHECK(read_file("encryption/locked-signed-r6.pdf", &file));
  if (file.data) CHECK(find_range(file.data, file.size, first));
  CHECK(stamp(&file, "usr", NULL, "20280101000000Z", range));
  CHECK(is_good_timestamp(&file, range, "20280101000000Z", 1));
  npdf_signature_check *check = (npdf_signature_check *)malloc(sizeof(*check));
  if (check && file.data)
    CHECK(npdf_signature_verify(file.data, file.size, first, check) == NPDF_SIGNATURE_VALID);
  free(check);
  free(_Take(file.data));
}

/* Sign with room for a timestamp in the signature. */
static int sign_file(file_blob *file, const char *__null_terminated password, size_t room,
                     size_t range[4]) {
  file_blob p12 = {0};
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t size = 0;
  int ok = read_file("forms/signer.p12", &p12);
  if (w) {
    ok = ok && file->data && p12.data &&
         npdf_writer_load_existing_password(w, file->data, file->size, password);
    npdf_signature_options o = {0};
    o.field_name = "Stamped";
    o.timestamp_capacity = room;
    if (ok && p12.data)
      ok = npdf_writer_sign_pkcs12(w, &o, p12.data, p12.size, "test", &out, &size) == NPDF_SIGN_OK;
    npdf_writer_destroy(w);
  }
  if (out) {
    if (ok) take_output(file, npdf_bytes_view(out, size), size);
  }
  free(_Take(out));
  free(_Take(p12.data));
  if (!ok || !file->data || !npdf_signature_last_range(file->data, file->size, range)) return 0;
  return range[2] + range[3] == file->size;
}

/* Is the signature valid, with a valid timestamp or none? */
static int check_signed(const file_blob *file, const size_t range[4], int stamped) {
  npdf_signature_check *check = (npdf_signature_check *)malloc(sizeof(*check));
  if (!check) return 0;
  int ok = file->data &&
           npdf_signature_verify(file->data, file->size, range, check) == NPDF_SIGNATURE_VALID &&
           !check->is_timestamp && check->has_timestamp == stamped &&
           check->timestamp_valid == stamped;
  if (ok && stamped)
    ok = strcmp(check->timestamp_time, "20280101000000Z") == 0 &&
         strcmp(check->timestamp_authority, "nanopdf test timestamps") == 0;
  free(check);
  return ok;
}

static void test_in_signature(const char *__null_terminated _Noescape name,
                              const char *__null_terminated password) {
  file_blob file = {0}, before = {0};
  size_t range[4] = {0, 0, 0, 0};
  uint8_t request[128], response[8192];
  CHECK(read_file(name, &file) && sign_file(&file, password, 8192, range));
  CHECK(check_signed(&file, range, 0));
  if (file.data) {
    uint8_t *__bidi_indexable pdf = file.data;
    const size_t size = file.size;
    take_output(&before, pdf, size);
    size_t n = npdf_signature_timestamp_request(pdf, size, range, NONCE, request, 128);
    size_t got = n ? answer(request, n, "20280101000000Z", response, sizeof(response)) : 0;
    CHECK(got);
    /* Refused: another nonce, damaged, for the document instead of the signature. */
    CHECK(npdf_signature_timestamp_embed(pdf, size, range, response, got, 1) ==
          NPDF_TIMESTAMP_BAD);
    response[got - 5] ^= 1;
    CHECK(npdf_signature_timestamp_embed(pdf, size, range, response, got, NONCE) ==
          NPDF_TIMESTAMP_BAD);
    n = npdf_timestamp_request(pdf, size, range, NONCE, request, 128);
    got = answer(request, n, "20280101000000Z", response, sizeof(response));
    CHECK(npdf_signature_timestamp_embed(pdf, size, range, response, got, NONCE) ==
          NPDF_TIMESTAMP_BAD);
    CHECK(before.data && npdf_memcmp_bytes(pdf, before.data, size) == 0);

    n = npdf_signature_timestamp_request(pdf, size, range, NONCE, request, 128);
    got = answer(request, n, "20280101000000Z", response, sizeof(response));
    CHECK(npdf_signature_timestamp_embed(pdf, size, range, response, got, NONCE) ==
          NPDF_TIMESTAMP_OK);
    CHECK(check_signed(&file, range, 1));
    /* Only one. */
    CHECK(npdf_signature_timestamp_embed(pdf, size, range, response, got, NONCE) ==
          NPDF_TIMESTAMP_ERROR);
    CHECK(check_signed(&file, range, 1));
  }
  /* A timestamp for the whole document covers it, so nothing can be changed then. */
  size_t next[4] = {0, 0, 0, 0};
  CHECK(stamp(&file, password, NULL, "20340101000000Z", next));
  CHECK(is_good_timestamp(&file, next, "20340101000000Z", 1) && check_signed(&file, range, 1));
  if (file.data)
    CHECK(npdf_signature_timestamp_request(file.data, file.size, range, NONCE, request, 128) == 0);
  free(_Take(before.data));
  free(_Take(file.data));
}

static void test_no_room(void) {
  file_blob file = {0};
  size_t range[4] = {0, 0, 0, 0};
  uint8_t request[128], response[8192];
  CHECK(read_file("encryption/plain.pdf", &file) && sign_file(&file, "", 0, range));
  if (file.data) {
    size_t n = npdf_signature_timestamp_request(file.data, file.size, range, 0, request, 128);
    size_t got = n ? answer(request, n, "20280101000000Z", response, sizeof(response)) : 0;
    CHECK(got && npdf_signature_timestamp_embed(file.data, file.size, range, response, got, 0) ==
                     NPDF_TIMESTAMP_TOO_LARGE);
  }
  CHECK(check_signed(&file, range, 0));
  CHECK(!sign_file(&file, "", NPDF_SIGN_MAX_CONTENTS, range));
  free(_Take(file.data));
}

int main(void) {
  test_in_signature("encryption/plain.pdf", "");
  test_in_signature("encryption/locked-r6.pdf", "usr");
  test_no_room();
  test_long_term();
  test_refused();
  test_locked();
  if (failures) return 1;
  printf("timestamps: OK\n");
  return 0;
}
