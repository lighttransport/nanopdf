/* SPDX-License-Identifier: Apache-2.0
 * npdf-shrink.c — rewrite a PDF so that it takes less space
 *
 * Everything reachable from the catalog and the information dictionary is
 * loaded, equal objects are merged, streams are packed again, and the rest goes
 * into object streams.
 */
#include "npdf-shrink.h"
#include "npdf-worklist.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-cff.h"
#include "npdf-content.h"
#include "npdf-document.h"
#include "npdf-encodings.h"
#include "npdf-flate.h"
#include "npdf-font-subset.h"
#include "npdf-font.h"
#include "npdf-forms.h"
#include "npdf-imap.h"
#include "npdf-jpeg-write.h"
#include "ncrypto/nc_aes.h"
#include "ncrypto/nc_hash.h"
#include "npdf-security.h"
#include "npdf-text-util.h"
#include "npdf-xmp.h"

#define SHRINK_MAX_DEPTH 64
#define SHRINK_MERGE_PASSES 8
#define SHRINK_PER_STREAM 200 /* objects in one object stream */
/* Looking for an object that no xref lists reads the whole file; stop doing
 * that after this many bytes. */
#define SHRINK_SEARCH_BYTES ((size_t)1 << 30)

/* Content read to find out how large images are drawn. */
#define SHRINK_SCAN_BYTES ((size_t)256 << 20)

typedef struct {
  uint64_t key;
  npdf_value value;
  npdf_flate_out packed; /* new stream data; none: the data in `value` */
  uint8_t digest[NC_SHA256_LEN]; /* of the original stream data */
  size_t same_as; /* index of the object this one is a copy of, or its own */
  uint32_t number;
  size_t offset;  /* in the file, or the index in the object stream */
  uint32_t container; /* number of the object stream, or 0 */
  int plain; /* leave the data alone */
  /* images: the largest size drawn, in points */
  double drawn_width, drawn_height;
  int keep_image; /* also used where the size is not known */
  int scanned;    /* forms: drawn by a page */
} shrink_object;

typedef struct {
  size_t *_Owned _Nullable __counted_by_or_null(cap) items;
  size_t cap;
} size_vec;

typedef struct {
  npdf_simple_text *_Owned _Nullable __counted_by_or_null(cap) items;
  size_t cap;
} simple_text_vec;

typedef struct {
  float *_Owned _Nullable __counted_by_or_null(cap) items;
  size_t cap;
} float_vec;

typedef struct {
  double *_Owned _Nullable __counted_by_or_null(cap) items;
  size_t cap;
} double_vec;

typedef struct {
  npdf_document *_Nullable _Unchecked doc;
  shrink_object *_Owned _Nullable __counted_by_or_null(capacity) objects;
  size_t count, capacity;
  npdf_imap index;   /* key -> index + 1, 0 for objects that do not exist */
  npdf_imap defined; /* keys the file defines */
  size_t searched, file_size;
  size_t scan_budget; /* bytes of content left to read */
  int scan_failed;
  int encrypted; /* the result is, as `like` is */
  npdf_document *_Nullable _Unchecked like; /* the input, or another file; NULL: `fresh` */
  npdf_security fresh; /* with new passwords */
  int allow_signed;
  uint32_t encrypt_number; /* of the /Encrypt dictionary in the result */
  const char *_Nullable _Unchecked __null_terminated error;
} shrink;

static shrink_object *__bidi_indexable objects_of(const shrink *s) {
  __unsafe { return s->objects; }
}

static uint64_t key_of(const npdf_value *ref) {
  return (uint64_t)ref->ref.object_number << 32 | ref->ref.generation;
}

static int has_name(const npdf_value *_Nullable v, const char *__null_terminated name) {
  const char *_Nullable __null_terminated n = v ? npdf_value_name(v) : NULL;
  return n && strcmp(n, name) == 0;
}

/* --- encryption: objects are kept decrypted until they are written --- */

/* Takes over `data` from malloc. What was there may belong to the document. */
__unsafe static void set_data(npdf_value *v, void *_Nullable _Unchecked data, size_t size) {
  if (!(v->flags & NPDF_VALUE_FLAG_BORROWED_STREAM_DATA)) free(v->stream.data);
  v->flags &= (uint16_t)~NPDF_VALUE_FLAG_BORROWED_STREAM_DATA;
  v->stream.data = npdf_mut_bytes_view(data, size);
  v->stream.size = size;
}

/* How the result is encrypted. */
static const npdf_security *target_security(const shrink *s) {
  __unsafe {
    if (s->like) return npdf_document_security(s->like);
  }
  return &s->fresh;
}

/* Stream data, decrypted or encrypted as object `number`. */
__unsafe static int crypt_data(const shrink *s, npdf_value *v, uint32_t number,
                               uint16_t generation, int encrypting) {
  const npdf_security *sec = encrypting ? target_security(s) : npdf_document_security(s->doc);
  char filter[32];
  if (!npdf_security_stream_filter(sec, npdf_value_stream_dict_const(v), filter)) return 1;
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t n = npdf_value_stream_size(v), size = 0;
  const uint8_t *__bidi_indexable data = npdf_bytes_view(npdf_value_stream_data(v), n);
  int ok = encrypting ? npdf_security_encrypt(sec, data, n, number, generation, filter, 0, &out,
                                              &size)
                      : npdf_security_decrypt_stream(sec, data, n, number, generation, filter,
                                                     &out, &size);
  if (!ok || !out) {
    free(out);
    return 0;
  }
  set_data(v, out, size);
  return 1;
}

/* --- collecting the objects in use --- */

__unsafe static int add_object(shrink *s, uint64_t key) {
  if (npdf_imap_contains(&s->index, key)) return 1;
  uint32_t number = (uint32_t)(key >> 32);
  uint16_t generation = (uint16_t)key;
  int defined = npdf_imap_contains(&s->defined, key) ||
                npdf_imap_contains(&s->defined, (uint64_t)number << 32);
  const int remade = npdf_document_is_repaired(s->doc) == 2;
  if (!defined && (number == 0 || !remade)) { /* loading would search the file */
    if (number == 0 || s->searched >= SHRINK_SEARCH_BYTES)
      return npdf_imap_set(&s->index, key, 0, 0);
    s->searched += s->file_size;
  }
  npdf_resolved_object r;
  if (!npdf_document_load_object(s->doc, number, generation, &r)) {
    npdf_resolved_object_destroy(&r);
    /* A reference to nothing is null. An object that is there but unreadable
     * might be fine in another reader, so do not drop it, unless the file is
     * damaged so much that other readers would hardly open it. */
    if (!defined || remade) return npdf_imap_set(&s->index, key, 0, 0);
    s->error = "an object cannot be read";
    return 0;
  }
  if (s->count == s->capacity) {
    size_t grown = s->capacity ? s->capacity * 2 : 256;
    shrink_object *p = grown > SIZE_MAX / sizeof(*p)
                           ? NULL
                           : (shrink_object *)realloc(s->objects, grown * sizeof(*p));
    if (!p) {
      npdf_resolved_object_destroy(&r);
      return 0;
    }
    s->capacity = grown;
    s->objects = p;
  }
  shrink_object *o = &objects_of(s)[s->count];
  npdf_memset_bytes(o, 0, sizeof(*o));
  npdf_value_init(&o->value);
  npdf_value_move(&o->value, &r.value);
  npdf_resolved_object_destroy(&r);
  o->key = key;
  o->same_as = s->count++;
  if (npdf_document_has_encryption(s->doc) && o->value.kind == NPDF_VALUE_STREAM) {
    if (!crypt_data(s, &o->value, number, o->value.generation, 0)) {
      s->error = "an object cannot be read";
      return 0;
    }
    o->value.object_number = 0; /* so that nothing decrypts it again */
  }
  return npdf_imap_set(&s->index, key, s->count, 0);
}

/* Add the objects a value refers to. Iterative over the value tree. */
__unsafe static int add_references(shrink *s, const npdf_value *v, int depth) {
  if (depth > SHRINK_MAX_DEPTH) {
    s->error = "nested too deeply";
    return 0;
  }
  npdf_worklist work;
  npdf_worklist_init(&work, (size_t)1 << 20);
  if (!npdf_worklist_push(&work, (uintptr_t)v)) {
    npdf_worklist_destroy(&work);
    s->error = "out of memory";
    return 0;
  }
  int ok = 1;
  while (work.count && ok) {
    const npdf_value *cur =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&work));
    if (cur->kind == NPDF_VALUE_REFERENCE) {
      ok = add_object(s, key_of(cur));
    } else if (cur->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(cur);
      for (size_t i = n; i > 0; --i) {
        const npdf_value *item = npdf_value_array_get_const(cur, i - 1);
        if (item && !npdf_worklist_push(&work, (uintptr_t)item)) {
          ok = 0;
          break;
        }
      }
    } else if (cur->kind == NPDF_VALUE_DICT) {
      if (!s->allow_signed && npdf_value_dict_get_const(cur, "ByteRange")) {
        s->error = "the file is signed";
        ok = 0;
      } else {
        size_t n = npdf_value_dict_length(cur);
        const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(cur);
        for (size_t i = n; i > 0 && e; --i) {
          if (!npdf_worklist_push(&work, (uintptr_t)&e[i - 1].value)) {
            ok = 0;
            break;
          }
        }
      }
    } else if (cur->kind == NPDF_VALUE_STREAM) {
      const npdf_value *dict = npdf_value_stream_dict_const(cur);
      if (dict && !npdf_worklist_push(&work, (uintptr_t)dict)) ok = 0;
    }
  }
  npdf_worklist_destroy(&work);
  return ok;
}

static int set_null(npdf_value *dict, const char *__null_terminated _Noescape key) {
  npdf_value none;
  npdf_value_init(&none);
  npdf_value_set_null(&none);
  int ok = !npdf_value_dict_get_const(dict, key) || npdf_value_dict_set(dict, key, &none);
  npdf_value_destroy(&none);
  return ok;
}

/* Everything reachable, breadth first. */
static int collect(shrink *s, uint64_t root, uint64_t info) {
  if (!add_object(s, root)) return 0;
  if (s->count == 0) { /* everything else hangs on it */
    s->error = "an object cannot be read";
    return 0;
  }
  if (info && !add_object(s, info)) return 0;
  for (size_t i = 0; i < s->count; ++i) {
    npdf_value v; /* the array may move meanwhile */
    npdf_value_init(&v);
    npdf_value_move(&v, &objects_of(s)[i].value);
    int ok = 1;
    if (v.kind == NPDF_VALUE_STREAM) {
      npdf_value *dict = npdf_value_stream_dict(&v);
      /* written anew */
      ok = dict && set_null(dict, "Length");
      size_t n = npdf_value_stream_size(&v);
      nc_sha256(npdf_bytes_view(npdf_value_stream_data(&v), n), n, objects_of(s)[i].digest);
    }
    ok = ok && add_references(s, &v, 0);
    npdf_value_move(&objects_of(s)[i].value, &v);
    if (!ok) return 0;
  }
  return 1;
}

/* --- merging equal objects --- */

/* Whether two equal objects of this kind can become one. Pages, annotations,
 * fields, layers and structure elements are told apart by their number. */
