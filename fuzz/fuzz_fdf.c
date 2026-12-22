/* SPDX-License-Identifier: Apache-2.0
 * fuzz_fdf.c — libFuzzer harness for FDF import: the input fills a small form
 * with fields a, b, c and d.e, and the result is opened and exported again.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-document.h"
#include "npdf-forms.h"

static const uint8_t kForm[] =
    "%PDF-1.7\n"
    "1 0 obj\n"
    "<</Type/Catalog/Pages 2 0 R/AcroForm<</Fields[4 0 R 5 0 R 6 0 R 7 0 R]>>>>\n"
    "endobj\n"
    "2 0 obj\n"
    "<</Type/Pages/Kids[3 0 R]/Count 1/MediaBox[0 0 99 99]>>\n"
    "endobj\n"
    "3 0 obj\n"
    "<</Type/Page/Parent 2 0 R>>\n"
    "endobj\n"
    "4 0 obj\n"
    "<</FT/Tx/T(a)/RV(x)>>\n"
    "endobj\n"
    "5 0 obj\n"
    "<</FT/Ch/T(b)/I[0]>>\n"
    "endobj\n"
    "6 0 obj\n"
    "<</FT/Btn/T(c)/V/Off>>\n"
    "endobj\n"
    "7 0 obj\n"
    "<</T(d)/Kids[8 0 R]>>\n"
    "endobj\n"
    "8 0 obj\n"
    "<</Parent 7 0 R/FT/Tx/T(e)>>\n"
    "endobj\n"
    "xref\n"
    "0 9\n"
    "0000000000 65535 f \n"
    "0000000009 00000 n \n"
    "0000000099 00000 n \n"
    "0000000170 00000 n \n"
    "0000000213 00000 n \n"
    "0000000250 00000 n \n"
    "0000000286 00000 n \n"
    "0000000324 00000 n \n"
    "0000000361 00000 n \n"
    "trailer\n"
    "<</Size 9/Root 1 0 R>>\n"
    "startxref\n"
    "405\n"
    "%%EOF\n";

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (!w) return 0;
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t out_size = 0;
  if (npdf_writer_load_existing(w, kForm, sizeof(kForm) - 1) &&
      npdf_writer_import_fdf(w, data, size, NULL, NULL))
    npdf_writer_write_incremental(w, &out, &out_size);
  npdf_writer_destroy(w);
  if (out) {
    npdf_document_out opened = {0};
    /* What the library writes must open. */
    if (!npdf_document_open(npdf_bytes_view(out, out_size), out_size, &opened)) abort();
    npdf_document *_Owned _Nullable doc = _Take(opened.doc);
    if (doc) {
      free(npdf_document_export_fdf(doc, NULL));
      npdf_document_close(doc);
    }
  }
  free(out);
  return 0;
}
