/* SPDX-License-Identifier: Apache-2.0
 * npdf-imap.h — Pure C11 uint64→{uint64,uint64} hash map (open addressing)
 *
 * Replacement for the C++ std::unordered_map<uint64_t,...> caches in the
 * object/xref layer. Values are a fixed pair of uint64s so a single map
 * serves offsets, object-stream entries, and cache indexes. No deletions:
 * entries are only inserted and looked up (and the whole map destroyed).
 */
#ifndef NANOPDF_IMAP_H_
#define NANOPDF_IMAP_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint64_t key;
  uint64_t v0;
  uint64_t v1;
} npdf_imap_entry;

typedef struct {
  npdf_imap_entry *_Nullable _Owned _Unchecked entries; /* capacity entries */
  /* Keep occupancy out of the entry.  An inline flag would round the
   * 24-byte payload up to 32 bytes on wasm32 and 64-bit native targets. */
  unsigned char *_Nullable _Owned _Unchecked used; /* capacity bytes */
  size_t count;
  size_t capacity; /* power of two */
  size_t mask;
} npdf_imap;

__unsafe void npdf_imap_init(npdf_imap *m);
__unsafe void npdf_imap_destroy(npdf_imap *m);

/* Insert or overwrite (key → v0,v1). Returns 1 on success, 0 on OOM. */
__unsafe int npdf_imap_set(npdf_imap *m, uint64_t key, uint64_t v0, uint64_t v1);

/* Lookup; returns a pointer to the entry, or NULL. */
__unsafe const npdf_imap_entry *_Nullable npdf_imap_get(const npdf_imap *m, uint64_t key);

int npdf_imap_contains(const npdf_imap *m, uint64_t key);
size_t npdf_imap_count(const npdf_imap *m);

/* Iteration over all used entries. `slot` starts at 0.
 * npdf_imap_next returns 0 once no more used entries are found. */
int npdf_imap_first(const npdf_imap *m, size_t *slot);
__unsafe int npdf_imap_next(const npdf_imap *m, size_t *slot);
__unsafe const npdf_imap_entry *_Nullable npdf_imap_entry_at(const npdf_imap *m, size_t slot);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_IMAP_H_ */
