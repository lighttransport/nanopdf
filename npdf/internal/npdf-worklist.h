/* SPDX-License-Identifier: Apache-2.0
 * npdf-worklist.h — heap worklist used to turn recursive walks into loops.
 *
 * Every traversal that used to recurse over values, page trees or resource
 * graphs uses this list instead. Storage is bounded by a caller-supplied
 * limit (0 = the default) and every growth step is overflow checked, so a
 * deep attacker input fails cleanly instead of exhausting the C stack.
 */
#ifndef NPDF_WORKLIST_H_
#define NPDF_WORKLIST_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  size_t capacity;
  uintptr_t *_Nullable _Owned __counted_by_or_null(capacity) items;
  size_t count;
  size_t limit; /* 0 = NPDF_WORKLIST_DEFAULT_LIMIT */
} npdf_worklist;

#define NPDF_WORKLIST_DEFAULT_LIMIT ((size_t)1 << 22)

void npdf_worklist_init(npdf_worklist *w, size_t limit);
/* Push one word. Returns 1 on success, 0 on overflow/OOM/limit. */
int npdf_worklist_push(npdf_worklist *w, uintptr_t value);
/* Pop one word; caller must check count first. */
uintptr_t npdf_worklist_pop(npdf_worklist *w);
/* Drop all entries but keep the allocation. */
void npdf_worklist_clear(npdf_worklist *w);
void npdf_worklist_destroy(npdf_worklist *_Empties w);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_WORKLIST_H_ */