static int can_merge(const npdf_value *v) {
  if (v->kind == NPDF_VALUE_STREAM) {
    const npdf_value *d = npdf_value_stream_dict_const(v);
    return d && !npdf_value_dict_get_const(d, "StructParents") &&
           !npdf_value_dict_get_const(d, "StructParent");
  }
  if (v->kind == NPDF_VALUE_DICT) {
    const npdf_value *type = npdf_value_dict_get_const(v, "Type");
    return has_name(type, "Font") || has_name(type, "FontDescriptor") ||
           has_name(type, "ExtGState") || has_name(type, "Encoding");
  }
  if (v->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(v) > 0) {
    /* color spaces and widths */
    const npdf_value *first = npdf_value_array_get_const(v, 0);
    return first && (first->kind == NPDF_VALUE_NAME || first->kind == NPDF_VALUE_NUMBER);
  }
  return 0;
}

static size_t find_same(const shrink *s, size_t i) {
  const shrink_object *__bidi_indexable o = objects_of(s);
  while (o[i].same_as != i) i = o[i].same_as;
  return i;
}

/* A digest over the object with its references mapped by `index`. */
static int object_digest(const shrink *s, const shrink_object *o, npdf_buffer *b,
                         uint8_t out[NC_SHA256_LEN]) {
  int stream = o->value.kind == NPDF_VALUE_STREAM;
  b->size = 0;
  npdf_buffer_puts(b, stream ? "S" : "V");
  if (stream) npdf_buffer_append(b, o->digest, sizeof(o->digest));
  const npdf_value *v = stream ? npdf_value_stream_dict_const(&o->value) : &o->value;
  if (!v || !npdf_value_serialize_renumbered(v, &s->index, b)) return 0;
  nc_sha256(npdf_bytes_view(b->data, b->size), b->size, out);
  return 1;
}

/* Objects that refer to merged ones may have become equal, so repeat. */
__unsafe static int merge(shrink *s, size_t *merged) {
  shrink_object *__bidi_indexable o = objects_of(s);
  size_t bytes = s->count * NC_SHA256_LEN;
  uint8_t *digests = (uint8_t *)malloc(bytes);
  if (!digests) return 0;
  uint8_t *__bidi_indexable d = npdf_mut_bytes_view(digests, bytes);
  npdf_buffer b = {0};
  int ok = 1, more = 1;
  for (int pass = 0; ok && more && pass < SHRINK_MERGE_PASSES; ++pass) {
    npdf_imap seen = {0};
    more = 0;
    for (size_t i = 0; ok && i < s->count; ++i) {
      if (o[i].same_as != i || !can_merge(&o[i].value)) continue;
      uint8_t *__bidi_indexable mine = d + i * NC_SHA256_LEN;
      ok = object_digest(s, &o[i], &b, npdf_mut_bytes_view(mine, NC_SHA256_LEN));
      if (!ok) break;
      uint64_t short_digest = 0;
      for (int k = 0; k < 8; ++k) short_digest = short_digest << 8 | mine[k];
      const npdf_imap_entry *found = npdf_imap_get(&seen, short_digest);
      if (!found) {
        ok = npdf_imap_set(&seen, short_digest, i, 0);
      } else if (memcmp(d + (size_t)found->v0 * NC_SHA256_LEN, mine, NC_SHA256_LEN) == 0) {
        o[i].same_as = (size_t)found->v0;
        ++*merged;
        more = 1;
      }
    }
    npdf_imap_destroy(&seen);
    for (size_t i = 0; ok && more && i < s->count; ++i)
      if (o[i].same_as != i) ok = npdf_imap_set(&s->index, o[i].key, find_same(s, i) + 1, 0);
  }
  free(b.data);
  free(digests);
  return ok;
}

/* --- packing streams --- */

static int int_entry(const npdf_value *dict, const char *__null_terminated _Noescape key) {
  const npdf_value *v = npdf_value_dict_get_const(dict, key);
  if (!v || v->kind != NPDF_VALUE_NUMBER) return 0;
  int64_t n = npdf_value_as_integer(v);
  return n > 0 && n < 1 << 20 ? (int)n : 0;
}

__unsafe static int has_reference(const npdf_value *_Nullable v) {
  if (!v) return 0;
  npdf_worklist work;
  npdf_worklist_init(&work, (size_t)1 << 18);
  if (!npdf_worklist_push(&work, (uintptr_t)v)) {
    npdf_worklist_destroy(&work);
    return 0;
  }
  int found = 0;
  while (work.count && !found) {
    const npdf_value *cur =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&work));
    if (cur->kind == NPDF_VALUE_REFERENCE) {
      found = 1;
    } else if (cur->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(cur);
      for (size_t i = n; i > 0; --i) {
        const npdf_value *item = npdf_value_array_get_const(cur, i - 1);
        if (item && !npdf_worklist_push(&work, (uintptr_t)item)) break;
      }
    } else if (cur->kind == NPDF_VALUE_DICT) {
      size_t n = npdf_value_dict_length(cur);
      const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(cur);
      for (size_t i = n; i > 0 && e; --i)
        if (!npdf_worklist_push(&work, (uintptr_t)&e[i - 1].value)) break;
    }
  }
  npdf_worklist_destroy(&work);
  return found;
}

static void drop(npdf_flate_out *f) {
  free(_Take(f->data));
  f->size = 0;
  f->data = NULL;
}


/* `f` becomes `better` if that is smaller. */
__unsafe static int keep_smaller(npdf_flate_out *f, npdf_flate_out *better, size_t limit) {
  int wins = better->data && better->size < limit;
  if (wins) {
    drop(f);
    npdf_memcpy_bytes(f, better, sizeof(*f));
    npdf_memset_bytes(better, 0, sizeof(*better));
  }
  drop(better);
  return wins;
}

static int set_int(npdf_value *dict, const char *__null_terminated _Noescape key, int64_t n) {
  npdf_value v;
  npdf_value_init(&v);
  npdf_value_set_integer(&v, n);
  int ok = npdf_value_dict_set(dict, key, &v);
  npdf_value_destroy(&v);
  return ok;
}

static int set_filter(npdf_value *dict, const char *__null_terminated name) {
  npdf_value v;
  npdf_value_init(&v);
  int ok = npdf_value_set_name(&v, name) && npdf_value_dict_set(dict, "Filter", &v);
  npdf_value_destroy(&v);
  return ok;
}

static int set_predictor(npdf_value *dict, int colors, int columns) {
  npdf_value v;
  npdf_value_init(&v);
  npdf_value_set_dict(&v);
  int ok = set_int(&v, "Predictor", 15) && set_int(&v, "Colors", colors) &&
           set_int(&v, "Columns", columns) && npdf_value_dict_set(dict, "DecodeParms", &v);
  npdf_value_destroy(&v);
  return ok;
}

/* Which filters a stream has: 0 none, 1 Flate alone, 2 others that only pack
 * bytes, -1 an image format or something unknown. */
static int filter_kind(const npdf_value *dict) {
  const npdf_value *f = npdf_value_dict_get_const(dict, "Filter");
  if (!f || f->kind == NPDF_VALUE_NULL) return 0;
  int array = f->kind == NPDF_VALUE_ARRAY;
  size_t n = array ? npdf_value_array_length(f) : 1;
  if (array && n == 0) return 0;
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *name = array ? npdf_value_array_get_const(f, i) : f;
    if (n == 1 && has_name(name, "FlateDecode")) return 1;
    if (!has_name(name, "FlateDecode") && !has_name(name, "LZWDecode") &&
        !has_name(name, "ASCII85Decode") && !has_name(name, "ASCIIHexDecode") &&
        !has_name(name, "RunLengthDecode"))
      return -1;
  }
  return has_reference(npdf_value_dict_get_const(dict, "DecodeParms")) ? -1 : 2;
}

/* Returns 0 only if memory runs out; data that cannot be decoded stays. */
__unsafe static int pack_stream(shrink *s, shrink_object *o) {
  npdf_value *dict = npdf_value_stream_dict(&o->value);
  size_t n = npdf_value_stream_size(&o->value);
  int kind = filter_kind(dict);
  /* The data of a stream with /F is in another file. */
  if (n == 0 || kind < 0 || npdf_value_dict_get_const(dict, "F") || o->plain) return 1;
  const uint8_t *__bidi_indexable raw = npdf_bytes_view(npdf_value_stream_data(&o->value), n);
  npdf_flate_out plain = {0}, packed = {0};
  npdf_decoded_stream decoded = {0};
  const uint8_t *__bidi_indexable bytes = raw;
  size_t size = n;
  if (kind == 1) {
    if (!npdf_flate_inflate(raw, n, &plain) || plain.size == 0) {
      drop(&plain);
      return 1;
    }
    size = plain.size;
    bytes = npdf_bytes_view(plain.data, size);
  } else if (kind == 2) {
    if (!npdf_document_decode_stream(s->doc, &o->value, 0, 0, &decoded) || decoded.size == 0) {
      npdf_decoded_stream_destroy(&decoded);
      return 1;
    }
    size = decoded.size;
    bytes = npdf_bytes_view(decoded.data, size);
  }
  int ok = 1, changed = 0;
  /* Multi-MB streams get one level-4 pass (16 probes): two level-10 (1500-probe)
   * passes plus a 5-filter PNG pass per row cost ~100 s CPU on a 1 MiB input. */
  int large = size > (1024u * 1024u);
  if (npdf_flate_deflate_level(bytes, size, large ? 4 : NPDF_FLATE_SMALLEST, &packed) &&
      keep_smaller(&o->packed, &packed, n)) {
    changed = 1;
    /* Flate data keeps its /DecodeParms: only the packing is new. */
    ok = set_filter(dict, "FlateDecode") && (kind == 1 || set_null(dict, "DecodeParms"));
  }
  const npdf_value *parms = npdf_value_dict_get_const(dict, "DecodeParms");
  int width = int_entry(dict, "Width"), height = int_entry(dict, "Height");
  size_t cells = (size_t)width * (size_t)height;
  size_t colors = cells ? size / cells : 0;
  if (!large && ok && (kind != 1 || !parms || parms->kind == NPDF_VALUE_NULL) &&
      has_name(npdf_value_dict_get_const(dict, "Subtype"), "Image") &&
      int_entry(dict, "BitsPerComponent") == 8 &&
      (colors == 1 || colors == 3 || colors == 4) && size == cells * colors) {
    npdf_flate_out rows = {0};
    if (npdf_png_filter(bytes, (size_t)width * colors, (size_t)height, colors, &rows) &&
        npdf_flate_deflate_level(npdf_bytes_view(rows.data, rows.size), rows.size,
                                 NPDF_FLATE_SMALLEST, &packed) &&
        keep_smaller(&o->packed, &packed, changed ? o->packed.size : n))
      ok = set_filter(dict, "FlateDecode") && set_predictor(dict, (int)colors, width);
    drop(&rows);
  }
  drop(&plain);
  drop(&packed);
  npdf_decoded_stream_destroy(&decoded);
  return ok;
}

/* --- images --- */

/* The object behind a value. Valid while no objects are added. */
__unsafe static const npdf_value *_Nullable follow(const shrink *s, const npdf_value *_Nullable v,
                                                   size_t *_Nullable index) {
  if (!v || v->kind != NPDF_VALUE_REFERENCE) return v;
  const npdf_imap_entry *e = npdf_imap_get(&s->index, key_of(v));
  if (!e || !e->v0) return NULL;
  if (index) *index = (size_t)e->v0 - 1;
  return &objects_of(s)[e->v0 - 1].value;
}

