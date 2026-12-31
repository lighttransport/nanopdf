/* SPDX-License-Identifier: Apache-2.0
 * fuzz_jpeg.c — libFuzzer harness for the owned JPEG (DCTDecode) decoder,
 * at full size and at the 1/2 and 1/8 DCT-domain reductions.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-jpeg.h"

#if defined(__has_feature)
#if __has_feature(coverage_sanitizer) /* a fuzz build, not the replay tests */
#define SKIP_SLOW_PICTURES 1
#endif
#endif

#ifdef SKIP_SLOW_PICTURES
/* A few KB may stand for a picture of many megapixels, which the instrumented
 * build cannot draw in time. Those above the decoder's limit of 2^30 samples
 * are kept: it must refuse them. */
static int slow_picture(const uint8_t *__counted_by(size) data, size_t size) {
  for (size_t i = 0; i + 10 <= size; ++i) {
    if (data[i] != 0xff || data[i + 1] < 0xc0 || data[i + 1] > 0xc2) continue;
    uint64_t pixels = (uint64_t)(data[i + 5] << 8 | data[i + 6]) *
                      (uint64_t)(data[i + 7] << 8 | data[i + 8]);
    if (pixels > (1u << 22) && pixels * data[i + 9] <= (1u << 30)) return 1;
  }
  return 0;
}
#endif

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  if (size == 0) return 0;
#ifdef SKIP_SLOW_PICTURES
  if (slow_picture(data, size)) return 0;
#endif
  static const int kReductions[3] = {1, 2, 8};
  for (int i = 0; i < 3; i++) {
    size_t n = 0;
    int w = 0, h = 0, c = 0;
    uint8_t *_Owned _Nullable px = npdf_jpeg_decode(data, size, kReductions[i], &n, &w, &h, &c);
    if (px) free(_Take(px));
  }
  return 0;
}
