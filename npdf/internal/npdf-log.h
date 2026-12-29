/* SPDX-License-Identifier: Apache-2.0
 * npdf-log.h — Pure C11 logging utilities (ported from nanopdf-log.hh)
 */
#ifndef NANOPDF_LOG_H_
#define NANOPDF_LOG_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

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
npdf_log_level npdf_log_level_from_string(
    const char *__null_terminated _Nullable str);

/* Use this entry point for literal messages, including untrusted text. */
void npdf_log_message(npdf_log_level level, const char *__null_terminated tag,
                      const char *__null_terminated message);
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

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_LOG_H_ */
