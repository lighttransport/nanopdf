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
#define mz_compressBound compressBound
#define mz_compress2 compress2
#define MZ_OK Z_OK
#define MZ_BUF_ERROR Z_BUF_ERROR
#define MZ_STREAM_END Z_STREAM_END
#define MZ_NO_FLUSH Z_NO_FLUSH
#define MZ_FINISH Z_FINISH
#else
#include "miniz.h"
#endif

#define NPDF_FLATE_MAX_DECODED_SIZE (256 * 1024 * 1024)
/* Deflate cannot expand more than ~1032:1 (a 258-byte match costs at least
 * 2 bits). Output beyond this bound means the decoder is looping on corrupt
 * input (miniz does on some out-of-window distances), so stop early instead
 * of growing to NPDF_FLATE_MAX_DECODED_SIZE. */
#define NPDF_FLATE_MAX_RATIO 1100u /* margin over the ~1032 limit */
#define NPDF_FLATE_RATIO_SLACK (64u * 1024u)

struct npdf_flate_context {
#if defined(NANOPDF_USE_LIBDEFLATE)
  struct libdeflate_decompressor *_Nullable decompressor;
#else
  int unused;
#endif
};

npdf_flate_context *_Nullable npdf_flate_context_create(void) {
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

__unsafe void npdf_flate_context_destroy(npdf_flate_context *_Nullable context) {
  if (!context) return;
#if defined(NANOPDF_USE_LIBDEFLATE)
  libdeflate_free_decompressor(context->decompressor);
#endif
  free(context);
}

__unsafe int npdf_flate_inflate_with_context_hint(npdf_flate_context *_Nullable context,
                                                  const uint8_t *__counted_by(size) data, size_t size,
                                                  size_t expected_output_size,
                                                  npdf_flate_out *out) {
  (void)context;
  if (!data || !out) {
    return 0;
  }
  out->data = NULL;
  out->size = 0;

  if (size == 0) {
    return 0;
  }

  if (size > UINT_MAX) return 0;

  size_t capacity;
  if (!npdf_size_mul(size, 2, &capacity)) {
    return 0;
  }
  size_t minimum_capacity = size < 256 ? 256 : 4096;
  if (capacity < minimum_capacity) {
    capacity = minimum_capacity;
  }
  if (capacity > NPDF_FLATE_MAX_DECODED_SIZE) {
    capacity = NPDF_FLATE_MAX_DECODED_SIZE;
  }
  if (expected_output_size > capacity &&
      expected_output_size <= NPDF_FLATE_MAX_DECODED_SIZE) {
    capacity = expected_output_size;
  }

  uint8_t *buffer = (uint8_t *)malloc(capacity);
  if (!buffer) return 0;

#if defined(NANOPDF_USE_LIBDEFLATE)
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
        out->data = buffer;
        out->size = produced;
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
  npdf_memset_bytes(&stream, 0, sizeof(stream));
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
    uint8_t *bufp = NPDF_VIEW(uint8_t *, buffer, capacity);
    stream.next_out = (unsigned char *)(bufp + produced);
    stream.avail_out = (unsigned int)(capacity - produced);
    int flush = stream.avail_in == 0 ? MZ_FINISH : MZ_NO_FLUSH;
    int rc = mz_inflate(&stream, flush);
    if (rc == MZ_STREAM_END) {
      success = 1;
      break;
    }
    if (rc != MZ_OK && rc != MZ_BUF_ERROR) break;
    if ((uint64_t)stream.total_out >
        (uint64_t)stream.total_in * NPDF_FLATE_MAX_RATIO + NPDF_FLATE_RATIO_SLACK)
      break; /* impossible for valid deflate: corrupt stream */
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
  }

  if (produced > 0 && capacity - produced >= 1024 * 1024) {
    uint8_t *smaller = (uint8_t *)realloc(buffer, produced);
    if (smaller) buffer = smaller;
  }
  out->data = buffer;
  out->size = produced;
  return 1;
}

int npdf_flate_inflate_with_context(npdf_flate_context *_Nullable context,
                                    const uint8_t *__counted_by(size) data, size_t size,
                                    npdf_flate_out *out) {
  return npdf_flate_inflate_with_context_hint(context, data, size, 0, out);
}

int npdf_flate_inflate(const uint8_t *__counted_by(size) data, size_t size,
                       npdf_flate_out *out) {
  return npdf_flate_inflate_with_context(NULL, data, size, out);
}

