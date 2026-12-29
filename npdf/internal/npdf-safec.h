/* SPDX-License-Identifier: Apache-2.0
 * npdf-safec.h — Safe-C annotation compatibility.
 *
 * When compiled with Safe-C (safecc / -fsafe-c) the compiler provides the
 * annotations. When compiled with a regular C compiler the macros expand to
 * nothing so the code stays plain C11.
 */
#ifndef NPDF_SAFEC_H_
#define NPDF_SAFEC_H_

#if defined(__has_include)
#  if __has_include(<safec.h>)
#    include <safec.h>
#  endif
#endif

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Fallback no-op definitions (mirrors safec.h) for compilers without it. */
#ifndef __single
#define __single
#endif
#ifndef __bidi_indexable
#define __bidi_indexable
#endif
#ifndef __unsafe_indexable
#define __unsafe_indexable
#endif
#ifndef __counted_by
#define __counted_by(N)
#endif
#ifndef __counted_by_or_null
#define __counted_by_or_null(N)
#endif
#ifndef __sized_by
#define __sized_by(N)
#endif
#ifndef __sized_by_or_null
#define __sized_by_or_null(N)
#endif
#ifndef __null_terminated
#define __null_terminated
#endif
#ifndef __unsafe_forge_single
#define __unsafe_forge_single(T, P) ((T)(P))
#endif
#ifndef __unsafe_forge_bidi_indexable
#define __unsafe_forge_bidi_indexable(T, P, S) ((void)(S), (T)(P))
#endif
#ifndef __unsafe_forge_terminated_by
#define __unsafe_forge_terminated_by(T, P, E) ((T)(P))
#endif
#ifndef __unsafe_forge_null_terminated
#define __unsafe_forge_null_terminated(T, P) ((T)(P))
#endif
#ifndef __counted_by_or_null
/* already defined above */
#endif
/* _Nullable/_Nonnull are compiler builtins in clang/safecc; do not macro-define
 * them away. For plain GCC (old), they are harmless if undefined in practice,
 * but we leave them undefined rather than emptying a builtin. */
#ifndef __clang__
#  ifndef _Nullable
#    define _Nullable
#  endif
#  ifndef _Nonnull
#    define _Nonnull
#  endif
#endif
#ifndef _Owned
#define _Owned
#endif
#ifndef _Unchecked
#define _Unchecked
#endif
#ifndef _Static
#define _Static
#endif
#ifndef _Noescape
#define _Noescape
#endif
#ifndef _Until_next_call
#define _Until_next_call
#endif
#ifndef _View
#define _View
#endif
#ifndef __unsafe
#define __unsafe
#endif
#ifndef _Take
/* Move semantics: return the value and leave the source null, matching the
 * Safe-C builtin. Without this, `_Take(src.field); free(...)` patterns would
 * double-free under plain compilers because the field would keep the pointer. */
#define _Take(lv) __extension__({ __typeof__(lv) *_npdf_take_p_ = &(lv); \
    __typeof__(lv) _npdf_take_v_ = *_npdf_take_p_; *_npdf_take_p_ = 0; \
    _npdf_take_v_; })
#endif
#ifndef _Empties
#define _Empties
#endif
#ifndef _Set
#define _Set(ptr, count, new_ptr, new_count) \
  ((void)((ptr) = (new_ptr), (count) = (new_count)))
#endif
#ifndef _Slice
#define _Slice(T, name, base, offset, count) \
  T *name = (base) + (offset)
#endif
#ifndef __null_terminated_to_indexable
#define __null_terminated_to_indexable(P) (P)
#endif
#ifndef __unsafe_null_terminated_to_indexable
#define __unsafe_null_terminated_to_indexable(P) (P)
#endif
#ifndef _No_bounds_checks
#define _No_bounds_checks
#endif


/* Forge a __bidi_indexable view from a raw buffer. Safe C's builtin bounds
 * are measured in bytes; NPDF_VIEW takes an element count like the callers
 * in this code base do. */
#ifndef NPDF_VIEW
#if defined(__SAFE_C__)
#define NPDF_VIEW(T, P, N) \
  ((T __bidi_indexable)__builtin_unsafe_forge_bidi_indexable( \
      (P), (size_t)(N) * sizeof(*((T)0))))
#else
/* Plain C: no bounds, but still evaluate N so sizes computed only for the
 * view are not reported unused. */
#define NPDF_VIEW(T, P, N) ((void)(N), (T)(P))
#endif
#endif


#if defined(__SAFE_C__)
__unsafe static inline const uint8_t *__bidi_indexable npdf_bytes_view(
    const void *_Nullable p, size_t n) {
  return NPDF_VIEW(const uint8_t *, p, n ? n : 1);
}
__unsafe static inline uint8_t *__bidi_indexable npdf_mut_bytes_view(
    void *_Nullable p, size_t n) {
  return NPDF_VIEW(uint8_t *, p, n ? n : 1);
}
static inline const char *__bidi_indexable npdf_chars_view(
    const void *_Nullable p, size_t n) {
  return (const char *)npdf_bytes_view(p, n);
}
static inline char *__bidi_indexable npdf_mut_chars_view(
    void *_Nullable p, size_t n) {
  return (char *)npdf_mut_bytes_view(p, n);
}
static inline void npdf_memcpy_bytes(void *dst, const void *src, size_t n) {
  if (n == 0) return;
  uint8_t *__bidi_indexable d = npdf_mut_bytes_view(dst, n);
  const uint8_t *__bidi_indexable s = npdf_bytes_view(src, n);
  memcpy(d, s, n);
}
static inline void npdf_memmove_bytes(void *dst, const void *src, size_t n) {
  if (n == 0) return;
  uint8_t *__bidi_indexable d = npdf_mut_bytes_view(dst, n);
  const uint8_t *__bidi_indexable s = npdf_bytes_view(src, n);
  memmove(d, s, n);
}
static inline void npdf_memset_bytes(void *dst, int c, size_t n) {
  if (n == 0) return;
  memset(npdf_mut_bytes_view(dst, n), c, n);
}
static inline int npdf_memcmp_bytes(const void *a, const void *b, size_t n) {
  if (n == 0) return 0;
  const uint8_t *__bidi_indexable av = npdf_bytes_view(a, n);
  const uint8_t *__bidi_indexable bv = npdf_bytes_view(b, n);
  return memcmp(av, bv, n);
}
#else
static inline const uint8_t *npdf_bytes_view(const void *p, size_t n) {
  (void)n;
  return (const uint8_t *)p;
}
static inline uint8_t *npdf_mut_bytes_view(void *p, size_t n) {
  (void)n;
  return (uint8_t *)p;
}
static inline const char *npdf_chars_view(const void *p, size_t n) {
  (void)n;
  return (const char *)p;
}
static inline char *npdf_mut_chars_view(void *p, size_t n) {
  (void)n;
  return (char *)p;
}
static inline void npdf_memcpy_bytes(void *dst, const void *src, size_t n) {
  memcpy(dst, src, n);
}
static inline void npdf_memmove_bytes(void *dst, const void *src, size_t n) {
  memmove(dst, src, n);
}
static inline void npdf_memset_bytes(void *dst, int c, size_t n) {
  memset(dst, c, n);
}
static inline int npdf_memcmp_bytes(const void *a, const void *b, size_t n) {
  return memcmp(a, b, n);
}
#endif

#endif /* NPDF_SAFEC_H_ */
