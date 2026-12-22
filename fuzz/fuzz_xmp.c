/* SPDX-License-Identifier: Apache-2.0
 * fuzz_xmp.c — libFuzzer harness for XMP: what is read must be written so that
 * it reads the same again.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-xmp.h"

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  npdf_xmp first = {0}, second = {0};
  if (npdf_xmp_parse(data, size, &first)) {
    char *_Nullable _Owned __null_terminated text = npdf_xmp_build(&first);
    if (text) {
      size_t n = strlen(text);
      if (!npdf_xmp_parse(npdf_bytes_view(__null_terminated_to_indexable(text), n), n, &second))
        abort();
      if (first.pdfa_part != second.pdfa_part) abort();
      const char *_Nullable __null_terminated a = first.producer;
      const char *_Nullable __null_terminated b = second.producer;
      if (a && a[0] && (!b || strcmp(a, b) != 0)) abort();
    }
    free(text);
  }
  npdf_xmp_destroy(&second);
  npdf_xmp_destroy(&first);
  return 0;
}