/* a then b */
static void multiply(const double a[6], const double b[6], double out[6]) {
  double m[6] = {a[0] * b[0] + a[1] * b[2],        a[0] * b[1] + a[1] * b[3],
                 a[2] * b[0] + a[3] * b[2],        a[2] * b[1] + a[3] * b[3],
                 a[4] * b[0] + a[5] * b[2] + b[4], a[4] * b[1] + a[5] * b[3] + b[5]};
  for (int i = 0; i < 6; ++i) out[i] = m[i];
}

static int is_op(const npdf_content_token *t,
                 const char *__counted_by(n) _Noescape name, size_t n) {
  if (!t->op || t->op_len != n) return 0;
  const char *__bidi_indexable opv = npdf_chars_view(__null_terminated_to_indexable(t->op), t->op_len);
  for (size_t i = 0; i < n; ++i)
    if (opv[i] != name[i]) return 0;
  return 1;
}

static void scan_content(shrink *s, const uint8_t *__counted_by(size) data, size_t size,
                         const npdf_value *_Nullable resources, const double matrix[6], int known,
                         int depth);

/* Note how large an XObject is drawn; `known` is 0 where `matrix` does not
 * lead to the page. */
__unsafe static void scan_xobject(shrink *s, const char *__null_terminated _Noescape name,
                                  const npdf_value *_Nullable resources, const double matrix[6],
                                  int known, int depth) {
  const npdf_value *list =
      resources ? follow(s, npdf_value_dict_get_const(resources, "XObject"), NULL) : NULL;
  size_t index = SIZE_MAX;
  const npdf_value *v =
      list && list->kind == NPDF_VALUE_DICT
          ? follow(s, npdf_value_dict_get_const(list, name), &index) : NULL;
  if (!v || v->kind != NPDF_VALUE_STREAM || index >= s->count) return;
  shrink_object *o = &objects_of(s)[index];
  const npdf_value *dict = npdf_value_stream_dict_const(v);
  if (has_name(npdf_value_dict_get_const(dict, "Subtype"), "Image")) {
    if (!known) o->keep_image = 1;
    o->drawn_width = fmax(o->drawn_width, hypot(matrix[0], matrix[1]));
    o->drawn_height = fmax(o->drawn_height, hypot(matrix[2], matrix[3]));
  } else if (has_name(npdf_value_dict_get_const(dict, "Subtype"), "Form")) {
    if (known) o->scanned = 1;
    double m[6] = {1, 0, 0, 1, 0, 0}, full[6];
    const npdf_value *fm = follow(s, npdf_value_dict_get_const(dict, "Matrix"), NULL);
    for (size_t i = 0; fm && fm->kind == NPDF_VALUE_ARRAY && i < 6; ++i) {
      const npdf_value *n = follow(s, npdf_value_array_get_const(fm, i), NULL);
      if (n && n->kind == NPDF_VALUE_NUMBER) m[i] = npdf_value_as_real(n);
    }
    multiply(m, matrix, full);
    const npdf_value *own = follow(s, npdf_value_dict_get_const(dict, "Resources"), NULL);
    if (depth >= 12) {
      s->scan_failed = 1;
      return;
    }
    npdf_decoded_stream d = {0};
    if (npdf_document_decode_stream(s->doc, v, 0, 0, &d) && d.size)
      scan_content(s, npdf_bytes_view(d.data, d.size), d.size, own ? own : resources, full, known,
                   depth + 1);
    npdf_decoded_stream_destroy(&d);
  }
}

#define SCAN_STATES 64

static void scan_content(shrink *s, const uint8_t *__counted_by(size) data, size_t size,
                         const npdf_value *_Nullable resources, const double matrix[6], int known,
                         int depth) {
  if (s->scan_failed) return;
  if (size > s->scan_budget) {
    s->scan_failed = 1;
    return;
  }
  s->scan_budget -= size;
  double saved[SCAN_STATES][6], ctm[6], args[6] = {0};
  int states = 0;
  char name[256] = "";
  for (int i = 0; i < 6; ++i) ctm[i] = matrix[i];
  npdf_parser p;
  npdf_parser_init(&p, data, size);
  while (!s->scan_failed) {
    npdf_content_token t = {0};
    if (!npdf_content_next(&p, &t) || t.kind == NPDF_CTOK_EOF) {
      npdf_content_token_destroy(&t);
      break;
    }
    if (t.kind == NPDF_CTOK_NUMBER) {
      for (int i = 0; i < 5; ++i) args[i] = args[i + 1];
      args[5] = t.number;
    } else if (t.kind == NPDF_CTOK_NAME) {
      if (t.name && strlen(t.name) >= sizeof(name)) s->scan_failed = 1;
      if (t.name) snprintf(name, sizeof(name), "%s", t.name);
    } else if (t.kind == NPDF_CTOK_OPERATOR) {
      if (is_op(&t, "q", 1)) {
        if (states == SCAN_STATES)
          s->scan_failed = 1;
        else
          for (int i = 0; i < 6; ++i) saved[states][i] = ctm[i];
        if (!s->scan_failed) ++states;
      } else if (is_op(&t, "Q", 1)) {
        if (states > 0) {
          --states;
          for (int i = 0; i < 6; ++i) ctm[i] = saved[states][i];
        }
      } else if (is_op(&t, "cm", 2)) {
        multiply(args, ctm, ctm);
      } else if (is_op(&t, "Do", 2)) {
        scan_xobject(s, name, resources, ctm, known, depth);
      } else if (is_op(&t, "BI", 2)) {
        npdf_value skipped;
        npdf_value_init(&skipped);
        npdf_content_inline_image(&p, &skipped);
        npdf_value_destroy(&skipped);
      }
    }
    npdf_content_token_destroy(&t);
  }
}

/* Find out how large the pages draw each image. */
__unsafe static void scan_pages(shrink *s) {
  const double unit[6] = {1, 0, 0, 1, 0, 0};
  uint32_t pages = npdf_document_page_count(s->doc);
  for (uint32_t i = 0; i < pages && !s->scan_failed; ++i) {
    npdf_value page;
    npdf_value_init(&page);
    if (!npdf_document_get_page(s->doc, i, &page)) {
      s->scan_failed = 1;
    } else {
      const npdf_value *node = &page, *resources = NULL;
      for (int up = 0; node && node->kind == NPDF_VALUE_DICT && !resources && up < 32; ++up) {
        resources = follow(s, npdf_value_dict_get_const(node, "Resources"), NULL);
        node = follow(s, npdf_value_dict_get_const(node, "Parent"), NULL);
      }
      double scale = npdf_dict_number(&page, "UserUnit", 1);
      const double m[6] = {scale, 0, 0, scale, 0, 0};
      npdf_decoded_stream d = {0};
      uint32_t failed = 0;
      if (npdf_page_decode_contents(s->doc, &page, &d, &failed) && d.size)
        scan_content(s, npdf_bytes_view(d.data, d.size), d.size, resources, m, 1, 0);
      if (failed) s->scan_failed = 1;
      npdf_decoded_stream_destroy(&d);
    }
    npdf_value_destroy(&page);
  }
  /* Patterns, annotations, soft masks and glyphs draw images too, at sizes
   * not looked into. */
  shrink_object *__bidi_indexable o = objects_of(s);
  for (size_t i = 0; i < s->count && !s->scan_failed; ++i) {
    if (o[i].same_as != i || o[i].scanned) continue;
    const npdf_value *v = &o[i].value;
    if (v->kind == NPDF_VALUE_STREAM) {
      const npdf_value *dict = npdf_value_stream_dict_const(v);
      if (!has_name(npdf_value_dict_get_const(dict, "Subtype"), "Form") &&
          !npdf_value_dict_get_const(dict, "PatternType"))
        continue;
      npdf_decoded_stream d = {0};
      if (npdf_document_decode_stream(s->doc, v, 0, 0, &d) && d.size)
        scan_content(s, npdf_bytes_view(d.data, d.size), d.size,
                     follow(s, npdf_value_dict_get_const(dict, "Resources"), NULL), unit, 0, 0);
      npdf_decoded_stream_destroy(&d);
    } else if (v->kind == NPDF_VALUE_DICT &&
               has_name(npdf_value_dict_get_const(v, "Subtype"), "Type3")) {
      const npdf_value *res = follow(s, npdf_value_dict_get_const(v, "Resources"), NULL);
      const npdf_value *list = res && res->kind == NPDF_VALUE_DICT
                                   ? follow(s, npdf_value_dict_get_const(res, "XObject"), NULL)
                                   : NULL;
      if (!list || list->kind != NPDF_VALUE_DICT) continue;
      size_t n = npdf_value_dict_length(list);
      const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(list);
      for (size_t k = 0; k < n && e; ++k) {
        size_t index = SIZE_MAX;
        follow(s, &e[k].value, &index);
        if (index < s->count) o[index].keep_image = 1;
      }
    }
  }
}

/* Components of a color space whose values can be averaged and stored as
 * JPEG: 1, 3, or 0 for all others. */
static int plain_colors(const shrink *s, const npdf_value *_Nullable cs) {
  cs = follow(s, cs, NULL);
  if (!cs) return 0;
  if (has_name(cs, "DeviceGray")) return 1;
  if (has_name(cs, "DeviceRGB")) return 3;
  if (cs->kind != NPDF_VALUE_ARRAY) return 0;
  const npdf_value *family = follow(s, npdf_value_array_get_const(cs, 0), NULL);
  if (has_name(family, "CalGray")) return 1;
  if (has_name(family, "CalRGB")) return 3;
  if (!has_name(family, "ICCBased")) return 0;
  const npdf_value *profile = follow(s, npdf_value_array_get_const(cs, 1), NULL);
  if (!profile || profile->kind != NPDF_VALUE_STREAM) return 0;
  const npdf_value *dict = npdf_value_stream_dict_const(profile);
  int n = dict ? int_entry(dict, "N") : 0;
  return n == 1 || n == 3 ? n : 0;
}

/* One row of `from`, `step` values per pixel, averaged to `columns` pixels. */
static void average_row(const uint8_t *__bidi_indexable from, size_t width, size_t step,
                        float *__bidi_indexable to, size_t columns) {
  for (size_t x = 0; x < columns; ++x) {
    double x0 = (double)x * (double)width / (double)columns;
    double x1 = (double)(x + 1) * (double)width / (double)columns;
    for (size_t c = 0; c < step; ++c) {
      double sum = 0;
      for (size_t i = (size_t)x0; i < width && (double)i < x1; ++i)
        sum += from[i * step + c] * (fmin((double)i + 1, x1) - fmax((double)i, x0));
      to[x * step + c] = (float)(sum / (x1 - x0));
    }
  }
}

