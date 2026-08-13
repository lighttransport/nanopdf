/* SPDX-License-Identifier: Apache-2.0
 * npdf-flate.c — FlateDecode (zlib) decompression glue using miniz
 */
#include "npdf-flate.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"
#include "miniz.h"

#define NPDF_FLATE_MAX_DECODED_SIZE (256 * 1024 * 1024)

int npdf_flate_inflate(const uint8_t *data, size_t size, uint8_t **out,
                       size_t *out_size) {
  if (!data || !out || !out_size) {
    return 0;
  }
  *out = NULL;
  *out_size = 0;

  if (size == 0) {
    return 0;
  }

  /* One-shot mz_uncompress with a growing destination buffer. */
  size_t capacity;
  if (!npdf_size_mul(size, 2, &capacity)) {
    return 0;
  }
  if (capacity < 4096) {
    capacity = 4096;
  }
  if (capacity > NPDF_FLATE_MAX_DECODED_SIZE) {
    capacity = NPDF_FLATE_MAX_DECODED_SIZE;
  }

  for (;;) {
    uint8_t *buffer = (uint8_t *)malloc(capacity);
    if (!buffer) {
      return 0;
    }
    mz_ulong dest_len = (mz_ulong)capacity;
    int rc = mz_uncompress(buffer, &dest_len, data, (mz_ulong)size);
    if (rc == MZ_OK) {
      *out = buffer;
      *out_size = (size_t)dest_len;
      return 1;
    }
    free(buffer);
    if (rc != MZ_BUF_ERROR || capacity >= NPDF_FLATE_MAX_DECODED_SIZE) {
      return 0;
    }
    capacity *= 2;
    if (capacity > NPDF_FLATE_MAX_DECODED_SIZE) {
      capacity = NPDF_FLATE_MAX_DECODED_SIZE;
    }
  }
}
