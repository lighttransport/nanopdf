/* SPDX-License-Identifier: Apache-2.0
 * npdf-flate.c — FlateDecode (zlib) decompression glue using miniz
 */
#include "npdf-flate.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"
#if defined(NANOPDF_USE_LIBDEFLATE)
#include "libdeflate.h"
#endif
#if defined(NPDF_USE_SYSTEM_ZLIB)
#include <zlib.h>
#define mz_stream z_stream
#define mz_ulong uLong
#define mz_inflateInit inflateInit
#define mz_inflate inflate
#define mz_inflateEnd inflateEnd
#define MZ_OK Z_OK
#define MZ_BUF_ERROR Z_BUF_ERROR
#define MZ_STREAM_END Z_STREAM_END
#define MZ_NO_FLUSH Z_NO_FLUSH
#define MZ_FINISH Z_FINISH
#else
#include "miniz.h"
#endif

#define NPDF_FLATE_MAX_DECODED_SIZE (256 * 1024 * 1024)

struct npdf_flate_context {
#if defined(NANOPDF_USE_LIBDEFLATE)
  struct libdeflate_decompressor *decompressor;
#else
  int unused;
#endif
};

npdf_flate_context *npdf_flate_context_create(void) {
#if defined(NANOPDF_USE_LIBDEFLATE)
  npdf_flate_context *context =
      (npdf_flate_context *)calloc(1, sizeof(npdf_flate_context));
  if (!context) return NULL;
  context->decompressor = libdeflate_alloc_decompressor();
  if (!context->decompressor) {
    free(context);
    return NULL;
  }
  return context;
#else
  return NULL;
#endif
}

void npdf_flate_context_destroy(npdf_flate_context *context) {
  if (!context) return;
#if defined(NANOPDF_USE_LIBDEFLATE)
  libdeflate_free_decompressor(context->decompressor);
#endif
  free(context);
}

