/* SPDX-License-Identifier: Apache-2.0 */
#include "npdf-text-util.h"
#include "npdf-document-impl.h" /* npdf-layers.c, which has it too, calls in here */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int npdf_buffer_append(npdf_buffer* b, const void *__sized_by(size) data, size_t size) {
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
    char *_Owned _Nullable p = malloc(cap);
    if (!p) {
      b->failed = 1;
      return 0;
    }
    if (b->data && b->size > 0) memcpy(p, b->data, b->size);
    free(_Take(b->data));
    _Set(b->data, b->capacity, p, cap);
  }
  if (!b->data) {
    b->failed = 1;
    return 0;
  }
  if (size) {
    _Slice(char, dst, b->data, b->size, size);
    memcpy(dst, data, size);
  }
  b->size += size;
  b->data[b->size] = 0;
  return 1;
}
int npdf_buffer_puts(npdf_buffer* b, const char *__null_terminated _Nullable _Noescape s) {
  const char *__null_terminated use = s ? s : "";
  size_t n = strlen(use);
  return npdf_buffer_append(b, __null_terminated_to_indexable(use), n);
}
__unsafe int npdf_buffer_printf(npdf_buffer* b, const char *__null_terminated fmt, ...) {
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
int npdf_buffer_json(npdf_buffer* b,
                     const char *__null_terminated _Noescape _Nullable s) {
  npdf_buffer_puts(b, "\"");
  const unsigned char *p = (const unsigned char*)(s ? s : "");
  while (*p) {
    if (*p == '"' || *p == '\\') {
      char q[2] = {'\\', (char)*p};
      npdf_buffer_append(b, (const void *)q, 2);
    } else if (*p < 32)
      npdf_buffer_printf(b, "\\u%04x", (unsigned)*p);
    else {
      const uint8_t one = *p;
      npdf_buffer_append(b, (const void *)&one, 1);
    }
    p++;
  }
  return npdf_buffer_puts(b, "\"");
}
__unsafe char *_Nullable _Owned __null_terminated npdf_buffer_take(npdf_buffer* _Empties b) {
  if (!b->data && !b->failed) npdf_buffer_puts(b, "");
  char* p = b->data;
  if (b->failed) {
    free(p);
    p = NULL;
  }
  b->data = NULL;
  b->size = 0;
  b->capacity = 0;
  b->failed = 0;
  return p;
}
char *_Nullable _Owned __null_terminated npdf_strdup(
    const char *__null_terminated _Noescape s) {
  npdf_buffer b = {0};
  if (!s) return NULL;
  size_t n = strlen(s);
  const char *__bidi_indexable sv = __null_terminated_to_indexable(s);
  npdf_buffer_append(&b, sv, n);
  return npdf_buffer_take(&b);
}
char *_Nullable _Owned __null_terminated npdf_strndup(
    const char *__counted_by(n) s, size_t n) {
  npdf_buffer b = {0};
  if (!s) return NULL;
  npdf_buffer_append(&b, s, n);
  return npdf_buffer_take(&b);
}
void npdf_buffer_destroy(npdf_buffer* _Empties b) {
  free(_Take(b->data));
  b->capacity = 0;
  b->data = NULL;
  b->size = 0;
  b->failed = 0;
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
char *_Nullable _Owned __null_terminated npdf_utf8_clean(const uint8_t *__counted_by(n) s, size_t n) {
  npdf_buffer b = {0};
  const uint8_t *__bidi_indexable sp = s;
  for (size_t i = 0; i < n;) {
    uint32_t cp = sp[i];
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
      if ((sp[i + j] & 0xc0) != 0x80)
        valid = 0;
      else
        cp = (cp << 6) | (sp[i + j] & 63);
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
static uint32_t u16(const uint8_t *__bidi_indexable p, int le) {
  return le ? ((uint32_t)p[1] << 8) | p[0] : ((uint32_t)p[0] << 8) | p[1];
}
char *_Nullable _Owned __null_terminated npdf_utf16(const uint8_t *__counted_by(n) s, size_t n, int le) {
  npdf_buffer b = {0};
  const uint8_t *__bidi_indexable sp = s;
  size_t i = 0;
  while (i + 1 < n) {
    uint32_t cp = u16(sp + i, le);
    i += 2;
    if (cp >= 0xd800 && cp <= 0xdbff && i + 1 < n) {
      uint32_t lo = u16(sp + i, le);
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
/* PDFDocEncoding from 128 to 159 */
static const uint16_t special[32] = {
    0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x192,  0x2044,
    0x2039, 0x203a, 0x2212, 0x2030, 0x201e, 0x201c, 0x201d, 0x2018,
    0x2019, 0x201a, 0x2122, 0xfb01, 0xfb02, 0x141,  0x152,  0x160,
    0x178,  0x17d,  0x131,  0x142,  0x153,  0x161,  0x17e,  0xfffd};

int npdf_pdfdoc_byte(uint32_t cp) {
  if (cp < 128 || (cp > 160 && cp < 256)) return (int)cp;
  if (cp == 0x20ac) return 160;
  for (int i = 0; i < 31; ++i)
    if (special[i] == cp) return 128 + i;
  return -1;
}

char *_Nullable _Owned __null_terminated npdf_pdf_string(const uint8_t *__counted_by(n) s, size_t n) {
  const uint8_t *__bidi_indexable sp = s;
  if (n >= 2 && sp[0] == 0xfe && sp[1] == 0xff)
    return npdf_utf16(s + 2, n - 2, 0);
  if (n >= 2 && sp[0] == 0xff && sp[1] == 0xfe)
    return npdf_utf16(s + 2, n - 2, 1);
  npdf_buffer b = {0};
  if (n >= 3 && sp[0] == 0xef && sp[1] == 0xbb && sp[2] == 0xbf) {
    return npdf_utf8_clean(s + 3, n - 3);
  }
  for (size_t i = 0; i < n; i++) {
    uint32_t cp = sp[i];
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
int npdf_resolve_copy(npdf_document* doc, const npdf_value* v, npdf_value* out) {
  npdf_value_init(out);
  if (!v) return 0;
  if (v->kind != NPDF_VALUE_REFERENCE) return npdf_value_copy(out, v);
  uint32_t num = v->ref.object_number;
  uint16_t gen = v->ref.generation;
  for (int depth = 0; depth < 16; depth++) {
    npdf_resolved_object r;
    npdf_value_init(&r.value);
    r.success = 0;
    r.error = NULL;
    if (!npdf_document_load_object(doc, num, gen, &r) || !r.success) {
      npdf_resolved_object_destroy(&r);
      return 0;
    }
    if (r.value.kind != NPDF_VALUE_REFERENCE) {
      npdf_value_move(out, &r.value);
      npdf_resolved_object_destroy(&r);
      return 1;
    }
    num = r.value.ref.object_number;
    gen = r.value.ref.generation;
    npdf_resolved_object_destroy(&r);
  }
  return 0;
}
double npdf_dict_number(const npdf_value* v, const char *__null_terminated key, double fallback) {
  const npdf_value* n = npdf_value_dict_get_const(v, key);
  double x =
      n && n->kind == NPDF_VALUE_NUMBER ? npdf_value_as_real(n) : fallback;
  return isfinite(x) ? x : fallback;
}
void npdf_matrix_identity(double m[6]) {
  npdf_memset_bytes(m, 0, 6 * sizeof(double));
  m[0] = m[3] = 1;
}
void npdf_matrix_concat(double a[6], const double b[6]) {
  double c[6] = {
      a[0] * b[0] + a[2] * b[1],        a[1] * b[0] + a[3] * b[1],
      a[0] * b[2] + a[2] * b[3],        a[1] * b[2] + a[3] * b[3],
      a[0] * b[4] + a[2] * b[5] + a[4], a[1] * b[4] + a[3] * b[5] + a[5]};
  npdf_memcpy_bytes(a, c, sizeof(c));
}
void npdf_matrix_point(const double m[6], double x, double y, double* ox,
                       double* oy) {
  *ox = m[0] * x + m[2] * y + m[4];
  *oy = m[1] * x + m[3] * y + m[5];
}

uint32_t npdf_utf8_next(const uint8_t *__counted_by(n) s, size_t n, size_t *pos) {
  if (*pos >= n) return 0;
  uint32_t c = s[(*pos)++];
  if (c < 0x80) return c;
  size_t more = c >= 0xf0 && c < 0xf5 ? 3 : c >= 0xe0 && c < 0xf0 ? 2
                                        : c >= 0xc2 && c < 0xe0 ? 1 : 0;
  if (!more) return 0xfffd;
  uint32_t least = more == 3 ? 0x10000 : more == 2 ? 0x800 : 0x80;
  c &= 0x3fu >> more;
  for (size_t i = 0; i < more; ++i) {
    if (*pos >= n || (s[*pos] & 0xc0) != 0x80) return 0xfffd;
    c = c << 6 | (s[(*pos)++] & 0x3fu);
  }
  return c < least || c > 0x10ffff || (c >= 0xd800 && c < 0xe000) ? 0xfffd : c;
}

uint32_t npdf_utf8_next_chars(const char *__counted_by(n) s, size_t n, size_t *pos) {
  if (*pos >= n) return 0;
  uint32_t c = (uint8_t)s[(*pos)++];
  if (c < 0x80) return c;
  size_t more = c >= 0xf0 && c < 0xf5 ? 3 : c >= 0xe0 && c < 0xf0 ? 2
                                        : c >= 0xc2 && c < 0xe0 ? 1 : 0;
  if (!more) return 0xfffd;
  uint32_t least = more == 3 ? 0x10000 : more == 2 ? 0x800 : 0x80;
  c &= 0x3fu >> more;
  for (size_t i = 0; i < more; ++i) {
    if (*pos >= n || ((uint8_t)s[*pos] & 0xc0) != 0x80) return 0xfffd;
    c = c << 6 | ((uint8_t)s[(*pos)++] & 0x3fu);
  }
  return c < least || c > 0x10ffff || (c >= 0xd800 && c < 0xe000) ? 0xfffd : c;
}

void npdf_buffer_xml(npdf_buffer *b, const char *__null_terminated _Noescape text, int escape) {
  size_t n = strlen(text), pos = 0;
  if (!n) return; /* no byte to look at */
  const uint8_t *__bidi_indexable p = npdf_bytes_view(__null_terminated_to_indexable(text), n);
  while (pos < n) {
    uint32_t c = npdf_utf8_next(p, n, &pos);
    if (escape && c == '&') {
      npdf_buffer_puts(b, "&amp;");
    } else if (escape && c == '<') {
      npdf_buffer_puts(b, "&lt;");
    } else if (escape && c == '>') {
      npdf_buffer_puts(b, "&gt;");
    } else if (escape && c == '"') {
      npdf_buffer_puts(b, "&quot;");
    } else if (escape && c == '\r') {
      npdf_buffer_puts(b, "&#xD;");
    } else if (c == '\t' || c == '\n' || (c >= 32 && c != 0xFFFE && c != 0xFFFF)) {
      char utf8[5] = {0};
      size_t len = npdf_utf8_encode(c, utf8);
      utf8[len < 4 ? len : 4] = 0;
      npdf_buffer_puts(b, utf8);
    }
  }
}
