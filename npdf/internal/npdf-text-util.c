/* SPDX-License-Identifier: Apache-2.0 */
#include "npdf-text-util.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int npdf_buffer_append(npdf_buffer* b, const void* data, size_t size) {
  if (b->failed || size > SIZE_MAX - b->size - 1) {
    b->failed = 1;
    return 0;
  }
  size_t need = b->size + size + 1;
  if (need > b->capacity) {
    size_t cap = b->capacity ? b->capacity : 128;
    while (cap < need) {
      if (cap > SIZE_MAX / 2) {
        cap = need;
        break;
      }
      cap *= 2;
    }
    char* p = (char*)realloc(b->data, cap);
    if (!p) {
      b->failed = 1;
      return 0;
    }
    b->data = p;
    b->capacity = cap;
  }
  if (size) memcpy(b->data + b->size, data, size);
  b->size += size;
  b->data[b->size] = 0;
  return 1;
}
int npdf_buffer_puts(npdf_buffer* b, const char* s) {
  return npdf_buffer_append(b, s ? s : "", s ? strlen(s) : 0);
}
int npdf_buffer_printf(npdf_buffer* b, const char* fmt, ...) {
  va_list ap, copy;
  va_start(ap, fmt);
  va_copy(copy, ap);
  int n = vsnprintf(NULL, 0, fmt, copy);
  va_end(copy);
  if (n < 0) {
    va_end(ap);
    b->failed = 1;
    return 0;
  }
  char* s = (char*)malloc((size_t)n + 1);
  if (!s) {
    va_end(ap);
    b->failed = 1;
    return 0;
  }
  vsnprintf(s, (size_t)n + 1, fmt, ap);
  va_end(ap);
  int ok = npdf_buffer_append(b, s, (size_t)n);
  free(s);
  return ok;
}
int npdf_buffer_json(npdf_buffer* b, const char* s) {
  npdf_buffer_puts(b, "\"");
  for (const unsigned char* p = (const unsigned char*)(s ? s : ""); *p; p++) {
    if (*p == '"' || *p == '\\') {
      char q[2] = {'\\', (char)*p};
      npdf_buffer_append(b, q, 2);
    } else if (*p < 32)
      npdf_buffer_printf(b, "\\u%04x", *p);
    else
      npdf_buffer_append(b, p, 1);
  }
  return npdf_buffer_puts(b, "\"");
}
char* npdf_buffer_take(npdf_buffer* b) {
  if (!b->data && !b->failed) npdf_buffer_puts(b, "");
  char* p = b->data;
  if (b->failed) {
    free(p);
    p = NULL;
  }
  memset(b, 0, sizeof(*b));
  return p;
}
size_t npdf_utf8_encode(uint32_t cp, char out[4]) {
  if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) cp = 0xfffd;
  if (cp < 128) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800) {
    out[0] = (char)(0xc0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 63));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (char)(0xe0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 63));
    out[2] = (char)(0x80 | (cp & 63));
    return 3;
  }
  out[0] = (char)(0xf0 | (cp >> 18));
  out[1] = (char)(0x80 | ((cp >> 12) & 63));
  out[2] = (char)(0x80 | ((cp >> 6) & 63));
  out[3] = (char)(0x80 | (cp & 63));
  return 4;
}
char* npdf_utf8_clean(const uint8_t* s, size_t n) {
  npdf_buffer b = {0};
  for (size_t i = 0; i < n;) {
    uint32_t cp = s[i];
    size_t length = 1;
    uint32_t minimum = 0;
    if (cp >= 0xc2 && cp <= 0xdf) {
      length = 2;
      cp &= 31;
      minimum = 0x80;
    } else if (cp >= 0xe0 && cp <= 0xef) {
      length = 3;
      cp &= 15;
      minimum = 0x800;
    } else if (cp >= 0xf0 && cp <= 0xf4) {
      length = 4;
      cp &= 7;
      minimum = 0x10000;
    } else if (cp >= 128)
      cp = 0xfffd;
    int valid = i + length <= n;
    for (size_t j = 1; j < length && valid; j++) {
      if ((s[i + j] & 0xc0) != 0x80)
        valid = 0;
      else
        cp = (cp << 6) | (s[i + j] & 63);
    }
    if (!valid || cp < minimum || cp > 0x10ffff ||
        (cp >= 0xd800 && cp <= 0xdfff)) {
      cp = 0xfffd;
      length = 1;
    }
    char out[4];
    size_t bytes = npdf_utf8_encode(cp ? cp : 0xfffd, out);
    npdf_buffer_append(&b, out, bytes);
    i += length;
  }
  return npdf_buffer_take(&b);
}
static uint32_t u16(const uint8_t* p, int le) {
  return le ? ((uint32_t)p[1] << 8) | p[0] : ((uint32_t)p[0] << 8) | p[1];
}
char* npdf_utf16(const uint8_t* s, size_t n, int le) {
  npdf_buffer b = {0};
  size_t i = 0;
  while (i + 1 < n) {
    uint32_t cp = u16(s + i, le);
    i += 2;
    if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < n) {
      uint32_t lo = u16(s + i, le);
      if (lo >= 0xdc00 && lo <= 0xdfff) {
        cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
        i += 2;
      }
    }
    char out[4];
    size_t z = npdf_utf8_encode(cp ? cp : 0xfffd, out);
    npdf_buffer_append(&b, out, z);
  }
  if (i < n) npdf_buffer_puts(&b, "\xef\xbf\xbd");
  return npdf_buffer_take(&b);
}
char* npdf_pdf_string(const uint8_t* s, size_t n) {
  if (n >= 2 && s[0] == 0xfe && s[1] == 0xff)
    return npdf_utf16(s + 2, n - 2, 0);
  if (n >= 2 && s[0] == 0xff && s[1] == 0xfe)
    return npdf_utf16(s + 2, n - 2, 1);
  static const uint16_t special[32] = {
      0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x192,  0x2044,
      0x2039, 0x203a, 0x2212, 0x2030, 0x201e, 0x201c, 0x201d, 0x2018,
      0x2019, 0x201a, 0x2122, 0xfb01, 0xfb02, 0x141,  0x152,  0x160,
      0x178,  0x17d,  0x131,  0x142,  0x153,  0x161,  0x17e,  0xfffd};
  npdf_buffer b = {0};
  if (n >= 3 && memcmp(s, "\xef\xbb\xbf", 3) == 0) {
    return npdf_utf8_clean(s + 3, n - 3);
  }
  for (size_t i = 0; i < n; i++) {
    uint32_t cp = s[i];
    if (cp >= 128 && cp < 160)
      cp = special[cp - 128];
    else if (cp == 160)
      cp = 0x20ac;
    char out[4];
    size_t z = npdf_utf8_encode(cp ? cp : 0xfffd, out);
    npdf_buffer_append(&b, out, z);
  }
  return npdf_buffer_take(&b);
}
int npdf_resolve_copy(npdf_document* doc, const npdf_value* v,
                      npdf_value* out) {
  npdf_value_init(out);
  if (!v) return 0;
  if (v->kind != NPDF_VALUE_REFERENCE) return npdf_value_copy(out, v);
  uint32_t num = v->as.ref.object_number;
  uint16_t gen = v->as.ref.generation;
  for (int depth = 0; depth < 16; depth++) {
    npdf_resolved_object r = npdf_document_load_object(doc, num, gen);
    if (!r.success) {
      npdf_resolved_object_destroy(&r);
      return 0;
    }
    if (r.value.kind != NPDF_VALUE_REFERENCE) {
      npdf_value_move(out, &r.value);
      npdf_resolved_object_destroy(&r);
      return 1;
    }
    num = r.value.as.ref.object_number;
    gen = r.value.as.ref.generation;
    npdf_resolved_object_destroy(&r);
  }
  return 0;
}
double npdf_dict_number(const npdf_value* v, const char* key, double fallback) {
  const npdf_value* n = npdf_value_dict_get_const(v, key);
  double x =
      n && n->kind == NPDF_VALUE_NUMBER ? npdf_value_as_real(n) : fallback;
  return isfinite(x) ? x : fallback;
}
void npdf_matrix_identity(double m[6]) {
  memset(m, 0, 6 * sizeof(double));
  m[0] = m[3] = 1;
}
void npdf_matrix_concat(double a[6], const double b[6]) {
  double c[6] = {
      a[0] * b[0] + a[2] * b[1],        a[1] * b[0] + a[3] * b[1],
      a[0] * b[2] + a[2] * b[3],        a[1] * b[2] + a[3] * b[3],
      a[0] * b[4] + a[2] * b[5] + a[4], a[1] * b[4] + a[3] * b[5] + a[5]};
  memcpy(a, c, sizeof(c));
}
void npdf_matrix_point(const double m[6], double x, double y, double* ox,
                       double* oy) {
  *ox = m[0] * x + m[2] * y + m[4];
  *oy = m[1] * x + m[3] * y + m[5];
}
