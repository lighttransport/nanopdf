/* SPDX-License-Identifier: Apache-2.0
 * npdf-worklist — heap worklist for iterative tree/graph walks.
 */
#include "npdf-worklist.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-safemath.h"
#include "npdf-safec.h"

__unsafe static void npdf_worklist_zero(npdf_worklist *w) {
  memset(w, 0, sizeof(*w));
}

void npdf_worklist_init(npdf_worklist *w, size_t limit) {
  if (!w) return;
  npdf_worklist_zero(w);
  w->limit = limit;
}

int npdf_worklist_push(npdf_worklist *w, uintptr_t value) {
  if (!w) return 0;
  size_t limit = w->limit ? w->limit : NPDF_WORKLIST_DEFAULT_LIMIT;
  if (w->count >= limit) return 0;
  if (w->count >= w->capacity) {
    size_t cap = w->capacity ? w->capacity : 32;
    while (cap < w->count + 1) {
      size_t grown;
      if (!npdf_size_mul(cap, 2, &grown) || grown < cap) return 0;
      cap = grown;
    }
    if (cap > limit) cap = limit;
    size_t bytes = 0;
    if (!npdf_size_mul(cap, sizeof(uintptr_t), &bytes)) return 0;
    uintptr_t *_Owned _Nullable grown = (uintptr_t *)calloc(cap, sizeof(uintptr_t));
    if (!grown) return 0;
    if (w->items && w->count) {
      size_t used = 0;
      if (!npdf_size_mul(w->count, sizeof(uintptr_t), &used)) {
        free(_Take(grown));
        return 0;
      }
      npdf_memcpy_bytes(grown, w->items, used);
    }
    free(_Take(w->items));
    _Set(w->items, w->capacity, _Take(grown), cap);
  }
  if (!w->items) return 0;
  w->items[w->count++] = value;
  return 1;
}

uintptr_t npdf_worklist_pop(npdf_worklist *w) {
  if (!w || !w->items || w->count == 0) return 0;
  return w->items[--w->count];
}

void npdf_worklist_clear(npdf_worklist *w) {
  if (w) w->count = 0;
}

void npdf_worklist_destroy(npdf_worklist *_Empties w) {
  free(_Take(w->items));
  w->capacity = 0;
  w->items = NULL;
  w->count = 0;
  w->limit = 0;
}
