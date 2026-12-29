/* SPDX-License-Identifier: Apache-2.0
 * npdf-imap — Pure C11 hash map implementation
 */
#include "npdf-imap.h"

#include <stdlib.h>
#include <string.h>

static uint64_t npdf_imap_hash(uint64_t key) {
  /* Murmur3 fmix64. */
  key ^= key >> 33;
  key *= 0xff51afd7ed558ccdULL;
  key ^= key >> 33;
  key *= 0xc4ceb9fe1a85ec53ULL;
  key ^= key >> 33;
  return key;
}

static int npdf_imap_grow(npdf_imap *m) {
  size_t new_capacity = m->capacity ? m->capacity * 2 : 16;
  if (new_capacity < m->capacity) {
    /* capacity doubling wrapped; map cannot grow further */
    return 0;
  }
  npdf_imap_slot *_Owned _Nullable new_slots =
      calloc(new_capacity, sizeof(npdf_imap_slot));
  if (!new_slots) {
    return 0;
  }
  size_t new_mask = new_capacity - 1;
  if (m->slots) {
    for (size_t i = 0; i < m->capacity; ++i) {
      const npdf_imap_slot *s = &m->slots[i];
      if (!s->used) continue;
      size_t slot = (size_t)npdf_imap_hash(s->entry.key) & new_mask;
      while (new_slots[slot].used) {
        slot = (slot + 1) & new_mask;
      }
      new_slots[slot].entry = s->entry;
      new_slots[slot].used = 1;
    }
  }
  free(_Take(m->slots));
  _Set(m->slots, m->capacity, new_slots, new_capacity);
  m->mask = new_mask;
  return 1;
}

void npdf_imap_destroy(npdf_imap *_Empties m) {
  free(_Take(m->slots));
}


int npdf_imap_set(npdf_imap *m, uint64_t key, uint64_t v0, uint64_t v1) {
  if ((m->count + 1) * 4 >= m->capacity * 3) {
    if (!npdf_imap_grow(m)) {
      return 0;
    }
  }
  size_t slot = (size_t)npdf_imap_hash(key) & m->mask;
  if (!m->slots) {
    return 0;
  }
  while (m->slots[slot].used && m->slots[slot].entry.key != key) {
    slot = (slot + 1) & m->mask;
  }
  if (!m->slots[slot].used) {
    m->slots[slot].used = 1;
    m->slots[slot].entry.key = key;
    m->count++;
  }
  m->slots[slot].entry.v0 = v0;
  m->slots[slot].entry.v1 = v1;
  return 1;
}

const npdf_imap_entry *_Nullable npdf_imap_get(const npdf_imap *m, uint64_t key) {
  if (m->capacity == 0) {
    return NULL;
  }
  size_t slot = (size_t)npdf_imap_hash(key) & m->mask;
  if (!m->slots) {
    return NULL;
  }
  while (m->slots[slot].used) {
    if (m->slots[slot].entry.key == key) {
      return &m->slots[slot].entry;
    }
    slot = (slot + 1) & m->mask;
  }
  return NULL;
}

int npdf_imap_contains(const npdf_imap *m, uint64_t key) {
  return npdf_imap_get(m, key) != NULL;
}

size_t npdf_imap_count(const npdf_imap *m) { return m->count; }

int npdf_imap_first(const npdf_imap *m, size_t *slot) {
  *slot = 0;
  return npdf_imap_next(m, slot);
}

int npdf_imap_next(const npdf_imap *m, size_t *slot) {
  if (!m->slots) {
    return 0;
  }
  while (*slot < m->capacity) {
    if (m->slots[*slot].used) {
      return 1;
    }
    (*slot)++;
  }
  return 0;
}

const npdf_imap_entry *_Nullable npdf_imap_entry_at(const npdf_imap *m, size_t slot) {
  if (!m->slots || slot >= m->capacity) {
    return NULL;
  }
  return &m->slots[slot].entry;
}
