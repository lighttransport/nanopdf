/*
 * lightvg/safec_compat.h — Safe C annotations that vanish elsewhere
 *
 * safecc (https://github.com/safe-c-project/safe-c) checks ownership, borrows
 * and bounds from these. Every other compiler sees plain C or C++.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LIGHTVG_SAFEC_COMPAT_H
#define LIGHTVG_SAFEC_COMPAT_H

#ifdef __SAFE_C__
#  define LVG_NULLABLE    _Nullable              /* may be NULL                */
#  define LVG_OWNED       _Owned                 /* must be freed or given away */
#  define LVG_COUNTED(n)  __counted_by(n)        /* points to n elements        */
#  define LVG_SPAN        __bidi_indexable      /* carries its own bounds     */
#  define LVG_EMPTIES     _Empties              /* callee frees all it owns   */
#  define LVG_VIEW        _View                  /* struct that borrows         */
#  define LVG_STATIC      _Static                /* literal or global           */
/* Move an owner out of a field. Only Safe C clears the field, so code that
 * uses the field again must set it itself. */
#  define LVG_TAKE(p)     _Take(p)
/* Set a counted pointer and its count together. */
#  define LVG_SET(p, n, new_p, new_n) _Set(p, n, new_p, new_n)
#else
#  define LVG_NULLABLE
#  define LVG_OWNED
#  define LVG_COUNTED(n)
#  define LVG_SPAN
#  define LVG_EMPTIES
#  define LVG_VIEW
#  define LVG_STATIC
#  define LVG_TAKE(p)     (p)
#  define LVG_SET(p, n, new_p, new_n) ((void)((p) = (new_p), (n) = (new_n)))
#endif

/* Pluggable backends keep a table and untyped state in the canvas, which Safe
 * C cannot check, so its build leaves them out. This changes the layout of
 * lvg_canvas_t: code that links a library built by safecc from another
 * compiler must define LVG_HAVE_BACKENDS=0 as well. */
#ifndef LVG_HAVE_BACKENDS
#  ifdef __SAFE_C__
#    define LVG_HAVE_BACKENDS 0
#  else
#    define LVG_HAVE_BACKENDS 1
#  endif
#endif

#endif /* LIGHTVG_SAFEC_COMPAT_H */
