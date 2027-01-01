/* SPDX-License-Identifier: Apache-2.0
 * npdf-log — Pure C11 logging utilities (ported from nanopdf-log.hh)
 */
#include "npdf-log.h"

#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static _Thread_local npdf_log_level global_level = NANOPDF_LOG_INFO;

static void default_handler(npdf_log_level level,
                            const char *__null_terminated tag,
                            const char *__null_terminated message) {
  const char *__null_terminated level_str = "UNKNOWN";
  switch (level) {
    case NANOPDF_LOG_NONE:
      level_str = "NONE"; break;
    case NANOPDF_LOG_ERROR:
      level_str = "ERROR"; break;
    case NANOPDF_LOG_WARN:
      level_str = "WARN"; break;
    case NANOPDF_LOG_INFO:
      level_str = "INFO"; break;
    case NANOPDF_LOG_DEBUG:
      level_str = "DEBUG"; break;
    case NANOPDF_LOG_TRACE:
      level_str = "TRACE"; break;
  }
  if (tag && tag[0]) {
    fprintf(stderr, "[%s] [%s] %s\n", level_str, tag, message);
  } else {
    fprintf(stderr, "[%s] %s\n", level_str, message);
  }
}

/* Safe-C disallows mutable pointer globals, including thread locals.
 * Preserve the callback's representation without converting it to an integer. */
static _Thread_local unsigned char callback[sizeof(npdf_log_handler)];
static _Thread_local int has_callback;

npdf_log_level npdf_log_get_level(void) { return global_level; }
void npdf_log_set_level(npdf_log_level level) { global_level = level; }

__unsafe void npdf_log_set_handler(npdf_log_handler _Nullable handler) {
  has_callback = handler != NULL;
  if (handler) memcpy(callback, &handler, sizeof(handler));
}

/* Only npdf_log_set_handler writes callback, from a typed function pointer
 * on this same thread. Keep the representation copy inside this boundary. */
__unsafe static void dispatch(npdf_log_level level, const char *__null_terminated tag,
                              const char *__null_terminated message) {
  npdf_log_handler handler = default_handler;
  if (has_callback) memcpy(&handler, callback, sizeof(handler));
  handler(level, tag, message);
}

void npdf_log_message(npdf_log_level level, const char *__null_terminated tag,
                      const char *__null_terminated message) {
  if (level > global_level) return;
  dispatch(level, tag, message);
}

__unsafe void npdf_log(npdf_log_level level,
                       const char *__null_terminated tag,
                       const char *__null_terminated fmt, ...) {
  if (level > global_level) return;

  char *_Owned _Nullable buffer = (char *)malloc(2048);
  if (!buffer) return;
  va_list args;
  va_start(args, fmt);
  vsnprintf(buffer, 2048, fmt, args);
  va_end(args);

  npdf_log_message(level, tag, buffer);
  free(buffer);
}

static int str_ci_equal(const char *__null_terminated a,
                        const char *__null_terminated b) {
  while (*a && *b) {
    char ca = (*a >= 'A' && *a <= 'Z') ? (*a + 32) : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? (*b + 32) : *b;
    if (ca != cb) return 0;
    ++a;
    ++b;
  }
  return (*a == *b);
}

npdf_log_level npdf_log_level_from_string(
    const char *__null_terminated _Nullable str) {
  if (!str) return NANOPDF_LOG_INFO;

  if (str_ci_equal(str, "none") || str_ci_equal(str, "0")) return NANOPDF_LOG_NONE;
  if (str_ci_equal(str, "error") || str_ci_equal(str, "1")) return NANOPDF_LOG_ERROR;
  if (str_ci_equal(str, "warn") || str_ci_equal(str, "warning") || str_ci_equal(str, "2"))
    return NANOPDF_LOG_WARN;
  if (str_ci_equal(str, "info") || str_ci_equal(str, "3")) return NANOPDF_LOG_INFO;
  if (str_ci_equal(str, "debug") || str_ci_equal(str, "4")) return NANOPDF_LOG_DEBUG;
  if (str_ci_equal(str, "trace") || str_ci_equal(str, "5")) return NANOPDF_LOG_TRACE;

  return NANOPDF_LOG_INFO;
}
