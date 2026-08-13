/* SPDX-License-Identifier: Apache-2.0
 * npdf-safemath — overflow- and UB-safe size/float conversions.
 *
 * PDF dimensions, lengths and counts come from untrusted input. All helpers
 * here are static inline so they carry no ABI or linker burden; they exist to
 * keep wasm32 (32-bit size_t) builds and native builds free of wrapped size
 * arithmetic and out-of-range float->int casts (which trap in WASM).
 */
#ifndef NPDF_SAFEMATH_H_
#define NPDF_SAFEMATH_H_

#include <stddef.h>
#include <stdint.h>

/* a * b into *out; returns 0 on overflow (out untouched). */
static inline int npdf_size_mul(size_t a, size_t b, size_t *out) {
  if (a != 0 && b > SIZE_MAX / a) {
    return 0;
  }
  *out = a * b;
  return 1;
}

/* a + b into *out; returns 0 on overflow (out untouched). */
static inline int npdf_size_add(size_t a, size_t b, size_t *out) {
  if (b > SIZE_MAX - a) {
    return 0;
  }
  *out = a + b;
  return 1;
}

/* a * b * c into *out; returns 0 on overflow. */
static inline int npdf_size_mul3(size_t a, size_t b, size_t c, size_t *out) {
  size_t ab;
  if (!npdf_size_mul(a, b, &ab)) {
    return 0;
  }
  return npdf_size_mul(ab, c, out);
}

/* Checked double -> int64_t. Returns 0 when v is NaN, infinite, or out of the
 * representable range. */
static inline int npdf_double_to_int64(double v, int64_t *out) {
  if (!(v >= -9223372036854775808.0)) { /* v < INT64_MIN or NaN */
    return 0;
  }
  if (!(v < 9223372036854775808.0)) { /* v >= 2^63 (INT64_MAX rounds up to 2^63) */
    return 0;
  }
  *out = (int64_t)v;
  return 1;
}

/* Checked double -> size_t. Returns 0 when v is NaN/negative/too large. */
static inline int npdf_double_to_size_t(double v, size_t *out) {
  if (!(v >= 0.0)) { /* negative or NaN */
    return 0;
  }
  if (sizeof(size_t) < 8) {
    if (v > (double)UINT32_MAX) {
      return 0;
    }
    *out = (size_t)v;
    return 1;
  }
  if (v >= 18446744073709551616.0) { /* >= 2^64 */
    return 0;
  }
  *out = (size_t)v;
  return 1;
}

/* Checked double -> uint32_t. Returns 0 when out of range / NaN / negative. */
static inline int npdf_double_to_uint32(double v, uint32_t *out) {
  if (!(v >= 0.0) || v > (double)UINT32_MAX) {
    return 0;
  }
  *out = (uint32_t)v;
  return 1;
}

/* Checked double -> int. Returns 0 when out of range / NaN. */
static inline int npdf_double_to_int(double v, int *out) {
  if (!(v >= (double)INT32_MIN) || !(v <= (double)INT32_MAX)) {
    return 0;
  }
  *out = (int)v;
  return 1;
}

#endif /* NPDF_SAFEMATH_H_ */