/* Reduce an image; each new pixel is the average of the area it covers. */
__unsafe static int reduce(const uint8_t *__counted_by(width * height * step) from, size_t width,
                           size_t height, size_t step, size_t columns, size_t rows,
                           npdf_flate_out *out) {
  size_t line = columns * step, total = line * rows;
  uint8_t *buf = (uint8_t *)malloc(total);
  float *rraw = (float *)malloc(line * sizeof(float));
  double *sraw = (double *)malloc(line * sizeof(double));
  if (!buf || !rraw || !sraw) {
    free(buf);
    free(rraw);
    free(sraw);
    return 0;
  }
  float_vec row = {0};
  row.cap = line;
  row.items = rraw;
  double_vec sums = {0};
  sums.cap = line;
  sums.items = sraw;
  uint8_t *__bidi_indexable to = npdf_mut_bytes_view(buf, total);
  const uint8_t *__bidi_indexable src = from;
  for (size_t y = 0; y < rows; ++y) {
    double y0 = (double)y * (double)height / (double)rows;
    double y1 = (double)(y + 1) * (double)height / (double)rows;
    for (size_t i = 0; i < line; ++i) sums.items[i] = 0;
    for (size_t j = (size_t)y0; j < height && (double)j < y1; ++j) {
      double part = fmin((double)j + 1, y1) - fmax((double)j, y0);
      average_row(src + j * width * step, width, step, row.items, columns);
      for (size_t i = 0; i < line; ++i) sums.items[i] += row.items[i] * part;
    }
    for (size_t i = 0; i < line; ++i) {
      double v = sums.items[i] / (y1 - y0) + 0.5;
      to[y * line + i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
  }
  free(_Take(row.items));
  free(_Take(sums.items));
  drop(out);
  out->size = total;
  out->data = buf;
  return 1;
}

/* Bring an image down to the resolution asked for. Returns 0 only if memory
 * runs out; images this does not suit stay as they are. */
__unsafe static int shrink_image(shrink *s, shrink_object *o, const npdf_shrink_options *opt,
                                 size_t *reduced) {
  npdf_value *dict = npdf_value_stream_dict(&o->value);
  size_t before = npdf_value_stream_size(&o->value);
  if (o->keep_image || !(o->drawn_width > 0) || !(o->drawn_height > 0) ||
      npdf_value_dict_get_const(dict, "F") || npdf_value_dict_get_const(dict, "Decode") ||
      int_entry(dict, "BitsPerComponent") != 8)
    return 1;
  const npdf_value *stencil = npdf_value_dict_get_const(dict, "ImageMask");
  const npdf_value *mask = follow(s, npdf_value_dict_get_const(dict, "Mask"), NULL);
  const npdf_value *soft = follow(s, npdf_value_dict_get_const(dict, "SMask"), NULL);
  if ((stencil && stencil->kind == NPDF_VALUE_BOOL && stencil->boolean) ||
      (mask && mask->kind == NPDF_VALUE_ARRAY) || /* exact colors matter */
      (soft && soft->kind == NPDF_VALUE_STREAM &&
       npdf_value_dict_get_const(npdf_value_stream_dict_const(soft), "Matte")))
    return 1;
  int width = int_entry(dict, "Width"), height = int_entry(dict, "Height");
  int colors = plain_colors(s, npdf_value_dict_get_const(dict, "ColorSpace"));
  const npdf_value *filter = npdf_value_dict_get_const(dict, "Filter");
  const npdf_value *only = filter && filter->kind == NPDF_VALUE_ARRAY &&
                                   npdf_value_array_length(filter) == 1
                               ? npdf_value_array_get_const(filter, 0) : filter;
  int jpeg = has_name(only, "DCTDecode");
  if (!width || !height || !colors || (!jpeg && filter_kind(dict) < 0) ||
      has_reference(npdf_value_dict_get_const(dict, "DecodeParms")) ||
      (jpeg && npdf_value_dict_get_const(dict, "DecodeParms")))
    return 1;
  double factor = fmin(width * 72.0 / (o->drawn_width * opt->image_dpi),
                       height * 72.0 / (o->drawn_height * opt->image_dpi));
  int columns = width, rows = height;
  /* Less than that is not worth the blur. */
  int smaller = factor >= 1.25;
  if (smaller) {
    columns = (int)fmax(1, ceil(width / factor));
    rows = (int)fmax(1, ceil(height / factor));
  } else if (jpeg) {
    return 1;
  }
  npdf_decoded_stream d = {0};
  int w = 0, h = 0, channels = 0;
  int decoded = npdf_document_decode_stream_reduced_dct(s->doc, &o->value, 0, 0, 1, &w, &h,
                                                        &channels, &d);
  size_t step = (size_t)colors;
  if (!decoded || !d.data || d.size != (size_t)width * (size_t)height * step ||
      (jpeg && (w != width || h != height || channels != colors))) {
    npdf_decoded_stream_destroy(&d);
    return 1;
  }
  npdf_flate_out small = {0}, packed = {0}, filtered = {0}, photo = {0};
  int ok = 1;
  const uint8_t *__bidi_indexable pixels = npdf_bytes_view(d.data, d.size);
  size_t size = d.size;
  if (smaller) {
    ok = reduce(pixels, (size_t)width, (size_t)height, step, (size_t)columns, (size_t)rows, &small);
    size = small.size;
    pixels = npdf_bytes_view(small.data, size);
  }
  int kind = 0; /* 1 Flate, 2 with predictor, 3 JPEG */
  if (ok && !jpeg) {
    ok = npdf_flate_deflate_level(pixels, size, NPDF_FLATE_SMALLEST, &packed) &&
         npdf_png_filter(pixels, (size_t)columns * step, (size_t)rows, step, &filtered) &&
         npdf_flate_deflate_level(npdf_bytes_view(filtered.data, filtered.size), filtered.size,
                                  NPDF_FLATE_SMALLEST, &photo);
    kind = 1;
    if (ok && keep_smaller(&packed, &photo, packed.size)) kind = 2;
  }
  /* What was stored without loss may be line art, which JPEG blurs: use it
   * only where it halves the size, and then with full color resolution. */
  if (ok && npdf_jpeg_encode(pixels, size, columns, rows, colors, opt->jpeg_quality, jpeg, &photo) &&
      keep_smaller(&packed, &photo, jpeg ? before : packed.size / 2))
    kind = 3;
  if (ok && kind && (smaller || kind == 3) && keep_smaller(&o->packed, &packed, before)) {
    ok = set_int(dict, "Width", columns) && set_int(dict, "Height", rows) &&
         set_filter(dict, kind == 3 ? "DCTDecode" : "FlateDecode") &&
         (kind == 2 ? set_predictor(dict, colors, columns) : set_null(dict, "DecodeParms"));
    ++*reduced;
  }
  npdf_decoded_stream_destroy(&d);
  drop(&small);
  drop(&packed);
  drop(&filtered);
  drop(&photo);
  return ok;
}

/* --- fonts --- */

#define FONT_CODES 65536
#define FONT_NONE SIZE_MAX          /* no font set yet */
#define FONT_UNKNOWN (SIZE_MAX - 1) /* set to one that is not there */

/* A font dictionary that content sets, and what it shows with it. */
typedef struct {
  const npdf_value *_Nullable _Unchecked font;
  const npdf_value *_Nullable _Unchecked leaf; /* has the /FontDescriptor */
  size_t file;                    /* object with the font program, or SIZE_MAX */
  int composite, type3, scanned;
  int named;                      /* finds its glyphs by name */
  int unclear;                    /* which glyphs the codes show */
  uint32_t unicode[256];          /* simple fonts, by the encoding */
  uint8_t codes[FONT_CODES / 8];
} font_use;

typedef struct {
  font_use *_Owned _Nullable __counted_by_or_null(capacity) uses;
  size_t count, capacity;
  int failed; /* some text may show glyphs we do not know of */
} font_scan;

static font_use *__bidi_indexable uses_of(const font_scan *f) {
  __unsafe { return f->uses; }
}

static const npdf_value *_Nullable entry(const shrink *s, const npdf_value *_Nullable v,
                                                  const char *__null_terminated _Noescape key,
                                                  size_t *_Nullable index) {
  if (v && v->kind == NPDF_VALUE_STREAM) v = npdf_value_stream_dict_const(v);
  if (!v || v->kind != NPDF_VALUE_DICT) return NULL;
  return follow(s, npdf_value_dict_get_const(v, key), index);
}

/* The object with the font program of a descriptor, if there is just one. */
static size_t font_file(const shrink *s, const npdf_value *_Nullable leaf) {
  size_t a = SIZE_MAX, b = SIZE_MAX, c = SIZE_MAX;
  const npdf_value *descriptor = entry(s, leaf, "FontDescriptor", NULL);
  const npdf_value *two = entry(s, descriptor, "FontFile2", &a);
  const npdf_value *three = entry(s, descriptor, "FontFile3", &b);
  const npdf_value *one = entry(s, descriptor, "FontFile", &c);
  if (!!one + !!two + !!three != 1) return SIZE_MAX;
  if (two && two->kind == NPDF_VALUE_STREAM) return a;
  if (three && three->kind == NPDF_VALUE_STREAM) return b;
  if (one && one->kind == NPDF_VALUE_STREAM) return c;
  return SIZE_MAX;
}

/* Which entry of `uses` a Tf operator sets. */
__unsafe static size_t set_font(shrink *s, font_scan *f, const npdf_value *_Nullable resources,
                                const char *__null_terminated _Noescape name) {
  if (!resources) { /* inherited, from a page we would have to find */
    f->failed = 1;
    return FONT_NONE;
  }
  const npdf_value *font = entry(s, entry(s, resources, "Font", NULL), name, NULL);
  if (!font || font->kind != NPDF_VALUE_DICT) return FONT_UNKNOWN;
  for (size_t i = 0; i < f->count; ++i)
    if (uses_of(f)[i].font == font) return i;
  if (f->count == f->capacity) {
    size_t grown = f->capacity ? f->capacity * 2 : 16;
    font_use *p = (font_use *)realloc(f->uses, grown * sizeof(*p));
    if (!p) {
      f->failed = 1;
      return FONT_NONE;
    }
    f->capacity = grown;
    f->uses = p;
  }
  font_use *u = &uses_of(f)[f->count];
  npdf_memset_bytes(u, 0, sizeof(*u));
  const npdf_value *kind = entry(s, font, "Subtype", NULL);
  u->font = u->leaf = font;
  u->composite = has_name(kind, "Type0");
  u->type3 = has_name(kind, "Type3");
  if (u->composite) {
    const npdf_value *list = entry(s, font, "DescendantFonts", NULL);
    u->leaf = list && list->kind == NPDF_VALUE_ARRAY
                  ? follow(s, npdf_value_array_get_const(list, 0), NULL) : NULL;
    const npdf_value *map = entry(s, font, "Encoding", NULL);
    u->unclear = !has_name(map, "Identity-H") && !has_name(map, "Identity-V");
  } else if (!u->type3) {
    npdf_font *_Owned _Nullable loaded = (npdf_font *)calloc(1, sizeof(*loaded));
    u->named = has_name(kind, "Type1") || has_name(kind, "MMType1");
    u->unclear = !u->named && !has_name(kind, "TrueType");
    if (loaded && !u->unclear && npdf_font_load(s->doc, resources, name, loaded)) {
      for (size_t i = 0; i < 256; ++i) u->unicode[i] = loaded->encoding[i];
      npdf_font_destroy(loaded);
    } else {
      u->unclear = 1;
    }
    free(loaded);
  }
  u->file = font_file(s, u->leaf);
  return f->count++;
}

static void note_text(font_scan *f, size_t font, const uint8_t *_Nullable text, size_t size) {
  if (size == 0 || !text || font == FONT_UNKNOWN) return;
  if (font == FONT_NONE || font >= f->count) {
    f->failed = 1; /* the font is the one of whoever draws this */
    return;
  }
  font_use *u = &uses_of(f)[font];
  const uint8_t *__bidi_indexable t = npdf_bytes_view(text, size);
  const size_t step = u->composite ? 2 : 1;
  for (size_t i = 0; i < size; i += step) {
    uint32_t code = t[i];
    if (u->composite) code = code << 8 | (i + 1 < size ? t[i + 1] : 0);
    u->codes[code >> 3] |= (uint8_t)(1u << (code & 7));
  }
}

/* Note the text that content shows itself; forms are looked at on their own. */
static void scan_text(shrink *s, font_scan *f, const uint8_t *__counted_by(size) data,
                               size_t size, const npdf_value *_Nullable resources) {
  if (size > s->scan_budget) f->failed = 1;
  if (f->failed) return;
  s->scan_budget -= size;
  size_t saved[SCAN_STATES], font = FONT_NONE;
  int states = 0;
  char name[256] = "";
  npdf_parser p;
  npdf_parser_init(&p, data, size);
  while (!f->failed) {
    npdf_content_token t = {0};
    if (!npdf_content_next(&p, &t)) {
      f->failed = 1; /* others may read on */
      npdf_content_token_destroy(&t);
      break;
    }
    if (t.kind == NPDF_CTOK_EOF) {
      npdf_content_token_destroy(&t);
      break;
    }
    if (t.kind == NPDF_CTOK_NAME) {
      if (t.name && strlen(t.name) >= sizeof(name)) f->failed = 1;
      if (t.name) snprintf(name, sizeof(name), "%s", t.name);
    } else if (t.kind == NPDF_CTOK_STRING) {
      note_text(f, font, t.str, t.str_len);
    } else if (t.kind == NPDF_CTOK_ARRAY && t.elements) {
      npdf_content_element *__bidi_indexable e = t.elements;
      for (size_t i = 0; i < t.elem_count; ++i)
        if (e[i].kind == NPDF_CTOK_STRING) note_text(f, font, e[i].str, e[i].str_len);
    } else if (t.kind == NPDF_CTOK_OPERATOR) {
      if (is_op(&t, "q", 1)) {
        if (states == SCAN_STATES)
          f->failed = 1;
        else
          saved[states++] = font;
      } else if (is_op(&t, "Q", 1)) {
        if (states > 0) font = saved[--states];
      } else if (is_op(&t, "Tf", 2)) {
        font = set_font(s, f, resources, name);
      } else if (is_op(&t, "gs", 2)) {
        /* can set a font as well */
        int missing;
        __unsafe {
          missing = !resources ||
                    entry(s, entry(s, entry(s, resources, "ExtGState", NULL), name, NULL),
                          "Font", NULL);
        }
        if (missing) f->failed = 1;
      } else if (is_op(&t, "BI", 2)) {
        npdf_value skipped;
        npdf_value_init(&skipped);
        if (!npdf_content_inline_image(&p, &skipped)) f->failed = 1;
        npdf_value_destroy(&skipped);
      }
    }
    npdf_content_token_destroy(&t);
  }
}

static void scan_text_stream(shrink *s, font_scan *f, const npdf_value *stream,
                                      const npdf_value *_Nullable resources) {
  npdf_decoded_stream d = {0};
  int ok = 0;
  __unsafe { ok = npdf_document_decode_stream(s->doc, stream, 0, 0, &d); }
  if (!ok)
    f->failed = 1;
  else if (d.size && d.data)
    scan_text(s, f, d.data, d.size, resources);
  npdf_decoded_stream_destroy(&d);
}

/* Fonts that text may be typed in later. */
static void keep_form_fonts(const shrink *s, const npdf_value *_Nullable form,
                                     uint8_t *__counted_by(count) whole, size_t count) {
  const npdf_value *list = entry(s, entry(s, form, "DR", NULL), "Font", NULL);
  if (!list || list->kind != NPDF_VALUE_DICT) return;
  size_t n = npdf_value_dict_length(list);
  const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(list);
  for (size_t i = 0; i < n && e; ++i) {
    const npdf_value *font = follow(s, &e[i].value, NULL);
    const npdf_value *under = entry(s, font, "DescendantFonts", NULL);
    if (under && under->kind == NPDF_VALUE_ARRAY)
      font = follow(s, npdf_value_array_get_const(under, 0), NULL);
    size_t file = font_file(s, font);
    if (file < count) whole[file] = 1;
  }
}

/* Find all text in the file. `whole` gets the font programs to leave alone. */
__unsafe static void scan_fonts(shrink *s, font_scan *f, uint8_t *__counted_by(count) whole,
                                size_t count) {
  shrink_object *__bidi_indexable o = objects_of(s);
  uint32_t pages = npdf_document_page_count(s->doc);
  for (uint32_t i = 0; i < pages && !f->failed; ++i) {
    npdf_value page;
    npdf_value_init(&page);
    if (!npdf_document_get_page(s->doc, i, &page)) {
      f->failed = 1;
    } else {
      const npdf_value *node = &page, *resources = NULL;
      for (int up = 0; node && node->kind == NPDF_VALUE_DICT && !resources && up < 32; ++up) {
        resources = entry(s, node, "Resources", NULL);
        node = entry(s, node, "Parent", NULL);
      }
      npdf_decoded_stream d = {0};
      uint32_t failed = 0;
      if (npdf_page_decode_contents(s->doc, &page, &d, &failed) && d.size)
        scan_text(s, f, npdf_bytes_view(d.data, d.size), d.size, resources);
      if (failed) f->failed = 1;
      npdf_decoded_stream_destroy(&d);
      /* `page` goes away, and with it a font written directly into it. */
      for (size_t k = 0; k < f->count && !f->failed; ++k) {
        const npdf_value *own = entry(s, &page, "Resources", NULL);
        if (own && own == npdf_value_dict_get_const(&page, "Resources")) {
          const npdf_value *list = npdf_value_dict_get_const(own, "Font");
          size_t n = list && list->kind == NPDF_VALUE_DICT ? npdf_value_dict_length(list) : 0;
          const npdf_dict_entry *__bidi_indexable e = n ? npdf_value_dict_entries(list) : NULL;
          for (size_t j = 0; j < n && e; ++j)
            if (&e[j].value == uses_of(f)[k].font) f->failed = 1;
        }
      }
    }
    npdf_value_destroy(&page);
  }
  /* forms, also as appearances and soft masks, and patterns */
  for (size_t i = 0; i < count && !f->failed; ++i) {
    const npdf_value *v = &o[i].value;
    if (o[i].same_as != i) continue;
    if (v->kind == NPDF_VALUE_DICT) {
      if (has_name(npdf_value_dict_get_const(v, "Type"), "Template")) f->failed = 1;
      if (npdf_value_dict_get_const(v, "DR")) keep_form_fonts(s, v, whole, count);
    } else if (v->kind == NPDF_VALUE_STREAM) {
      const npdf_value *d = npdf_value_stream_dict_const(v);
      if (has_name(npdf_value_dict_get_const(d, "Subtype"), "Form") ||
          npdf_value_dict_get_const(d, "BBox") || npdf_value_dict_get_const(d, "Resources"))
        scan_text_stream(s, f, v, entry(s, d, "Resources", NULL));
    }
  }
  keep_form_fonts(s, entry(s, &o[0].value, "AcroForm", NULL), whole, count);
  /* glyphs that are content themselves; this may find more fonts */
  for (size_t i = 0; i < f->count && !f->failed; ++i) {
    const npdf_value *font = uses_of(f)[i].font;
    if (!uses_of(f)[i].type3) continue;
    const npdf_value *list = entry(s, font, "CharProcs", NULL);
    const npdf_value *resources = entry(s, font, "Resources", NULL);
    size_t n = list && list->kind == NPDF_VALUE_DICT ? npdf_value_dict_length(list) : 0;
    const npdf_dict_entry *__bidi_indexable e = n ? npdf_value_dict_entries(list) : NULL;
    for (size_t k = 0; k < n && e && !f->failed; ++k) {
      const npdf_value *glyph = follow(s, &e[k].value, NULL);
      if (glyph && glyph->kind == NPDF_VALUE_STREAM) scan_text_stream(s, f, glyph, resources);
    }
  }
  /* A font no text was found for may be used in a way we do not know. */
  for (size_t i = 0; i < count && !f->failed; ++i) {
    if (o[i].same_as != i || !entry(s, &o[i].value, "FontDescriptor", NULL)) continue;
    int found = 0;
    for (size_t k = 0; k < f->count && !found; ++k) found = uses_of(f)[k].leaf == &o[i].value;
    size_t file = found ? SIZE_MAX : font_file(s, &o[i].value);
    if (file < count) whole[file] = 1;
  }
}

/* Glyphs that a composite font shows for its codes, which are CIDs. */
__unsafe static int mark_cids(shrink *s, const font_use *u, const uint8_t *__counted_by(size) data,
                              size_t size, uint8_t *__counted_by(NPDF_FONT_MARKS) used) {
  const npdf_value *kind = entry(s, u->leaf, "Subtype", NULL);
  size_t cff_at = 0, cff_size = size;
  int cff = npdf_cff_is_raw_cff(data, size);
  if (!cff) {
    cff_size = npdf_cff_find_in_sfnt(data, size, &cff_at);
    cff = cff_size != 0;
  }
  uint8_t *map = NULL;
  size_t map_size = 0;
  npdf_decoded_stream d = {0};
  int ok = 1, mapped = 0;
  if (cff) {
    npdf_cff_info info;
    npdf_cff_info_init(&info);
    const uint8_t *__bidi_indexable c = npdf_bytes_view(data, size) + cff_at;
    ok = has_name(kind, "CIDFontType0") && npdf_cff_parse(c, cff_size, &info);
    if (ok && info.is_cid) {
      map_size = npdf_cff_cid_to_gid(c, cff_size, &info, NULL, 0);
      map = map_size ? (uint8_t *)malloc(map_size) : NULL;
      ok = map && npdf_cff_cid_to_gid(c, cff_size, &info, npdf_mut_bytes_view(map, map_size),
                                      map_size) == map_size;
      mapped = 1;
    }
    npdf_cff_info_destroy(&info);
  } else {
    const npdf_value *table = entry(s, u->leaf, "CIDToGIDMap", NULL);
    ok = has_name(kind, "CIDFontType2");
    if (ok && table && table->kind == NPDF_VALUE_STREAM) {
      ok = npdf_document_decode_stream(s->doc, table, 0, 0, &d);
      map_size = d.size;
      mapped = 1;
    }
  }
  const uint8_t *__bidi_indexable m = npdf_bytes_view(map ? map : d.data, map_size);
  for (size_t cid = 0; ok && cid < FONT_CODES; ++cid) {
    if (!(u->codes[cid >> 3] >> (cid & 7) & 1)) continue;
    size_t gid = cid;
    if (mapped) gid = cid * 2 + 2 <= map_size ? (size_t)m[cid * 2] << 8 | m[cid * 2 + 1] : 0;
    used[gid] = 1;
  }
  free(map);
  npdf_decoded_stream_destroy(&d);
  return ok;
}

/* Characters that readers take for each other. */
static uint32_t same_character(uint32_t u) {
  static const uint16_t pairs[][2] = {{0x20, 0xa0},     {0x2d, 0xad},     {0xaf, 0x2c9},
                                      {0xb5, 0x3bc},    {0xb7, 0x2219},   {0x394, 0x2206},
                                      {0x3a9, 0x2126},  {0x2044, 0x2215}, {0x162, 0x21a},
                                      {0x163, 0x21b}};
  for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); ++i) {
    if (pairs[i][0] == u) return pairs[i][1];
    if (pairs[i][1] == u) return pairs[i][0];
  }
  return u;
}

