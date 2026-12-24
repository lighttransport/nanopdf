/* SPDX-License-Identifier: Apache-2.0
 * npdf-cmap.h - the encodings of composite fonts (PDF 32000-1, 9.7.5): from codes of one to
 * four bytes to glyph numbers (CIDs), and what characters the glyphs of the common Chinese,
 * Japanese and Korean collections are.
 */
#ifndef NPDF_CMAP_H_
#define NPDF_CMAP_H_
#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"

typedef struct {
  uint32_t lo, hi, cid;
  uint32_t len; /* of the codes, in bytes */
} npdf_cmap_range;
typedef struct {
  uint32_t lo, hi;
  unsigned len;
} npdf_codespace;

enum { NPDF_CMAP_LAYERS = 8, NPDF_CMAP_SPACES = 64 };
typedef struct {
  /* Sorted ranges, in layers of which a later one goes before those that it is based on. */
  size_t range_cap;
  npdf_cmap_range *_Nullable _Owned __counted_by_or_null(range_cap) ranges;
  size_t layer_end[NPDF_CMAP_LAYERS];
  size_t layer_count;
  npdf_codespace spaces[NPDF_CMAP_SPACES];
  size_t space_count;
  int identity;   /* codes without a range are the CID */
  int vertical;
  int collection; /* of the glyphs, 0 = not known */
} npdf_cmap;

/* Load a predefined encoding such as "90ms-RKSJ-H" or "Identity-V" into `map`, which is
 * overwritten. Returns 0 if there is no such encoding. */
int npdf_cmap_predefined(const char *__null_terminated _Noescape name, npdf_cmap *map);
/* Read an encoding that is embedded in a file on top of what `map` has, which is all zero or
 * the encoding that it is based on. Damaged ones give what can be read. Returns 0 only if
 * there is no memory. */
int npdf_cmap_parse(const uint8_t *__counted_by(size) data, size_t size, npdf_cmap *map);
void npdf_cmap_destroy(npdf_cmap *_Empties map);

/* Take the next code from a string of n > 0 bytes. Returns how many bytes it has. A code
 * without a glyph gets CID 0. */
size_t npdf_cmap_next(const npdf_cmap *map, const uint8_t *__counted_by(n) s, size_t n,
                      uint32_t *code, uint32_t *cid);

/* Number of a collection by its /Ordering, such as "Japan1", or 0. */
int npdf_collection_find(const uint8_t *__counted_by(n) ordering, size_t n);
/* The characters of all glyphs of a collection. */
typedef struct {
  size_t size;
  uint8_t *_Nullable _Owned __counted_by_or_null(size) data;
} npdf_collection_text;
int npdf_collection_load(int collection, npdf_collection_text *out);
/* UTF-8 of a glyph into `out`, ending in 0; one glyph can stand for several characters.
 * Returns the length, or 0 if it is not known. */
size_t npdf_collection_get(const npdf_collection_text *t, uint32_t cid, char out[64]);

#endif
