/* SPDX-License-Identifier: Apache-2.0
 * fuzz_jpeg.c — libFuzzer harness for the owned JPEG (DCTDecode) decoder,
 * at full size and at the 1/2 and 1/8 DCT-domain reductions.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-jpeg.h"

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  if (size == 0) return 0;
  static const int kReductions[3] = {1, 2, 8};
  for (int i = 0; i < 3; i++) {
    size_t n = 0;
    int w = 0, h = 0, c = 0;
    uint8_t *_Owned _Nullable px = npdf_jpeg_decode(data, size, kReductions[i], &n, &w, &h, &c);
    if (px) free(_Take(px));
  }
  return 0;
}
