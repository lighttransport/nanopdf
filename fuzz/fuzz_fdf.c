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
    "<</Type/Page/Parent 2 0 R/Annots[4 0 R 5 0 R 6 0 R 8 0 R 9 0 R]>>\n"
    "endobj\n"
    "4 0 obj\n"
    "<</FT/Tx/T(a)/RV(x)/Subtype/Widget/Rect[1 1 60 14]/DA(/F 9 Tf 1 0 0 rg)>>\n"
    "endobj\n"
    "5 0 obj\n"
    "<</FT/Ch/T(b)/I[0]/Opt[(x)[(y)(z)]]/Subtype/Widget/Rect[1 20 60 50]>>\n"
    "endobj\n"
    "6 0 obj\n"
    "<</FT/Btn/T(c)/V/Off/Subtype/Widget/Rect[1 60 9 68]>>\n"
    "endobj\n"
    "7 0 obj\n"
    "<</T(d)/Kids[10 0 R]>>\n"
    "endobj\n"
    "8 0 obj\n"
    "<</Parent 10 0 R/Subtype/Widget/Rect[70 1 90 60]/MK<</R 90/BC[0]>>>>\n"
    "endobj\n"
    "9 0 obj\n"
    "<</Parent 10 0 R/Subtype/Widget/Rect[60 70 98 98]/Q 1>>\n"
    "endobj\n"
    "10 0 obj\n"
    "<</Parent 7 0 R/FT/Tx/Ff 4096/T(e)/Kids[8 0 R 9 0 R]>>\n"
    "endobj\n"
    "xref\n"
    "0 11\n"
    "0000000000 65535 f \n"
    "0000000009 00000 n \n"
    "0000000099 00000 n \n"
    "0000000170 00000 n \n"
    "0000000251 00000 n \n"
    "0000000340 00000 n \n"
    "0000000425 00000 n \n"
    "0000000494 00000 n \n"
    "0000000532 00000 n \n"
    "0000000616 00000 n \n"
    "0000000687 00000 n \n"
    "trailer\n"
    "<</Size 11/Root 1 0 R>>\n"
    "startxref\n"
    "758\n"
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
