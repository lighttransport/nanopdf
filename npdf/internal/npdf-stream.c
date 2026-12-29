/* SPDX-License-Identifier: Apache-2.0
 * npdf-stream — Pure C11 byte/stream reader (ported from stream-reader.hh)
 */
#include "npdf-stream.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"

struct npdf_stream {
  size_t length;
  uint8_t *_Owned _Nullable __counted_by_or_null(length) data;
  int swap_endian;
  size_t pos;
};

npdf_stream *_Owned _Nullable npdf_stream_create(const uint8_t *__counted_by(length) data,
                                                  size_t length, int swap_endian) {
  npdf_stream *s = (npdf_stream *)calloc(1, sizeof(*s));
  if (!s) return NULL;
  if (length) {
    if (!data) {
      free(s);
      return NULL;
    }
    uint8_t *_Owned _Nullable copy = malloc(length);
    if (!copy) {
      free(s);
      return NULL;
    }
    for (size_t i = 0; i < length; i++) copy[i] = data[i];
    s->length = length;
    s->data = copy;
  } else {
    s->length = 0;
    s->data = NULL;
  }
  s->swap_endian = swap_endian;
  s->pos = 0;
  return s;
}

void npdf_stream_destroy(npdf_stream *_Owned _Nullable s) {
  if (!s) return;
  free(_Take(s->data));
  free(s);
}

static void swap2(uint16_t *val) {
  uint16_t v = *val;
  *val = (uint16_t)((uint16_t)(v >> 8) | (uint16_t)(v << 8));
}

static void swap4(uint32_t *val) {
  uint32_t v = *val;
  *val = ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
         ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
}

static void swap8(uint64_t *val) {
  uint64_t v = *val;
  *val = ((v & 0x00000000000000FFULL) << 56) |
         ((v & 0x000000000000FF00ULL) << 40) |
         ((v & 0x0000000000FF0000ULL) << 24) |
         ((v & 0x00000000FF000000ULL) << 8) |
         ((v & 0x000000FF00000000ULL) >> 8) |
         ((v & 0x0000FF0000000000ULL) >> 24) |
         ((v & 0x00FF000000000000ULL) >> 40) |
         ((v & 0xFF00000000000000ULL) >> 56);
}

int npdf_stream_seek_set(npdf_stream *s, size_t offset) {
  if (offset > s->length) return 0;
  s->pos = offset;
  return 1;
}

int npdf_stream_seek_cur(npdf_stream *s, int64_t offset) {
  int64_t new_pos = (int64_t)s->pos + offset;
  if (new_pos < 0) return 0;
  if ((size_t)new_pos > s->length) return 0;
  s->pos = (size_t)new_pos;
  return 1;
}

size_t npdf_stream_read(npdf_stream *s, uint8_t *__counted_by(len) dst, size_t len) {
  size_t end;
  if (!npdf_size_add(s->pos, len, &end)) {
    end = SIZE_MAX;
  }
  size_t actual = len;
  if (end > s->length) {
    actual = s->length - s->pos;
  }
  if (actual > 0 && dst) {
    if (!s->data) return 0;
    npdf_memcpy_bytes(dst, &s->data[s->pos], actual);
    s->pos += actual;
  }
  return actual;
}

int npdf_stream_read1(npdf_stream *s, uint8_t *ret) {
  if (s->pos >= s->length || !s->data) return 0;
  *ret = s->data[s->pos];
  s->pos += 1;
  return 1;
}

int npdf_stream_read2(npdf_stream *s, uint16_t *ret) {
  if (s->length < 2 || s->pos > s->length - 2 || !s->data) return 0;
  uint16_t val;
  npdf_memcpy_bytes(&val, &s->data[s->pos], sizeof(val));
  if (s->swap_endian) swap2(&val);
  *ret = val;
  s->pos += 2;
  return 1;
}

int npdf_stream_read4(npdf_stream *s, uint32_t *ret) {
  if (s->length < 4 || s->pos > s->length - 4 || !s->data) return 0;
  uint32_t val;
  npdf_memcpy_bytes(&val, &s->data[s->pos], sizeof(val));
  if (s->swap_endian) swap4(&val);
  *ret = val;
  s->pos += 4;
  return 1;
}

int npdf_stream_read8(npdf_stream *s, uint64_t *ret) {
  if (s->length < 8 || s->pos > s->length - 8 || !s->data) return 0;
  uint64_t val;
  npdf_memcpy_bytes(&val, &s->data[s->pos], sizeof(val));
  if (s->swap_endian) swap8(&val);
  *ret = val;
  s->pos += 8;
  return 1;
}

int npdf_stream_read_float(npdf_stream *s, float *ret) {
  if (!ret) return 0;
  uint32_t raw;
  if (!npdf_stream_read4(s, &raw)) return 0;
  npdf_memcpy_bytes(ret, &raw, sizeof(float));
  return 1;
}

int npdf_stream_read_double(npdf_stream *s, double *ret) {
  if (!ret) return 0;
  uint64_t raw;
  if (!npdf_stream_read8(s, &raw)) return 0;
  npdf_memcpy_bytes(ret, &raw, sizeof(double));
  return 1;
}

size_t npdf_stream_tell(npdf_stream *s) { return s->pos; }

int npdf_stream_eof(npdf_stream *s) { return s->pos >= s->length; }

size_t npdf_stream_size(npdf_stream *s) { return s->length; }