/* Characters that a code of a simple font may stand for. Readers differ in how
 * they look up glyphs, so this takes all that come into question. */
static void code_chars(const font_use *u, uint32_t c, uint32_t chars[NPDF_CODE_CHARS]) {
  chars[0] = u->unicode[c];
  chars[1] = same_character(u->unicode[c]);
  chars[2] = c;
  chars[3] = c == 0x27 ? 0x2019 : c == 0x60 ? 0x2018 : c;
  chars[4] = c < 128 ? c : npdf_enc_mac_roman_high[c - 128];
  chars[5] = c < 128 ? c : npdf_enc_standard_high[c - 128];
}

/* Glyphs that a simple TrueType font may show. */
static int mark_codes(const font_use *u, const uint8_t *__counted_by(size) data, size_t size,
                      uint8_t *__counted_by(NPDF_FONT_MARKS) used) {
  size_t cff_at = 0;
  if (npdf_cff_is_raw_cff(data, size) || npdf_cff_find_in_sfnt(data, size, &cff_at)) return 0;
  for (uint32_t c = 0; c < 256; ++c) {
    if (!(u->codes[c >> 3] >> (c & 7) & 1)) continue;
    const uint32_t meant = u->unicode[c];
    uint32_t others[NPDF_CODE_CHARS];
    code_chars(u, c, others);
    size_t found = 0;
    for (size_t i = 0; i < NPDF_CODE_CHARS; ++i)
      found += npdf_font_mark_code(data, size, c, others[i], used);
    /* Not by a cmap, then maybe by its name. */
    if (!found && c != 32 && meant != 32 && meant != 0xa0) return 0;
  }
  return 1;
}

