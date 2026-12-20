/* SPDX-License-Identifier: Apache-2.0
 * npdf-stream.h — Pure C11 byte/stream reader (ported from stream-reader.hh)
 */
#ifndef NANOPDF_STREAM_H_
#define NANOPDF_STREAM_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct npdf_stream npdf_stream;

npdf_stream *_Owned _Nullable npdf_stream_create(const uint8_t *__counted_by(length) data,
                                                  size_t length, int swap_endian);
void npdf_stream_destroy(npdf_stream *_Owned _Nullable s);

int npdf_stream_seek_set(npdf_stream *s, size_t offset);
int npdf_stream_seek_cur(npdf_stream *s, int64_t offset);

size_t npdf_stream_read(npdf_stream *s, uint8_t *__counted_by(len) dst, size_t len);
int npdf_stream_read1(npdf_stream *s, uint8_t *ret);
int npdf_stream_read2(npdf_stream *s, uint16_t *ret);
int npdf_stream_read4(npdf_stream *s, uint32_t *ret);
int npdf_stream_read8(npdf_stream *s, uint64_t *ret);
int npdf_stream_read_float(npdf_stream *s, float *ret);
int npdf_stream_read_double(npdf_stream *s, double *ret);

size_t npdf_stream_tell(npdf_stream *s);
int npdf_stream_eof(npdf_stream *s);
size_t npdf_stream_size(npdf_stream *s);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_STREAM_H_ */
