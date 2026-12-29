/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NPDF_TEXT_UTIL_H
#define NPDF_TEXT_UTIL_H
#include "npdf-safec.h"
#include "npdf-document.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
  char *_Nullable _Owned __counted_by_or_null(capacity) data;
  size_t size, capacity;
  int failed;
} npdf_buffer;
int npdf_buffer_append(npdf_buffer* b, const void *__sized_by(size) data, size_t size);
int npdf_buffer_puts(npdf_buffer* b, const char *__null_terminated _Nullable _Noescape s);
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
__unsafe int npdf_buffer_printf(npdf_buffer* b, const char *__null_terminated fmt, ...);
int npdf_buffer_json(npdf_buffer* b, const char *__null_terminated _Noescape _Nullable s);
/* Append UTF-8 text without the characters XML does not allow; `escape` makes it fit for
 * elements and quoted attributes. */
void npdf_buffer_xml(npdf_buffer *b, const char *__null_terminated _Noescape text, int escape);
char *_Nullable _Owned __null_terminated npdf_buffer_take(npdf_buffer* _Empties b);
char *_Nullable _Owned __null_terminated npdf_strdup(
    const char *__null_terminated _Noescape s);
char *_Nullable _Owned __null_terminated npdf_strndup(
    const char *__counted_by(n) s, size_t n);
void npdf_buffer_destroy(npdf_buffer* _Empties b);
/* The PDFDocEncoding byte for a character, -1 if it has none. */
int npdf_pdfdoc_byte(uint32_t cp);
size_t npdf_utf8_encode(uint32_t cp, char out[4]);
/* The next character of UTF-8 text, U+FFFD for a malformed one; 0 at the end. */
uint32_t npdf_utf8_next(const uint8_t *__counted_by(n) s, size_t n, size_t *pos);
uint32_t npdf_utf8_next_chars(const char *__counted_by(n) s, size_t n, size_t *pos);
char *_Nullable _Owned __null_terminated npdf_utf8_clean(const uint8_t *__counted_by(n) s, size_t n);
char *_Nullable _Owned __null_terminated npdf_utf16(const uint8_t *__counted_by(n) s, size_t n, int little_endian);
char *_Nullable _Owned __null_terminated npdf_pdf_string(const uint8_t *__counted_by(n) s, size_t n);
int npdf_resolve_copy(npdf_document* doc, const npdf_value* v, npdf_value* out);
double npdf_dict_number(const npdf_value* v, const char *__null_terminated key, double fallback);
void npdf_matrix_identity(double m[6]);
void npdf_matrix_concat(double a[6], const double b[6]);
void npdf_matrix_point(const double m[6], double x, double y, double* ox,
                       double* oy);
#ifdef __cplusplus
}
#endif
#endif
