/* SPDX-License-Identifier: Apache-2.0
 * Checking signatures: files signed by OpenSSL in different ways, and forgeries
 * (scripts/gen-signature-fixtures.py).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-sign-verify.h"

static _Thread_local int failures = 0;

#define GOOD NPDF_SIGNATURE_VALID
#define BAD NPDF_SIGNATURE_INVALID
#define UNKNOWN NPDF_SIGNATURE_UNKNOWN
#define CHANGED "the content was changed after signing"
#define OTHER_KEY "not signed with the key of the signer's certificate"

typedef struct {
  uint8_t *_Owned _Nullable __counted_by(size) data;
  size_t size;
} file_blob;

static int read_file(const char *__null_terminated name, file_blob *out) {
  char path[256];
  snprintf(path, sizeof(path), "tests/fixtures/%s.pdf", name);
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

static int noted(const char *__null_terminated notes, char what) {
  return strchr(notes, what) != NULL;
}

/* notes: a: added to, w: weak, t: is a timestamp, s: has a good one, x: has a bad one */
static void check_file(npdf_signature_check *got, const char *__null_terminated name,
                       npdf_signature_status want, const char *__null_terminated signer,
                       const char *__null_terminated key, const char *__null_terminated digest,
                       const char *__null_terminated notes,
                       const char *__null_terminated reason) {
  file_blob file = {0};
  size_t range[4] = {0, 0, 0, 0};
  if (!read_file(name, &file) || !file.data) {
    printf("%s: cannot be read\n", name);
    failures++;
    free(_Take(file.data));
    return;
  }
  const size_t size = file.size;
  uint8_t *__bidi_indexable d = file.data;
  if (!find_range(d, size, range)) failures++;
  npdf_signature_status status = npdf_signature_verify(d, size, range, got);
  if (status != want || strcmp(got->signer, signer) != 0 ||
      strcmp(got->key, key) != 0 || strcmp(got->digest, digest) != 0 ||
      strcmp(got->reason, reason) != 0 || got->covers_file == noted(notes, 'a') ||
      got->weak != noted(notes, 'w') || got->is_timestamp != noted(notes, 't') ||
      got->timestamp_valid != noted(notes, 's') ||
      (got->has_timestamp && !got->timestamp_valid) != noted(notes, 'x')) {
    printf("%s: %d \"%s\" \"%s\" \"%s\" \"%s\"\n", name, (int)status, got->signer, got->key,
           got->digest, got->reason);
    failures++;
  }
  if (status == NPDF_SIGNATURE_VALID) {
    if (!got->certificate_size || !got->content_unchanged || !got->key_matches) failures++;
    /* Any changed byte breaks it, in the text and in the signature's value. */
    const size_t places[3] = {20, range[1] - 20, range[2] + 5};
    for (int i = 0; i < 3; ++i) {
      d[places[i]] ^= 1;
      if (npdf_signature_verify(d, size, range, got) != NPDF_SIGNATURE_INVALID) {
        printf("%s: a change at %zu is not noticed\n", name, places[i]);
        failures++;
      }
      d[places[i]] ^= 1;
    }
  }
  /* Ranges that do not fit. */
  const size_t bad[5][4] = {{1, range[1], range[2], range[3]},
                            {0, size + 1, size + 2, 0},
                            {0, range[1], range[2], range[3] + 1},
                            {0, range[2], range[1], range[3]},
                            {0, range[1], range[2], (size_t)-1}};
  for (int i = 0; i < 5; ++i)
    if (npdf_signature_verify(d, size, bad[i], got) != NPDF_SIGNATURE_INVALID) {
      printf("%s: bad range %d accepted\n", name, i);
      failures++;
    }
  free(_Take(file.data));
}

int main(void) {
  npdf_signature_check *got = (npdf_signature_check *)malloc(sizeof(*got));
  if (!got) return 1;
  check_file(got, "signatures/rsa-sha1", GOOD, "RSA Signer", "RSA", "SHA-1", "w", "");
  check_file(got, "signatures/rsa-sha256", GOOD, "RSA Signer", "RSA", "SHA-256", "", "");
  check_file(got, "signatures/rsa-sha384", GOOD, "RSA Signer", "RSA", "SHA-384", "", "");
  check_file(got, "signatures/rsa-sha512-keyid", GOOD, "RSA Signer", "RSA", "SHA-512", "", "");
  check_file(got, "signatures/rsa-no-attributes", GOOD, "RSA Signer", "RSA", "SHA-256", "", "");
  check_file(got, "signatures/pss-sha256", GOOD, "RSA Signer", "RSA-PSS", "SHA-256", "", "");
  check_file(got, "signatures/pss-sha512", GOOD, "RSA Signer", "RSA-PSS", "SHA-512", "", "");
  check_file(got, "signatures/p256-sha256", GOOD, "P-256 Signer", "ECDSA", "SHA-256", "", "");
  check_file(got, "signatures/p384-sha384", GOOD, "P-384 Signer", "ECDSA", "SHA-384", "", "");
  check_file(got, "signatures/added-to", GOOD, "RSA Signer", "RSA", "SHA-256", "a", "");
  check_file(got, "signatures/timestamped", GOOD, "RSA Signer", "RSA", "SHA-256", "s", "");
  check_file(got, "signatures/timestamp-of-another", GOOD, "RSA Signer", "RSA", "SHA-256", "x", "");
  check_file(got, "signatures/document-timestamp", GOOD, "Test Timestamps", "RSA", "SHA-256", "t", "");
  check_file(got, "signature_sha512", GOOD, "Test Signer", "RSA", "SHA-512", "", "");
  check_file(got, "encryption/locked-signed-r6", GOOD, "\xe5\xb1\xb1\xe7\x94\xb0 \xe5\xa4\xaa\xe9\x83\x8e", "RSA", "SHA-256", "", "");
  check_file(got, "signatures/bad-content", BAD, "RSA Signer", "RSA", "SHA-256", "", CHANGED);
  check_file(got, "signatures/bad-content-no-attributes", BAD, "RSA Signer", "RSA", "SHA-256", "", "the content was changed or signed with another key");
  check_file(got, "signatures/bad-digest-replaced", BAD, "RSA Signer", "RSA", "SHA-256", "", OTHER_KEY);
  check_file(got, "signatures/bad-key", BAD, "RSA Signer", "RSA", "SHA-256", "", OTHER_KEY);
  check_file(got, "signatures/bad-document-timestamp", BAD, "Test Timestamps", "RSA", "SHA-256", "t", "the timestamp is for other content");
  check_file(got, "signatures/bad-gap", BAD, "", "", "", "a", "the unsigned part of the file holds more than the signature");
  check_file(got, "signatures/unsupported-p521", UNKNOWN, "P-521 Signer", "", "SHA-512", "", "key or signature algorithm not supported");
  check_file(got, "signatures/unsupported-no-certificate", UNKNOWN, "", "", "SHA-256", "", "the signer's certificate is not included");
  free(got);
  if (failures) return 1;
  printf("signature checks: OK\n");
  return 0;
}