/* What is shown with a font whose glyphs have names. */
static void name_codes(const shrink *s, const font_use *u, const npdf_value *_Nullable font,
                       npdf_simple_text *text) {
  for (uint32_t c = 0; c < 256; ++c) {
    text->shown[c] = u->codes[c >> 3] >> (c & 7) & 1;
    code_chars(u, c, text->chars[c]);
  }
  const npdf_value *list = entry(s, entry(s, font, "Encoding", NULL), "Differences", NULL);
  if (!list || list->kind != NPDF_VALUE_ARRAY) return;
  int64_t code = -1;
  for (size_t i = 0; i < npdf_value_array_length(list); ++i) {
    const npdf_value *v = follow(s, npdf_value_array_get_const(list, i), NULL);
    if (v && v->kind == NPDF_VALUE_NUMBER) {
      code = npdf_value_as_integer(v);
    } else if (v && v->kind == NPDF_VALUE_NAME && code >= 0 && code < 256) {
      const char *name = npdf_value_name(v);
      npdf_glyph_name *to = &text->names[code++];
      if (!name || !npdf_glyph_name_set(to, name)) npdf_glyph_name_set(to, "?");
    }
  }
}

static int set_name(npdf_value *v, const char *__null_terminated text) {
  return npdf_value_set_name(v, text);
}

/* Mark the names of a font that is no longer complete with a tag. */
static int tag_name(npdf_value *_Nullable dict, const char *__null_terminated _Noescape key,
                    const char *__null_terminated _Noescape tag) {
  const npdf_value *old = dict && dict->kind == NPDF_VALUE_DICT
                              ? npdf_value_dict_get_const(dict, key) : NULL;
  const char *name = old ? npdf_value_name(old) : NULL;
  if (!name || strchr(name, '+')) return 1;
  char text[256];
  if (strlen(name) + 8 > sizeof(text)) return 1;
  snprintf(text, sizeof(text), "%.6s+%s", tag, name);
  npdf_value v;
  npdf_value_init(&v);
  int ok = set_name(&v, text) && npdf_value_dict_set(dict, key, &v);
  npdf_value_destroy(&v);
  return ok;
}

/* A descriptor that lists the glyphs of its font must do so rightly. */
static int set_char_set(npdf_value *_Nullable descriptor, const npdf_sfnt_blob *list) {
  if (!descriptor || !npdf_value_dict_get_const(descriptor, "CharSet")) return 1;
  npdf_value v;
  npdf_value_init(&v);
  int ok = npdf_value_set_string(&v, npdf_bytes_view(list->data, list->size), list->size) &&
           npdf_value_dict_set(descriptor, "CharSet", &v);
  npdf_value_destroy(&v);
  return ok;
}

/* Empty the glyphs of font program `file` that nothing shows. Returns 0 only
 * if memory runs out. */
__unsafe static int trim_font(shrink *s, const font_scan *f, size_t file, int pdfa1,
                              size_t *reduced) {
  shrink_object *o = &objects_of(s)[file];
  npdf_value *dict = npdf_value_stream_dict(&o->value);
  int seen = 0, simple = 0, tagged = 1;
  size_t named = 0, fonts = 0;
  for (size_t i = 0; i < f->count; ++i) {
    const font_use *u = &uses_of(f)[i];
    if (u->file != file) continue;
    if (u->unclear) return 1;
    /* The widths of an OpenType font do not come along with its CFF part. */
    if (u->named && !entry(s, u->font, "Widths", NULL) &&
        has_name(npdf_value_dict_get_const(dict, "Subtype"), "OpenType"))
      return 1;
    const npdf_value *base = entry(s, u->font, "BaseFont", NULL);
    const char *name = base ? npdf_value_name(base) : NULL;
    if (!name || !strchr(name, '+')) tagged = 0;
    if (!u->composite) simple = 1;
    named += u->named != 0;
    ++fonts;
    seen = 1;
  }
  /* PDF/A-1 wants a list of the characters in fonts marked as subsets. */
  if (named && named != fonts) return 1;
  if (!seen || (pdfa1 && !tagged) || npdf_value_dict_get_const(dict, "F")) return 1;
  npdf_decoded_stream d = {0};
  uint8_t *marks = (uint8_t *)calloc(NPDF_FONT_MARKS, 1);
  int ok = marks != NULL, good = ok;
  npdf_sfnt_blob small = {0}, list = {0};
  size_t lengths[3] = {0, 0, 0};
  npdf_flate_out packed = {0};
  if (good)
    good = npdf_document_decode_stream(s->doc, &o->value, 0, 0, &d) && d.size > 0;
  if (good && named) {
    npdf_simple_text *traw = (npdf_simple_text *)calloc(named, sizeof(npdf_simple_text));
    ok = good = traw != NULL;
    if (traw) {
      simple_text_vec texts = {0};
      texts.cap = named;
      texts.items = traw;
      for (size_t i = 0, k = 0; good && i < f->count && k < named; ++i)
        if (uses_of(f)[i].file == file)
          name_codes(s, &uses_of(f)[i], uses_of(f)[i].font, &texts.items[k++]);
      good = good && npdf_font_trim_names(npdf_bytes_view(d.data, d.size), d.size,
                                          texts.items, named, &small, &list, lengths);
      free(_Take(texts.items));
    }
  } else if (good) {
    const uint8_t *__bidi_indexable data = npdf_bytes_view(d.data, d.size);
    uint8_t *__bidi_indexable used = npdf_mut_bytes_view(marks, NPDF_FONT_MARKS);
    for (size_t i = 0; good && i < f->count; ++i) {
      const font_use *u = &uses_of(f)[i];
      if (u->file != file) continue;
      good = u->composite ? mark_cids(s, u, data, d.size, used)
                          : mark_codes(u, data, d.size, used);
    }
    good = good && npdf_font_trim(data, d.size, used, simple, &small);
  }
  /* Worth it if it beats the whole font, packed as well as that can be. */
  size_t before = npdf_value_stream_size(&o->value);
  if (good && npdf_flate_deflate_level(npdf_bytes_view(d.data, d.size), d.size,
                                       NPDF_FLATE_SMALLEST, &packed) &&
      packed.size < before)
    before = packed.size;
  if (good && small.data &&
      npdf_flate_deflate_level(npdf_bytes_view(small.data, small.size), small.size,
                               NPDF_FLATE_SMALLEST, &packed) &&
      keep_smaller(&o->packed, &packed, before - before / 20)) {
    ok = set_filter(dict, "FlateDecode") && set_null(dict, "DecodeParms");
    if (npdf_value_dict_get_const(dict, "Length1"))
      ok = ok && set_int(dict, "Length1", (int64_t)(lengths[0] ? lengths[0] : small.size));
    if (lengths[0])
      ok = ok && set_int(dict, "Length2", (int64_t)lengths[1]) &&
           set_int(dict, "Length3", (int64_t)lengths[2]);
    if (has_name(npdf_value_dict_get_const(dict, "Subtype"), "OpenType") &&
        npdf_cff_is_raw_cff(npdf_bytes_view(small.data, small.size), small.size)) {
      npdf_value v;
      npdf_value_init(&v);
      ok = ok && npdf_value_set_name(&v, named ? "Type1C" : "CIDFontType0C") &&
           npdf_value_dict_set(dict, "Subtype", &v);
      npdf_value_destroy(&v);
    }
    char tag[7] = "";
    for (size_t i = 0; i < 6; ++i) tag[i] = (char)('A' + (o->digest[i] + marks[i]) % 26);
    for (size_t i = 0; ok && i < f->count; ++i) {
      const font_use *u = &uses_of(f)[i];
      if (u->file != file) continue;
      ok = tag_name((npdf_value *)u->font, "BaseFont", tag) &&
           tag_name((npdf_value *)u->leaf, "BaseFont", tag) &&
           tag_name((npdf_value *)entry(s, u->leaf, "FontDescriptor", NULL), "FontName", tag) &&
           (!named || set_char_set((npdf_value *)entry(s, u->leaf, "FontDescriptor", NULL), &list));
    }
    ++*reduced;
  }
  free(_Take(small.data));
  free(_Take(list.data));
  drop(&packed);
  free(marks);
  npdf_decoded_stream_destroy(&d);
  return ok;
}

__unsafe static int trim_fonts(shrink *s, int pdfa1, size_t *reduced) {
  font_scan f = {0};
  uint8_t *whole = (uint8_t *)calloc(s->count, 1);
  if (!whole) return 0;
  uint8_t *__bidi_indexable w = npdf_mut_bytes_view(whole, s->count);
  int any = 0, ok = 1;
  for (size_t i = 0; i < s->count && !any; ++i)
    any = objects_of(s)[i].same_as == i && font_file(s, &objects_of(s)[i].value) < s->count;
  if (any) {
    s->scan_budget = SHRINK_SCAN_BYTES;
    scan_fonts(s, &f, w, s->count);
  }
  for (size_t i = 0; any && ok && !f.failed && i < s->count; ++i)
    if (!w[i] && objects_of(s)[i].same_as == i &&
        objects_of(s)[i].value.kind == NPDF_VALUE_STREAM)
      ok = trim_font(s, &f, i, pdfa1, reduced);
  free(f.uses);
  free(whole);
  return ok;
}

/* --- writing --- */

static void put_be(npdf_buffer *b, uint64_t v, int bytes) {
  uint8_t c[8];
  for (int i = 0; i < bytes; ++i) c[i] = (uint8_t)(v >> (8 * (bytes - 1 - i)));
  npdf_buffer_append(b, c, (size_t)bytes);
}

static void put_number(npdf_buffer *b, const char *__null_terminated _Noescape before, uint64_t v,
                       const char *__null_terminated _Noescape after) {
  char text[32];
  npdf_buffer_puts(b, before);
  snprintf(text, sizeof(text), "%llu", (unsigned long long)v);
  npdf_buffer_puts(b, text);
  npdf_buffer_puts(b, after);
}