__unsafe int npdf_flate_deflate_level(const uint8_t *__counted_by(size) data, size_t size,
                                      int level, npdf_flate_out *out) {
  free(_Take(out->data));
  out->size = 0;
  out->data = NULL;
  if (size > INT_MAX) return 0;
  mz_ulong bound = mz_compressBound((mz_ulong)size), produced = bound;
  uint8_t *buffer = (uint8_t *)malloc(bound ? bound : 1);
  if (!buffer) return 0;
  if (mz_compress2(buffer, &produced, data, (mz_ulong)size, level) != MZ_OK) {
    free(buffer);
    return 0;
  }
  out->size = produced;
  out->data = buffer;
  return 1;
}

int npdf_flate_deflate(const uint8_t *__counted_by(size) data, size_t size,
                       npdf_flate_out *out) {
  return npdf_flate_deflate_level(data, size, 6, out);
}

/* Bytes between looks at whether a filter can still be the best. */
#define PNG_FILTER_BLOCK 256

static uint8_t png_paeth(int left, int up, int corner) {
  const int a = abs(up - corner), b = abs(left - corner), c = abs(left + up - 2 * corner);
  return (uint8_t)(a <= b && a <= c ? left : b <= c ? up : corner);
}

/* Filter a row, of which `above` is the one before. Returns the sum of the
 * differences' sizes, or gives up when it reaches `limit`. */
static uint64_t png_filter_row(int type, const uint8_t *__counted_by(row) p,
                               const uint8_t *__counted_by(row) above,
                               uint8_t *__counted_by(row) to, size_t row, size_t step,
                               uint64_t limit) {
  uint64_t cost = 0;
  size_t x = 0;
  while (x < row && cost < limit) {
    /* The first pixel has nothing to its left. */
    const size_t from = x;
    const size_t end = x < step ? (step < row ? step : row)
                                : (row - x > PNG_FILTER_BLOCK ? x + PNG_FILTER_BLOCK : row);
    if (type == 0 || (type == 1 && x < step)) {
      for (; x < end; ++x) to[x] = p[x];
    } else if (type == 2 || (type == 4 && x < step)) {
      for (; x < end; ++x) to[x] = (uint8_t)(p[x] - above[x]);
    } else if (type == 3 && x < step) {
      for (; x < end; ++x) to[x] = (uint8_t)(p[x] - above[x] / 2);
    } else if (type == 1) {
      for (; x < end; ++x) to[x] = (uint8_t)(p[x] - p[x - step]);
    } else if (type == 3) {
      for (; x < end; ++x) to[x] = (uint8_t)(p[x] - (p[x - step] + above[x]) / 2);
    } else {
      for (; x < end; ++x)
        to[x] = (uint8_t)(p[x] - png_paeth(p[x - step], above[x], above[x - step]));
    }
    uint32_t sum = 0;
    for (size_t k = from; k < end; ++k) sum += (uint32_t)abs((int8_t)to[k]);
    cost += sum;
  }
  return cost;
}

/* Write a row with the filter that suits it best, after the filter's number. */
static void png_filter_best(const uint8_t *__counted_by(row) p,
                            const uint8_t *__counted_by(row) above,
                            uint8_t *__counted_by(row + 1) out, size_t row, size_t step) {
  uint8_t *__bidi_indexable to = out;
  int best = 0;
  uint64_t best_cost = UINT64_MAX;
  for (int type = 0; type < 5; ++type) {
    const uint64_t cost = png_filter_row(type, p, above, to + 1, row, step, best_cost);
    if (cost >= best_cost) continue;
    best_cost = cost;
    best = type;
  }
  if (best != 4) png_filter_row(best, p, above, to + 1, row, step, UINT64_MAX);
  to[0] = (uint8_t)best;
}

/* Store each row as differences to its neighbors, which photos and gradients
 * compress better with. */
int npdf_png_filter(const uint8_t *__counted_by(row * rows) pixels, size_t row, size_t rows,
                      size_t step, npdf_flate_out *out) {
  size_t total = (row + 1) * rows;
  uint8_t *buf = (uint8_t *)malloc(total);
  uint8_t *zero = (uint8_t *)calloc(row ? row : 1, 1); /* above the first row */
  if (!buf || !zero) {
    free(buf);
    free(zero);
    return 0;
  }
  uint8_t *__bidi_indexable to = npdf_mut_bytes_view(buf, total);
  const uint8_t *__bidi_indexable from = pixels;
  for (size_t y = 0; y < rows; ++y) {
    if (y)
      png_filter_best(from + y * row, from + (y - 1) * row, to + y * (row + 1), row, step);
    else
      png_filter_best(from, npdf_bytes_view(zero, row), to, row, step);
  }
  free(zero);
  free(_Take(out->data));
  out->size = total;
  out->data = buf;
  return 1;
}
