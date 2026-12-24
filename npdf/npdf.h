/* SPDX-License-Identifier: Apache-2.0
 * npdf — Pure C11 PDF core (Phase 2: object model + parser + document)
 *
 * This is the public API surface. Implementation modules live under
 * internal/ and are pulled in by the C API bridge (src/c/).
 */
#ifndef NANOPDF_H_
#define NANOPDF_H_

/* The public C API is defined in src/c/nanopdf_c.h; this header re-exports
 * the C11 foundation primitives alongside it. */

#include <stddef.h>
#include <stdint.h>

#include "internal/npdf-safec.h"
#include "internal/npdf-object.h"
#include "internal/npdf-document.h"
#include "internal/npdf-layers.h"
#include "internal/npdf-render.h"
#include "internal/npdf-fallback-font.h"
#include "internal/npdf-text.h"
#include "internal/npdf-attachments.h"
#include "internal/npdf-structure.h"
#include "internal/npdf-forms.h"
#include "internal/npdf-annot-write.h"
#include "internal/npdf-sign.h"
#include "internal/npdf-xmp.h"
#include "internal/npdf-pdfa.h"
#include "internal/npdf-shrink.h"
#include "internal/npdf-pages.h"
#include "internal/npdf-changes.h"
#include "internal/npdf-redact.h"
#include "internal/npdf-export.h"
#include "npdf-rag.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -----------------------------------------------------------------
 * Logging
 * ----------------------------------------------------------------- */

typedef enum {
  NANOPDF_LOG_NONE = 0,
  NANOPDF_LOG_ERROR = 1,
  NANOPDF_LOG_WARN = 2,
  NANOPDF_LOG_INFO = 3,
  NANOPDF_LOG_DEBUG = 4,
  NANOPDF_LOG_TRACE = 5
} npdf_log_level;

typedef void (*npdf_log_handler)(npdf_log_level level,
                                 const char *__null_terminated tag,
                                 const char *__null_terminated message);

npdf_log_level npdf_log_get_level(void);
void npdf_log_set_level(npdf_log_level level);
void npdf_log_set_handler(npdf_log_handler _Nullable handler);

/* Log at the given level; returns silently if level < current. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 3, 4)))
#endif
__unsafe void npdf_log(npdf_log_level level,
                       const char *__null_terminated tag,
                       const char *__null_terminated fmt, ...);

#define npdf_log_error(tag, ...) \
  npdf_log(NANOPDF_LOG_ERROR, tag, __VA_ARGS__)
#define npdf_log_warn(tag, ...) \
  npdf_log(NANOPDF_LOG_WARN, tag, __VA_ARGS__)
#define npdf_log_info(tag, ...) \
  npdf_log(NANOPDF_LOG_INFO, tag, __VA_ARGS__)
#define npdf_log_debug(tag, ...) \
  npdf_log(NANOPDF_LOG_DEBUG, tag, __VA_ARGS__)
#define npdf_log_trace(tag, ...) \
  npdf_log(NANOPDF_LOG_TRACE, tag, __VA_ARGS__)

/* -----------------------------------------------------------------
 * Stream reader
 * ----------------------------------------------------------------- */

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

#endif /* NANOPDF_H_ */
