/* SPDX-License-Identifier: Apache-2.0 */
#ifndef NPDF_TEXT_UTIL_H
#define NPDF_TEXT_UTIL_H
#include "npdf-document.h"
typedef struct {
  char* data;
  size_t size, capacity;
  int failed;
} npdf_buffer;
int npdf_buffer_append(npdf_buffer* b, const void* data, size_t size);
int npdf_buffer_puts(npdf_buffer* b, const char* s);
int npdf_buffer_printf(npdf_buffer* b, const char* fmt, ...);
int npdf_buffer_json(npdf_buffer* b, const char* s);
char* npdf_buffer_take(npdf_buffer* b);
size_t npdf_utf8_encode(uint32_t cp, char out[4]);
char* npdf_utf8_clean(const uint8_t *s, size_t n);
char* npdf_utf16(const uint8_t* s, size_t n, int little_endian);
char* npdf_pdf_string(const uint8_t* s, size_t n);
int npdf_resolve_copy(npdf_document* doc, const npdf_value* v, npdf_value* out);
double npdf_dict_number(const npdf_value* v, const char* key, double fallback);
void npdf_matrix_identity(double m[6]);
void npdf_matrix_concat(double a[6], const double b[6]);
void npdf_matrix_point(const double m[6], double x, double y, double* ox,
                       double* oy);
#endif