static void put_flate_stream(npdf_buffer *b, const npdf_flate_out *f) {
  put_number(b, "/Filter/FlateDecode/Length ", f->size, ">>\nstream\n");
  npdf_buffer_append(b, npdf_bytes_view(f->data, f->size), f->size);
  npdf_buffer_puts(b, "\nendstream\nendobj\n");
}

static int put_body(npdf_buffer *b, const npdf_value *v, const npdf_imap *numbers) {
  return npdf_value_serialize_renumbered(v, numbers, b);
}

/* The dictionary that says how the file is encrypted, unchanged. */
__unsafe static int put_encryption(const shrink *s, npdf_buffer *b, const npdf_imap *numbers) {
  if (!s->like) {
    put_number(b, "", s->encrypt_number, " 0 obj\n");
    const int done = npdf_security_put_dict(&s->fresh, b);
    npdf_buffer_puts(b, "\nendobj\n");
    return done;
  }
  npdf_resolved_object r = {0};
  uint32_t number = npdf_document_encrypt_object(s->like);
  const npdf_value *d = NULL;
  if (!number) d = npdf_value_dict_get_const(npdf_document_trailer(s->like), "Encrypt");
  else if (npdf_document_load_object(s->like, number, 0, &r)) d = &r.value;
  put_number(b, "", s->encrypt_number, " 0 obj\n");
  int ok = d && d->kind == NPDF_VALUE_DICT && put_body(b, d, numbers);
  npdf_buffer_puts(b, "\nendobj\n");
  if (number) npdf_resolved_object_destroy(&r);
  return ok;
}

/* The objects `list`[from..to) as object stream `number`. */
__unsafe static int put_object_stream(shrink *s, npdf_buffer *b,
                                      const size_t *__counted_by(to) list, size_t from, size_t to,
                                      uint32_t number, const npdf_imap *numbers) {
  shrink_object *__bidi_indexable o = objects_of(s);
  npdf_buffer head = {0}, body = {0};
  int ok = 1;
  for (size_t i = from; ok && i < to; ++i) {
    shrink_object *x = &o[list[i]];
    put_number(&head, "", x->number, " ");
    put_number(&head, "", body.size, " ");
    x->container = number;
    x->offset = i - from;
    ok = put_body(&body, &x->value, numbers);
    npdf_buffer_puts(&body, "\n");
  }
  size_t first = head.size;
  npdf_flate_out packed = {0};
  ok = ok && npdf_buffer_append(&head, npdf_bytes_view(body.data, body.size), body.size) &&
       !head.failed &&
       npdf_flate_deflate_level(npdf_bytes_view(head.data, head.size), head.size,
                                NPDF_FLATE_SMALLEST, &packed);
  if (ok && s->encrypted) {
    uint8_t *__single _Owned _Nullable secret = NULL;
    size_t n = 0;
    ok = npdf_security_encrypt(target_security(s), npdf_bytes_view(packed.data, packed.size),
                               packed.size, number, 0, "", 0, &secret, &n) && secret;
    if (ok) {
      free(packed.data);
      packed.data = npdf_mut_bytes_view(secret, n);
      packed.size = n;
    } else {
      free(secret);
    }
  }
  if (ok) {
    put_number(b, "", number, " 0 obj\n<</Type/ObjStm");
    put_number(b, "/N ", to - from, "");
    put_number(b, "/First ", first, "");
    put_flate_stream(b, &packed);
  }
  drop(&packed);
  free(head.data);
  free(body.data);
  return ok;
}

/* The trailer entries, without the closing brackets. */
static int put_trailer(const shrink *s, npdf_buffer *b, uint32_t size,
                                const npdf_imap *numbers, const uint8_t new_id[NC_SHA256_LEN],
                                uint32_t info) {
  npdf_document *_Nullable doc = NULL;
  __unsafe { doc = s->doc; }
  if (!doc) return 0;
  put_number(b, "/Size ", size, "");
  put_number(b, "/Root ", objects_of(s)[0].number, " 0 R");
  if (info) put_number(b, "/Info ", info, " 0 R");
  if (s->encrypted) put_number(b, "/Encrypt ", s->encrypt_number, " 0 R");
  const npdf_value *trailer = npdf_document_trailer(doc);
  const npdf_value *id = trailer ? npdf_value_dict_get_const(trailer, "ID") : NULL;
  npdf_value ids;
  npdf_value_init(&ids);
  int ok = 1;
  if (s->encrypted) {
    /* Up to revision 4 the first part takes part in the encryption. */
    uint8_t old[NPDF_SECURITY_MAX_ID];
    size_t n = 0;
    const npdf_security *sec = target_security(s);
    n = sec->file_id_len;
    npdf_memcpy_bytes(old, sec->file_id, sizeof(old));
    if (n) {
      npdf_value part;
      npdf_value_init(&part);
      npdf_buffer_puts(b, "/ID[");
      ok = npdf_value_set_string(&part, npdf_bytes_view(old, n), n) && put_body(b, &part, numbers);
      ok = ok && npdf_value_set_string(&part, new_id, 16) && put_body(b, &part, numbers);
      npdf_buffer_puts(b, "]");
      npdf_value_destroy(&part);
    }
  } else if (id && npdf_resolve_copy(doc, id, &ids) && ids.kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(&ids) == 2) {
    /* the first part stays with the document, the second tells versions apart */
    const npdf_value *first = npdf_value_array_get_const(&ids, 0);
    if (first && first->kind == NPDF_VALUE_STRING) {
      npdf_value second;
      npdf_value_init(&second);
      ok = npdf_value_set_string(&second, new_id, 16);
      npdf_buffer_puts(b, "/ID[");
      ok = ok && put_body(b, first, numbers) && put_body(b, &second, numbers);
      npdf_buffer_puts(b, "]");
      npdf_value_destroy(&second);
    }
  }
  npdf_value_destroy(&ids);
  return ok;
}

/* `list` holds the indices of the objects to write; number i + 1 is list[i]. */
__unsafe static int write_file(shrink *s, npdf_buffer *b, const size_t *__counted_by(count) list,
                               size_t count, const npdf_imap *numbers, int classic,
                               const uint8_t new_id[NC_SHA256_LEN], uint32_t info) {
  shrink_object *__bidi_indexable o = objects_of(s);
  int major = npdf_document_version_major(s->doc), minor = npdf_document_version_minor(s->doc);
  if (major != 1 && major != 2) major = 1;
  if (minor < 0 || minor > 9) minor = 7;
  if (s->encrypted && s->like && major == 1 && npdf_document_version_major(s->like) == 1 &&
      npdf_document_version_minor(s->like) > minor && npdf_document_version_minor(s->like) < 9)
    minor = npdf_document_version_minor(s->like);
  if (s->encrypted && !s->like && major == 1) minor = 7;
  if (!classic && major == 1 && minor < 5) minor = 5;
  put_number(b, "%PDF-", (uint64_t)major, ".");
  put_number(b, "", (uint64_t)minor, "\n%\xE2\xE3\xCF\xD3\n");

  size_t *sraw = (size_t *)malloc(count * sizeof(size_t));
  size_t blocks = count / SHRINK_PER_STREAM + 1;
  size_t *braw = (size_t *)calloc(blocks, sizeof(size_t));
  if (!sraw || !braw) {
    free(sraw);
    free(braw);
    return 0;
  }
  size_vec small = {0}, block_offsets = {0};
  small.cap = count;
  small.items = sraw;
  block_offsets.cap = blocks;
  block_offsets.items = braw;
  size_t small_count = 0;
  int ok = 1;
  for (size_t i = 0; ok && i < count; ++i) {
    shrink_object *x = &o[list[i]];
    int stream = x->value.kind == NPDF_VALUE_STREAM;
    if (!stream && !classic) {
      small.items[small_count++] = list[i];
      continue;
    }
    x->offset = b->size;
    put_number(b, "", x->number, " 0 obj\n");
    if (s->encrypted) {
      if (stream && x->packed.data) {
        set_data(&x->value, x->packed.data, x->packed.size);
        x->packed.data = NULL;
        x->packed.size = 0;
      }
      ok = npdf_security_encrypt_strings(target_security(s), &x->value, x->number, 0) &&
           (!stream || crypt_data(s, &x->value, x->number, 0, 1));
      if (!ok) break;
    }
    if (stream) {
      npdf_value *dict = npdf_value_stream_dict(&x->value);
      int packed = x->packed.data != NULL;
      size_t n = packed ? x->packed.size : npdf_value_stream_size(&x->value);
      ok = dict && set_int(dict, "Length", (int64_t)n) && put_body(b, dict, numbers);
      npdf_buffer_puts(b, "\nstream\n");
      if (n)
        npdf_buffer_append(
            b, npdf_bytes_view(packed ? x->packed.data : npdf_value_stream_data(&x->value), n), n);
      npdf_buffer_puts(b, "\nendstream\nendobj\n");
    } else {
      ok = put_body(b, &x->value, numbers);
      npdf_buffer_puts(b, "\nendobj\n");
    }
  }
  uint32_t next = (uint32_t)count + 1;
  size_t encryption = b->size;
  if (ok && s->encrypted) {
    s->encrypt_number = next++;
    ok = put_encryption(s, b, numbers);
  }
  size_t block_count = 0;
  for (size_t from = 0; ok && from < small_count; from += SHRINK_PER_STREAM) {
    size_t to = small_count - from > SHRINK_PER_STREAM ? from + SHRINK_PER_STREAM : small_count;
    block_offsets.items[block_count++] = b->size;
    ok = put_object_stream(s, b, small.items, from, to, next++, numbers);
  }
  size_t xref = b->size;
  if (ok && classic) {
    put_number(b, "xref\n0 ", next, "\n0000000000 65535 f \n");
    for (size_t i = 0; i < count; ++i) {
      char line[32];
      ok = ok && o[list[i]].offset <= 9999999999u;
      snprintf(line, sizeof(line), "%010llu 00000 n \n",
               (unsigned long long)(o[list[i]].offset % 10000000000u));
      npdf_buffer_puts(b, line);
    }
    if (s->encrypted) {
      char line[32];
      ok = ok && encryption <= 9999999999u;
      snprintf(line, sizeof(line), "%010llu 00000 n \n",
               (unsigned long long)(encryption % 10000000000u));
      npdf_buffer_puts(b, line);
    }
    npdf_buffer_puts(b, "trailer\n<<");
    ok = ok && put_trailer(s, b, next, numbers, new_id, info);
    npdf_buffer_puts(b, ">>\n");
  } else if (ok) {
    int wide = 1;
    while (wide < 8 && xref >> (8 * wide)) ++wide;
    int width = 1 + wide + 2;
    npdf_buffer rows = {0};
    npdf_flate_out filtered = {0}, packed = {0};
    put_be(&rows, 0, 1);
    put_be(&rows, 0, wide);
    put_be(&rows, 65535, 2);
    for (size_t i = 0; i < count; ++i) {
      const shrink_object *x = &o[list[i]];
      put_be(&rows, x->container ? 2 : 1, 1);
      put_be(&rows, x->container ? x->container : x->offset, wide);
      put_be(&rows, x->container ? x->offset : 0, 2);
    }
    if (s->encrypted) {
      put_be(&rows, 1, 1);
      put_be(&rows, encryption, wide);
      put_be(&rows, 0, 2);
    }
    for (size_t i = 0; i < block_count; ++i) {
      put_be(&rows, 1, 1);
      put_be(&rows, block_offsets.items[i], wide);
      put_be(&rows, 0, 2);
    }
    put_be(&rows, 1, 1); /* itself */
    put_be(&rows, xref, wide);
    put_be(&rows, 0, 2);
    uint32_t self = next++;
    /* object numbers must fit the offset column too */
    ok = !rows.failed && rows.size == (size_t)next * (size_t)width &&
         (wide >= 4 || (uint64_t)next >> (8 * wide) == 0) &&
         npdf_png_filter(npdf_bytes_view(rows.data, rows.size), (size_t)width, next, 1, &filtered) &&
         npdf_flate_deflate_level(npdf_bytes_view(filtered.data, filtered.size), filtered.size,
                                  NPDF_FLATE_SMALLEST, &packed);
    if (ok) {
      put_number(b, "", self, " 0 obj\n<</Type/XRef");
      ok = put_trailer(s, b, next, numbers, new_id, info);
      put_number(b, "/W[1 ", (uint64_t)wide, " 2]");
      put_number(b, "/DecodeParms<</Predictor 15/Columns ", (uint64_t)width, ">>");
      put_flate_stream(b, &packed);
    }
    drop(&filtered);
    drop(&packed);
    free(rows.data);
  }
  put_number(b, "startxref\n", xref, "\n%%EOF\n");
  free(_Take(small.items));
  free(_Take(block_offsets.items));
  return ok && !b->failed;
}

