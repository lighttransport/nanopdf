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
  char path[128];
  snprintf(path, sizeof(path), "%s.pdf", name);
  if (!read_file(path, &file) || !file.data) {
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

/* The start of a year, in seconds since 1970. */
static int64_t year(int y) {
  int64_t days = 0;
  for (int i = 1970; i < y; ++i) days += i % 4 == 0 && (i % 100 != 0 || i % 400 == 0) ? 366 : 365;
  return days * 86400;
}

/* Trust in the first signature of a file in year `now`; `proven` is whether the time of
 * signing is. The signer's certificate ends in 2030, one timestamp's in 2035. */
static void check_trust(const char *__null_terminated name, const char *__null_terminated root,
                        int now, int with_all, int trusted, int proven,
                        const char *__null_terminated reason,
                        const char *__null_terminated timestamp_reason) {
  file_blob file = {0}, roots = {0};
  char path[128];
  snprintf(path, sizeof(path), "signatures/%s.pdf", name);
  int ok = read_file(path, &file);
  snprintf(path, sizeof(path), "signatures/%s.pem", root);
  ok = read_file(path, &roots) && ok;
  if (ok && file.data && roots.data) {
    npdf_signature_range all[4] = {0};
    size_t count = 0;
    const uint8_t *__bidi_indexable d = file.data;
    for (size_t at = 0; at < file.size && count < 4;) {
      if (!find_range(d + at, file.size - at, all[count].byte_range)) break;
      at = all[count].byte_range[2]; /* the next one comes after its signature */
      ++count;
    }
    /* Order does not matter. */
    if (count == 2) {
      npdf_signature_range swap = all[0];
      all[0] = all[1];
      all[1] = swap;
    }
    size_t first[4] = {0, 0, 0, 0};
    find_range(d, file.size, first);
    npdf_signature_trust got;
    int result = npdf_signature_check_trust(d, file.size, first, all, with_all ? count : 0,
                                            roots.data, roots.size, year(now), &got);
    if (result != trusted || got.trusted != trusted || got.proven != proven || !got.checked ||
        strcmp(got.reason, reason) != 0 || strcmp(got.timestamp_reason, timestamp_reason) != 0 ||
        (trusted && strcmp(got.root, "Test Root") != 0) ||
        (proven ? got.time < year(2026) || got.time >= year(2030) : got.time != year(now))) {
      printf("trust %s in %d: %d proven %d at %lld \"%s\" \"%s\" \"%s\"\n", name, now, result,
             got.proven, (long long)got.time, got.root, got.reason, got.timestamp_reason);
      failures++;
    }
  } else {
    failures++;
  }
  free(_Take(file.data));
  free(_Take(roots.data));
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

#define EXPIRED "certificate expired or not yet valid"
#define NO_CHAIN "unable to build chain to a trusted root"
  check_trust("trust-no-timestamp", "trust-root", 2029, 1, 1, 0, "", "");
  check_trust("trust-no-timestamp", "trust-root", 2031, 1, 0, 0, EXPIRED, "");
  check_trust("trust-timestamp", "trust-root", 2029, 1, 1, 1, "", "");
  check_trust("trust-timestamp", "trust-root", 2031, 1, 1, 1, "", "");
  check_trust("trust-timestamp", "trust-root", 2036, 0, 1, 1, "", "");
  check_trust("trust-timestamp", "test-root", 2029, 1, 0, 0, NO_CHAIN, NO_CHAIN);
  /* The clock is behind the timestamp. */
  check_trust("trust-short-timestamp", "trust-root", 2026, 1, 1, 0, "",
              "the timestamp's time is not possible");
  /* The timestamp proves that the certificate had already ended. */
  check_trust("trust-expired-before", "trust-root", 2029, 1, 0, 1, EXPIRED, "");
  check_trust("trust-fake-timestamp", "trust-root", 2029, 1, 1, 0, "",
              "the timestamp's certificate is not meant for timestamps");
  check_trust("trust-fake-timestamp", "trust-root", 2031, 1, 0, 0, EXPIRED,
              "the timestamp's certificate is not meant for timestamps");
  /* The timestamp's certificate ends as well, unless a later one renews it. */
  check_trust("trust-short-timestamp", "trust-root", 2034, 1, 1, 1, "", "");
  check_trust("trust-short-timestamp", "trust-root", 2036, 1, 0, 0, EXPIRED, EXPIRED);
  check_trust("trust-renewed", "trust-root", 2036, 1, 1, 1, "", "");
  check_trust("trust-renewed", "trust-root", 2036, 0, 0, 0, EXPIRED, EXPIRED);
  check_trust("trust-later-timestamp", "trust-root", 2036, 1, 1, 1, "", "");
  check_trust("trust-later-timestamp", "trust-root", 2036, 0, 0, 0, EXPIRED, "");
  check_trust("trust-later-timestamp", "test-root", 2029, 1, 0, 0, NO_CHAIN, NO_CHAIN);
  /* Someone else's trusted certificate next to one's own. */
  check_trust("impostor", "test-root", 2029, 1, 0, 0, NO_CHAIN, "");
  if (failures) return 1;
  printf("signature checks: OK\n");
  return 0;
}
