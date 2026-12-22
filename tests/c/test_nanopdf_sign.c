/* SPDX-License-Identifier: Apache-2.0
 * test_nanopdf_sign.c — signature placeholder + CMS embedding (npdf-sign.h),
 * signed with ncrypto through sign_cms_helper.c.
 *
 * Fixtures (scripts/gen-forms-fixture.py):
 *   tests/fixtures/forms/form.pdf   AcroForm direct in the catalog
 *   tests/fixtures/forms/annots.pdf no AcroForm (one is created)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-forms.h"
#include "npdf-object.h"
#include "npdf-sign.h"
#include "sign_cms_helper.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                                 \
  } while (0)

static int read_file(const char *__null_terminated path, uint8_t *_Owned _Nullable *out,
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

/* Thin wrappers: the helper is host-compiled (no ownership contract). */
__unsafe static size_t cms_for(const uint8_t *pdf, size_t size, const size_t *__counted_by(4) br, uint8_t *out,
                               size_t cap) {
  return sign_helper_cms_pdf(pdf, size, br, out, cap);
}
__unsafe static int verify_pdf(const uint8_t *pdf, size_t size, const size_t *__counted_by(4) br) {
  return sign_helper_verify_pdf(pdf, size, br);
}
__unsafe static uint8_t *__bidi_indexable mut_view(uint8_t *p, size_t n) {
  return NPDF_VIEW(uint8_t *, p, n ? n : 1);
}

/* Sign `path` and check the result. */
static void run_case(const char *__null_terminated path, uint32_t expected_fields) {
  uint8_t *__single _Owned _Nullable data = NULL;
  size_t size = 0;
  int ok_read = read_file(path, &data, &size);
  if (!data) {
    fprintf(stderr, "cannot open %s\n", path);
    failures++;
    return;
  }
  CHECK(ok_read);
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (!w) {
    free(data);
    return;
  }
  CHECK(npdf_writer_load_existing(w, npdf_bytes_view(data, size), size));
  uint8_t *__single _Owned _Nullable pdf = NULL;
  size_t pdf_size = 0;
  size_t br[4] = {0, 0, 0, 0};
  CHECK(npdf_writer_prepare_signature(w, "Sig1", 0, "Approved", "Tokyo", "Tester",
                                      "D:20260101000000Z", 8192, &pdf, &pdf_size, br));
  npdf_writer_destroy(w);
  if (!pdf) {
    free(data);
    return;
  }
  const uint8_t *__bidi_indexable pv = npdf_bytes_view(pdf, pdf_size);
  CHECK(br[0] == 0 && br[1] > size && br[2] == br[1] + 2 + 2 * 8192 &&
        br[2] + br[3] == pdf_size);
  int prefix = pdf_size > size;
  const uint8_t *__bidi_indexable dv = npdf_bytes_view(data, size);
  for (size_t i = 0; prefix && i < size; i++) prefix = pv[i] == dv[i];
  CHECK(prefix); /* an incremental update */

  /* Sign the byte ranges (ncrypto, via the helper) and embed. */
  uint8_t *_Owned _Nullable cms = malloc(8192);
  if (cms) {
    size_t cms_len = 0;
    cms_len = cms_for(pdf, pdf_size, br, cms, 8192);
    CHECK(cms_len > 0);
    uint8_t *__bidi_indexable pm = mut_view(pdf, pdf_size);
    const uint8_t *__bidi_indexable cv = mut_view(cms, cms_len);
    CHECK(cms_len > 0 && npdf_signature_embed(pm, pdf_size, br, cv, cms_len));
    size_t wrong[4] = {0, br[1] + 1, br[2], br[3]};
    CHECK(!npdf_signature_embed(pm, pdf_size, wrong, cv, cms_len)); /* not a placeholder */
    /* Embedding left the signed ranges intact, so the CMS verifies. */
    int verified = 0;
    verified = verify_pdf(pdf, pdf_size, br);
    CHECK(verified);
    /* Any change inside a signed range breaks it. */
    pm[10] ^= 1;
    verified = verify_pdf(pdf, pdf_size, br);
    CHECK(!verified);
    pm[10] ^= 1;
    free(cms);
  }

  npdf_document_out opened = {0};
  CHECK(npdf_document_open(pv, pdf_size, &opened));
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (doc) {
    CHECK(npdf_document_form_field_count(doc) == expected_fields);
    npdf_form_field_info f;
    CHECK(npdf_document_get_form_field(doc, expected_fields - 1, &f));
    CHECK(strcmp(f.name, "Sig1") == 0 && strcmp(f.type, "Sig") == 0);
    npdf_document_close(doc);
  }

  /* The same field name again is refused. */
  npdf_writer *_Owned _Nullable w2 = npdf_writer_create();
  if (w2) {
    CHECK(npdf_writer_load_existing(w2, pv, pdf_size));
    uint8_t *__single _Owned _Nullable dup = NULL;
    size_t dup_size = 0;
    size_t br2[4] = {0, 0, 0, 0};
    CHECK(!npdf_writer_prepare_signature(w2, "Sig1", 0, NULL, NULL, NULL, NULL, 4096, &dup,
                                         &dup_size, br2));
    if (dup) free(_Take(dup));
    npdf_writer_destroy(w2);
  }
  free(_Take(pdf));
  free(data);
}

int main(void) {
  run_case("tests/fixtures/forms/form.pdf", 5);
  run_case("tests/fixtures/forms/annots.pdf", 1);
  printf("sign: %s\n", failures == 0 ? "OK" : "FAILED");
  return failures == 0 ? 0 : 1;
}
