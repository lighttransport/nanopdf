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
  npdf_imap_entry *new_entries =
      (npdf_imap_entry *)calloc(new_capacity, sizeof(npdf_imap_entry));
  if (!new_entries) {
    return 0;
  }
  unsigned char *new_used = (unsigned char *)calloc(new_capacity, 1);
  if (!new_used) {
    free(new_entries);
    return 0;
  }
  size_t new_mask = new_capacity - 1;
  for (size_t i = 0; i < m->capacity; ++i) {
    const npdf_imap_entry *e = &m->entries[i];
    if (!m->used[i]) {
      continue;
    }
    size_t slot = (size_t)npdf_imap_hash(e->key) & new_mask;
    while (new_used[slot]) {
      slot = (slot + 1) & new_mask;
    }
    new_entries[slot] = *e;
    new_used[slot] = 1;
  }
  free(m->entries);
  free(m->used);
  m->entries = new_entries;
  m->used = new_used;
  m->capacity = new_capacity;
  m->mask = new_mask;
  return 1;
}

void npdf_imap_init(npdf_imap *m) {
  memset(m, 0, sizeof(*m));
}

void npdf_imap_destroy(npdf_imap *m) {
  free(m->entries);
  free(m->used);
  memset(m, 0, sizeof(*m));
}

int npdf_imap_set(npdf_imap *m, uint64_t key, uint64_t v0, uint64_t v1) {
  if ((m->count + 1) * 4 >= m->capacity * 3) {
    if (!npdf_imap_grow(m)) {
      return 0;
    }
  }
  size_t slot = (size_t)npdf_imap_hash(key) & m->mask;
  while (m->used[slot] && m->entries[slot].key != key) {
    slot = (slot + 1) & m->mask;
  }
  if (!m->used[slot]) {
    m->used[slot] = 1;
    m->entries[slot].key = key;
    m->count++;
  }
  m->entries[slot].v0 = v0;
  m->entries[slot].v1 = v1;
  return 1;
}

const npdf_imap_entry *npdf_imap_get(const npdf_imap *m, uint64_t key) {
  if (m->capacity == 0) {
    return NULL;
  }
  size_t slot = (size_t)npdf_imap_hash(key) & m->mask;
  while (m->used[slot]) {
    if (m->entries[slot].key == key) {
      return &m->entries[slot];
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
  while (*slot < m->capacity) {
    if (m->used[*slot]) {
      return 1;
    }
    (*slot)++;
  }
  return 0;
}

const npdf_imap_entry *npdf_imap_entry_at(const npdf_imap *m, size_t slot) {
  return &m->entries[slot];
}
