/* SPDX-License-Identifier: Apache-2.0
 * fuzz_jpx.c — libFuzzer harness for the JPX (JPEG 2000) decoder. The input
 * is a JP2 file or a raw J2K codestream, as in a JPXDecode stream.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-jpx-api.h"

/* Ownership contract for the host-compiled codec: the result is freed here. */
__unsafe static void fuzz_jpx_once(const uint8_t *__counted_by(size) data, size_t size) {
  size_t out_size = 0;
  int w = 0, h = 0, channels = 0;
  uint8_t *_Owned _Nullable samples =
      npdf_jpx_decode_pdf(data, size, &out_size, &w, &h, &channels);
  free(samples);
}

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  if (size == 0) return 0;
  fuzz_jpx_once(data, size);
  return 0;
}