/* The objects still in use after merging, in the order they are first
 * reached, and their new numbers. */
static int number_objects(shrink *s, npdf_imap *numbers,
                                   size_t *__counted_by(total) list, size_t total,
                                   size_t *count) {
  shrink_object *__bidi_indexable o = objects_of(s);
  size_t n = 0;
  for (size_t i = 0; i < total; ++i) {
    if (o[i].same_as != i) continue;
    list[n++] = i;
    o[i].number = (uint32_t)n;
  }
  *count = n;
  size_t slot = 0;
  for (int more = npdf_imap_first(&s->index, &slot); more;
       more = (++slot, npdf_imap_next(&s->index, &slot))) {
    const npdf_imap_entry *e = npdf_imap_entry_at(&s->index, slot);
    if (e && e->v0 &&
        !npdf_imap_set(numbers, e->key, o[find_same(s, (size_t)e->v0 - 1)].number, 0))
      return 0;
  }
  return 1;
}

/* Not with parts of the /Encrypt dictionary elsewhere, or with another filter for
 * attachments, which the rest of the library does not know about. */
__unsafe static int can_keep_encryption(npdf_document *doc) {
  npdf_resolved_object r = {0};
  uint32_t number = npdf_document_encrypt_object(doc);
  const npdf_value *d = NULL;
  if (!number) d = npdf_value_dict_get_const(npdf_document_trailer(doc), "Encrypt");
  else if (npdf_document_load_object(doc, number, 0, &r)) d = &r.value;
  int ok = d && d->kind == NPDF_VALUE_DICT && !has_reference(d);
  if (ok) {
    const npdf_value *f = npdf_value_dict_get_const(d, "EFF");
    const npdf_value *streams = npdf_value_dict_get_const(d, "StmF");
    const char *_Nullable __null_terminated name = streams ? npdf_value_name(streams) : NULL;
    ok = !f || (name && has_name(f, name));
  }
  if (number) npdf_resolved_object_destroy(&r);
  return ok;
}

__unsafe static int run(shrink *s, const uint8_t *__counted_by(size) data, size_t size,
                        const npdf_shrink_options *opt, npdf_buffer *b,
                        npdf_shrink_report *report) {
  int classic = opt->classic;
  s->allow_signed = opt->allow_signed;
  if (npdf_document_has_encryption(s->doc)) {
    const npdf_security *sec = npdf_document_security(s->doc);
    s->encrypted = !opt->remove_encryption;
    s->like = s->doc;
    if (npdf_document_is_encrypted(s->doc)) {
      s->error = sec->algorithm == NPDF_ENC_NONE ? "the encryption is not supported"
                                                 : "the file needs a password";
      return 0;
    }
  }
  if (opt->encrypt_like && npdf_document_has_encryption(opt->encrypt_like)) {
    s->encrypted = 1;
    s->like = opt->encrypt_like;
    if (npdf_document_is_encrypted(s->like)) {
      s->error = "the file to encrypt like needs a password";
      return 0;
    }
  }
  if (opt->new_passwords) {
    s->encrypted = 1;
    s->like = NULL;
    if (!npdf_security_create(&s->fresh, opt->new_passwords)) {
      s->error = "the new passwords cannot be used";
      return 0;
    }
  }
  if (s->encrypted && s->like && !can_keep_encryption(s->like)) {
    s->error = "the encryption cannot be kept";
    return 0;
  }
  uint32_t root = npdf_document_root_object(s->doc);
  if (!root || npdf_document_page_count(s->doc) == 0) {
    s->error = "the file has no pages";
    return 0;
  }
  npdf_object_list defined = {0};
  int ok = npdf_document_objects(s->doc, &defined);
  report->objects_in = defined.count;
  for (size_t i = 0; ok && i < defined.count; ++i)
    ok = npdf_imap_set(&s->defined, defined.keys[i], 1, 0);
  free(_Take(defined.keys));
  if (!ok) return 0;

  /* The generations are nearly always 0; the trailer has the exact ones. */
  const npdf_value *trailer = npdf_document_trailer(s->doc);
  const npdf_value *ref = trailer ? npdf_value_dict_get_const(trailer, "Root") : NULL;
  /* In a damaged file the loader may have found another catalog than that. */
  uint64_t root_key = ref && ref->kind == NPDF_VALUE_REFERENCE && ref->ref.object_number == root
                          ? key_of(ref)
                          : (uint64_t)root << 32;
  ref = trailer ? npdf_value_dict_get_const(trailer, "Info") : NULL;
  uint64_t info_key = ref && ref->kind == NPDF_VALUE_REFERENCE ? key_of(ref) : 0;
  if (!collect(s, root_key, info_key)) return 0;
  if (s->count == 0 || s->count > INT32_MAX) return 0;

  /* PDF/A-1 is based on PDF 1.4 and forbids object streams. */
  npdf_xmp xmp = {0};
  int pdfa1 = npdf_document_get_xmp(s->doc, &xmp) && xmp.pdfa_part == 1;
  if (pdfa1) classic = 1;
  npdf_xmp_destroy(&xmp);

  if (!opt->keep_streams && !merge(s, &report->merged)) return 0;
  if (opt->image_dpi > 0) scan_pages(s);
  /* before streams are packed, which changes their dictionaries */
  if (!opt->keep_fonts && !trim_fonts(s, pdfa1, &report->fonts_reduced)) return 0;
  shrink_object *__bidi_indexable o = objects_of(s);
  /* The document's metadata is meant to be readable without a PDF library. In
   * PDF/A-1 no metadata may be compressed. */
  const npdf_value *meta =
      o[0].value.kind == NPDF_VALUE_DICT ? npdf_value_dict_get_const(&o[0].value, "Metadata") : NULL;
  uint64_t meta_key = meta && meta->kind == NPDF_VALUE_REFERENCE ? key_of(meta) : 0;
  for (size_t i = 0; i < s->count; ++i) {
    if (o[i].value.kind != NPDF_VALUE_STREAM) continue;
    const npdf_value *d = npdf_value_stream_dict_const(&o[i].value);
    if (o[i].key == meta_key ||
        (classic && has_name(npdf_value_dict_get_const(d, "Type"), "Metadata")))
      o[find_same(s, i)].plain = 1;
  }
  for (size_t i = 0; i < s->count; ++i) {
    if (o[i].same_as != i || o[i].value.kind != NPDF_VALUE_STREAM) continue;
    const npdf_value *d = npdf_value_stream_dict_const(&o[i].value);
    if (opt->image_dpi > 0 && !s->scan_failed &&
        has_name(npdf_value_dict_get_const(d, "Subtype"), "Image") &&
        !shrink_image(s, &o[i], opt, &report->images_reduced))
      return 0;
    if (!opt->keep_streams && !o[i].packed.data && !pack_stream(s, &o[i])) return 0;
    if (o[i].packed.data) ++report->streams_packed;
  }

  size_t *lraw = (size_t *)malloc(s->count * sizeof(size_t));
  if (!lraw) return 0;
  size_vec list = {0};
  list.cap = s->count;
  list.items = lraw;
  npdf_imap numbers = {0};
  uint8_t digest[NC_SHA256_LEN];
  nc_sha256(data, size, digest);
  size_t count = 0;
  ok = number_objects(s, &numbers, list.items, s->count, &count);
  uint32_t info = 0;
  const npdf_imap_entry *e = info_key ? npdf_imap_get(&numbers, info_key) : NULL;
  if (e) info = (uint32_t)e->v0;
  ok = ok && write_file(s, b, list.items, count, &numbers, classic,
                        digest, info);
  report->objects_out = count;
  npdf_imap_destroy(&numbers);
  free(_Take(list.items));
  return ok;
}

int npdf_shrink(const uint8_t *__counted_by(size) data, size_t size,
                const npdf_shrink_options *_Nullable options, uint8_t *_Owned _Nullable *out,
                size_t *out_size, npdf_shrink_report *_Nullable report) {
  return npdf_shrink_password(data, size, "", options, out, out_size, report);
}

__unsafe int npdf_shrink_password(const uint8_t *__counted_by(size) data, size_t size,
                         const char *__null_terminated password,
                         const npdf_shrink_options *_Nullable options,
                         uint8_t *_Owned _Nullable *out, size_t *out_size,
                         npdf_shrink_report *_Nullable report) {
  npdf_shrink_report local = {0};
  npdf_shrink_options opt = {0};
  if (options) opt = *options;
  if (opt.keep_streams) opt.image_dpi = 0;
  if (opt.jpeg_quality <= 0) opt.jpeg_quality = 80;
  *out = NULL;
  *out_size = 0;
  shrink s;
  npdf_memset_bytes(&s, 0, sizeof(s));
  s.file_size = size;
  s.scan_budget = SHRINK_SCAN_BYTES;
  npdf_buffer b = {0};
  npdf_document_out opened = {0};
  int ok = 0;
  if (npdf_document_open_password(data, size, password, &opened) && opened.doc) {
    s.doc = opened.doc;
    ok = run(&s, data, size, &opt, &b, &local);
  } else {
    s.error = "the file cannot be opened";
  }
  const int changed = s.doc && (s.encrypted ? s.like != s.doc : npdf_document_has_encryption(s.doc));
  if (ok && b.size >= size && !changed && !opt.always_rewrite && !npdf_document_is_repaired(s.doc)) {
    /* already as small as it gets */
    b.size = 0;
    ok = npdf_buffer_append(&b, data, size);
    local.unchanged = 1;
  }
  if (ok) {
    *out = (uint8_t *)b.data;
    *out_size = b.size;
  } else {
    free(b.data);
    local.error = s.error ? s.error : "out of memory";
  }
  for (size_t i = 0; i < s.count; ++i) {
    npdf_value_destroy(&objects_of(&s)[i].value);
    drop(&objects_of(&s)[i].packed);
  }
  free(s.objects);
  npdf_imap_destroy(&s.index);
  npdf_imap_destroy(&s.defined);
  if (opened.doc) npdf_document_close(_Take(opened.doc));
  if (report) *report = local;
  return ok;
}
