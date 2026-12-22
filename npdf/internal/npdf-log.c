/* SPDX-License-Identifier: Apache-2.0
 * npdf-log — Pure C11 logging utilities (ported from nanopdf-log.hh)
 */
#include "npdf-log.h"

#include <stdarg.h>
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

static _Thread_local uintptr_t global_handler_bits = 0;

__unsafe static npdf_log_handler npdf_log__get_handler(void) {
#if defined(__SAFE_C__)
  npdf_log_handler h = __unsafe_forge_single(npdf_log_handler, (void *)global_handler_bits);
#else
  npdf_log_handler h = (npdf_log_handler)global_handler_bits; /* no object-pointer hop */
#endif
  return h ? h : default_handler;
}

npdf_log_level npdf_log_get_level(void) { return global_level; }

void npdf_log_set_level(npdf_log_level level) { global_level = level; }

void npdf_log_set_handler(npdf_log_handler _Nullable handler) {
  if (handler) {
    global_handler_bits = (uintptr_t)handler;
  } else {
    global_handler_bits = (uintptr_t)default_handler;
  }
}

__unsafe void npdf_log(npdf_log_level level,
                       const char *__null_terminated tag,
                       const char *__null_terminated fmt, ...) {
  if (level > global_level) return;

  char buffer[2048];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buffer, sizeof(buffer), fmt, args);
  va_end(args);

  npdf_log__get_handler()(level, tag, buffer);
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