int npdf_flate_inflate_with_context_hint(npdf_flate_context *context,
                                         const uint8_t *data, size_t size,
                                         size_t expected_output_size,
                                         uint8_t **out, size_t *out_size) {
  if (!data || !out || !out_size) {
    return 0;
  }
  *out = NULL;
  *out_size = 0;

  if (size == 0) {
    return 0;
  }

  if (size > UINT_MAX) return 0;

  /* Grow a single streaming inflate operation. The former mz_uncompress loop
   * restarted decompression from byte zero whenever its output guess was too
   * small, which is especially costly for highly-compressed PDF streams. */
  size_t capacity;
  if (!npdf_size_mul(size, 2, &capacity)) {
    return 0;
  }
  /* Most PDF graphics exporters emit thousands of self-contained Form
   * streams around 90 compressed bytes / 100 decoded bytes. A 4 KiB minimum
   * makes every one churn a needlessly large allocator bucket. Keep a small
   * but useful floor for tiny streams; uncommon high-ratio data still follows
   * the same bounded growth loop. */
  size_t minimum_capacity = size < 256 ? 256 : 4096;
  if (capacity < minimum_capacity) {
    capacity = minimum_capacity;
  }
  if (capacity > NPDF_FLATE_MAX_DECODED_SIZE) {
    capacity = NPDF_FLATE_MAX_DECODED_SIZE;
  }
  /* Image dimensions and predictor parameters often describe the exact raw
   * byte count. Starting there avoids repeatedly rebuilding DEFLATE tables for
   * very small, highly-compressed masks. Treat it only as a bounded hint: an
   * underestimated stream still grows normally and an oversized value is
   * ignored rather than weakening the allocation cap. */
  if (expected_output_size > capacity &&
      expected_output_size <= NPDF_FLATE_MAX_DECODED_SIZE) {
    capacity = expected_output_size;
  }

  uint8_t *buffer = (uint8_t *)malloc(capacity);
  if (!buffer) return 0;

#if defined(NANOPDF_USE_LIBDEFLATE)
  /* Full-buffer decoding avoids the per-byte streaming state overhead on the
   * large content and image streams that dominate browser rasterization. Keep
   * the lenient streaming implementation below as a compatibility fallback. */
  struct libdeflate_decompressor *decompressor =
      context ? context->decompressor : libdeflate_alloc_decompressor();
  int owns_decompressor = context == NULL;
  if (decompressor) {
    for (;;) {
      size_t produced = 0;
      enum libdeflate_result rc = libdeflate_zlib_decompress(
          decompressor, data, size, buffer, capacity, &produced);
      if (rc == LIBDEFLATE_SUCCESS) {
        if (owns_decompressor) libdeflate_free_decompressor(decompressor);
        if (produced == 0) {
          free(buffer);
          buffer = (uint8_t *)malloc(1);
          if (!buffer) return 0;
        } else if (capacity - produced >= 1024 * 1024) {
          uint8_t *smaller = (uint8_t *)realloc(buffer, produced);
          if (smaller) buffer = smaller;
        }
        *out = buffer;
        *out_size = produced;
        return 1;
      }
      if (rc != LIBDEFLATE_INSUFFICIENT_SPACE ||
          capacity >= NPDF_FLATE_MAX_DECODED_SIZE) {
        break;
      }
      size_t grown = capacity * 2;
      if (grown > NPDF_FLATE_MAX_DECODED_SIZE) {
        grown = NPDF_FLATE_MAX_DECODED_SIZE;
      }
      uint8_t *replacement = (uint8_t *)realloc(buffer, grown);
      if (!replacement) break;
      buffer = replacement;
      capacity = grown;
    }
    if (owns_decompressor) libdeflate_free_decompressor(decompressor);
  }
#endif

  mz_stream stream;
  memset(&stream, 0, sizeof(stream));
  stream.next_in = (unsigned char *)data;
  stream.avail_in = (unsigned int)size;
  if (mz_inflateInit(&stream) != MZ_OK) {
    free(buffer);
    return 0;
  }

  int success = 0;
  for (;;) {
    mz_ulong previous_in = stream.total_in;
    mz_ulong previous_out = stream.total_out;
    size_t produced = (size_t)stream.total_out;
    stream.next_out = buffer + produced;
    stream.avail_out = (unsigned int)(capacity - produced);
    int flush = stream.avail_in == 0 ? MZ_FINISH : MZ_NO_FLUSH;
    int rc = mz_inflate(&stream, flush);
    if (rc == MZ_STREAM_END) {
      success = 1;
      break;
    }
    if (rc != MZ_OK && rc != MZ_BUF_ERROR) break;
    if (stream.avail_out == 0) {
      if (capacity >= NPDF_FLATE_MAX_DECODED_SIZE) break;
      size_t grown = capacity * 2;
      if (grown > NPDF_FLATE_MAX_DECODED_SIZE) {
        grown = NPDF_FLATE_MAX_DECODED_SIZE;
      }
      uint8_t *replacement = (uint8_t *)realloc(buffer, grown);
      if (!replacement) break;
      buffer = replacement;
      capacity = grown;
      continue;
    }
    /* NO_FLUSH may consume the final input bytes while retaining a small
     * dictionary tail. One MZ_FINISH iteration drains that tail. */
    if (flush == MZ_NO_FLUSH && stream.avail_in == 0) continue;
    if (stream.total_in == previous_in && stream.total_out == previous_out) break;
  }
  size_t produced = (size_t)stream.total_out;
  mz_inflateEnd(&stream);
  if (!success || produced > capacity) {
    free(buffer);
    return 0;
  }

  if (produced == 0) {
    free(buffer);
    buffer = (uint8_t *)malloc(1);
    if (!buffer) return 0;
    capacity = 1;
  }

  /* Give back a substantially overestimated tail without making failure to
   * shrink fatal—the decoded prefix remains valid either way. */
  if (produced > 0 && capacity - produced >= 1024 * 1024) {
    uint8_t *smaller = (uint8_t *)realloc(buffer, produced);
    if (smaller) buffer = smaller;
  }
  *out = buffer;
  *out_size = produced;
  return 1;
}

int npdf_flate_inflate_with_context(npdf_flate_context *context,
                                    const uint8_t *data, size_t size,
                                    uint8_t **out, size_t *out_size) {
  return npdf_flate_inflate_with_context_hint(context, data, size, 0, out,
                                               out_size);
}

int npdf_flate_inflate(const uint8_t *data, size_t size, uint8_t **out,
                       size_t *out_size) {
  return npdf_flate_inflate_with_context(NULL, data, size, out, out_size);
}
