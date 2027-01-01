/* SPDX-License-Identifier: Apache-2.0
 * npdf-document — Pure C11 PDF document container
 *
 * Faithful port of the C++ core's xref building, object resolution, object
 * stream handling and stream decoding (src/nanopdf.cc: build_object_offset_cache,
 * load_object, load_object_from_stream, decode_stream). Single-threaded.
 */
#include "npdf-document.h"
#include "ncrypto/nc_aes.h"
#include "ncrypto/nc_hash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-ccitt.h"
#include "npdf-jbig2-api.h"
#include "npdf-jpx-api.h"
#include "npdf-dct.h"
#include "npdf-filter.h"
#include "npdf-imap.h"
#include "npdf-parser.h"
#include "npdf-safemath.h"
#include "npdf-security.h"
#include "npdf-text-util.h"
#include "npdf-worklist.h"
#include "npdf-document-impl.h"

static void npdf_doc_sha256(
    const uint8_t *_Nullable __counted_by_or_null(len) data, size_t len,
    uint8_t out[NC_SHA256_LEN]) {
  nc_sha256(data, len, out);
}

/* Stream objects already borrow their source bytes only indirectly: parsing a
 * stream materializes an owned copy. Keeping a second document-cache copy is
 * expensive in WASM and rarely helps rasterization because image data must be
 * decoded for each target size anyway. Cache dictionaries/arrays/scalars, but
 * let stream values die with the operation that loaded them. */
#define NPDF_MAX_CACHED_OBJECT_STREAM_BYTES 0
#define NPDF_OBJECT_STREAM_CACHE_CAPACITY 4
/* Depth cap for recursive object resolution (object streams referencing other
 * object streams). Prevents malicious mutual references from exhausting the
 * C stack. */
#define NPDF_MAX_RESOLVE_DEPTH 32


static const uint8_t *__bidi_indexable npdf_doc_data(const npdf_document *doc) {
  __unsafe { return doc->data; }
}

static const char *__null_terminated npdf_name_cstr(const npdf_value *v) {
  const char *n = npdf_value_name(v);
  return n ? n : "";
}

static const uint8_t *__bidi_indexable npdf_stream_bytes(
    const uint8_t *_Nullable _Unchecked data, size_t len);


static uint8_t *_Nullable _Owned __counted_by(n) npdf_bytes_dup(
    const uint8_t *_Nullable _Unchecked src, size_t n) {
  uint8_t *b = (uint8_t *)malloc(n ? n : 1);
  if (!b) return NULL;
  if (src && n > 0) {
    const uint8_t *__bidi_indexable s;
    uint8_t *__bidi_indexable d;
    __unsafe {
      s = npdf_bytes_view(src, n);
      d = npdf_mut_bytes_view(b, n);
    }
    npdf_memcpy_bytes(d, s, n);
  }
  return b;
}

/* A terminated copy. The terminated view is made last: making it from memory that
 * is not written yet would look for the end in whatever was there before. */
static char *_Owned _Nullable __null_terminated npdf_new_string(
    const void *_Nullable _Unchecked src, size_t len) {
  if (!src) return NULL;
  const char *__bidi_indexable sv;
  __unsafe { sv = npdf_chars_view(src, len); }
  return npdf_strndup(sv, len);
}
__unsafe static char *_Owned _Nullable __null_terminated npdf_new_bytes(
    const void *_Nullable _Unchecked src, size_t len) {
  if (!src) return NULL;
  const uint8_t *__bidi_indexable sv = npdf_bytes_view(src, len);
  npdf_buffer b = {0};
  if (!npdf_buffer_append(&b, sv, len)) return NULL;
  return npdf_buffer_take(&b);
}

static const uint8_t *__bidi_indexable npdf_stream_bytes(
    const uint8_t *_Nullable _Unchecked data, size_t len) {
  const uint8_t *__bidi_indexable v;
  __unsafe { v = npdf_bytes_view(data, len); }
  return v;
}


static void npdf_params_copy(npdf_decode_params *dst,
                                      const npdf_decode_params *src) {
  dst->predictor = src->predictor;
  dst->colors = src->colors;
  dst->bits_per_component = src->bits_per_component;
  dst->columns = src->columns;
  dst->early_change = src->early_change;
  dst->k = src->k;
  dst->end_of_line = src->end_of_line;
  dst->encoded_byte_align = src->encoded_byte_align;
  dst->end_of_block = src->end_of_block;
  dst->black_is_1 = src->black_is_1;
  dst->rows = src->rows;
  dst->damaged_rows_before_error = src->damaged_rows_before_error;
  dst->expected_output_size = src->expected_output_size;
  dst->flate_context = src->flate_context;
  dst->jbig2_globals = src->jbig2_globals;
  dst->jbig2_globals_size = src->jbig2_globals_size;
}


/* Zero-initialize structs that hold managed pointers: memset of such a struct
 * is rejected by Safe C, so a typed __unsafe helper performs it. */
static void npdf_zero_decode_params(npdf_decode_params *_Empties p) {
  p->predictor = 0;
  p->colors = 0;
  p->bits_per_component = 0;
  p->columns = 0;
  p->early_change = 0;
  p->k = 0;
  p->end_of_line = 0;
  p->encoded_byte_align = 0;
  p->end_of_block = 0;
  p->black_is_1 = 0;
  p->rows = 0;
  p->damaged_rows_before_error = 0;
  p->expected_output_size = 0;
  p->flate_context = NULL;
  p->jbig2_globals = NULL;
  p->jbig2_globals_size = 0;
}
__unsafe static void npdf_zero_decoded_stream(npdf_decoded_stream *_Empties p) { npdf_memset_bytes(p, 0, sizeof(*p)); }
static void npdf_zero_resolved_object(npdf_resolved_object *p) {
  p->success = 0;
  npdf_value_init(&p->value);
  p->error = NULL;
}
#if !defined(NPDF_NO_IMAGES) && !defined(NPDF_NO_JBIG2)
/* Ownership contract for the host-compiled JBIG2 codec: borrows data and the
 * params' globals, returns a malloc'd bitmap the caller frees. */
__unsafe static uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_jbig2_decode_owned(const uint8_t *__counted_by(size) data, size_t size,
                        const npdf_decode_params *_Nullable params,
                        size_t *out_size) {
  return npdf_jbig2_decode_pdf(data, size,
                               params ? params->jbig2_globals : NULL,
                               params ? params->jbig2_globals_size : 0,
                               out_size, NULL, NULL);
}
#endif

#if !defined(NPDF_NO_IMAGES) && !defined(NPDF_NO_JPX)
/* Ownership contract for the host-compiled JPX codec: borrows data, returns
 * a malloc'd sample buffer the caller frees. */
__unsafe static uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_jpx_decode_owned(const uint8_t *__counted_by(size) data, size_t size,
                      size_t *out_size, int *_Nullable width, int *_Nullable height,
                      int *_Nullable channels) {
  return npdf_jpx_decode_pdf(data, size, out_size, width, height, channels);
}
#endif

/* Point a filter's params at decoded JBIG2 globals (borrowed, not owned). */
static void npdf_jbig2_borrow_globals(npdf_decode_params *p,
                                               const npdf_decoded_stream *g) {
  p->jbig2_globals = g->data;
  p->jbig2_globals_size = g->size;
}
__unsafe static void npdf_zero_outline_item(npdf_outline_item *_Empties p) { npdf_memset_bytes(p, 0, sizeof(*p)); }
__unsafe static void npdf_zero_named_destination(npdf_named_destination *_Empties p) { npdf_memset_bytes(p, 0, sizeof(*p)); }
__unsafe static void npdf_zero_page_label(npdf_page_label *_Empties p) { npdf_memset_bytes(p, 0, sizeof(*p)); }
__unsafe static void npdf_zero_annotation(npdf_annotation *_Empties p) { npdf_memset_bytes(p, 0, sizeof(*p)); }

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int npdf_is_ws(uint8_t c) {
  return c == ' ' || c == '\r' || c == '\n' || c == '\t' || c == '\f' ||
         c == '\0';
}

static void npdf_set_error(npdf_document *doc, npdf_error_kind kind,
                           const char *msg) {
  doc->last_error_kind = kind;
  if (msg) {
    snprintf(doc->last_error, sizeof(doc->last_error), "%s", msg);
  }
}

static int npdf_should_cache_resolved_object(const npdf_value *value) {
  if (value->kind != NPDF_VALUE_STREAM) {
    return 1;
  }
  return npdf_value_stream_size(value) <= NPDF_MAX_CACHED_OBJECT_STREAM_BYTES;
}

/* FIFO queue of uint64 offsets. */
typedef struct {
  uint64_t *_Nullable _Owned __counted_by_or_null(cap) items;
  size_t head;
  size_t tail;
  size_t cap;
} npdf_q64;

static int npdf_q64_push(npdf_q64 *q, uint64_t v) {
  if (q->tail >= q->cap) {
    size_t new_cap = q->cap ? q->cap * 2 : 16;
    if (new_cap < q->cap || new_cap > SIZE_MAX / sizeof(uint64_t)) return 0;
    uint64_t *_Owned _Nullable tmp = calloc(new_cap, sizeof(*tmp));
    if (!tmp) return 0;
    if (q->items) {
      for (size_t i = 0; i < q->tail; ++i) tmp[i] = q->items[i];
    }
    free(_Take(q->items));
    _Set(q->items, q->cap, tmp, new_cap);
  }
  if (!q->items) return 0;
  q->items[q->tail++] = v;
  return 1;
}

static uint64_t npdf_q64_pop(npdf_q64 *q) {
  uint64_t *items = q->items;
  if (!items) return 0;
  return items[q->head++];
}

static int npdf_q64_empty(const npdf_q64 *q) { return q->head >= q->tail; }

static void npdf_q64_destroy(npdf_q64 *_Empties q) {
  free(_Take(q->items));
  _Set(q->items, q->cap, NULL, 0);
  q->head = 0;
  q->tail = 0;
}

/* ------------------------------------------------------------------ */
/* object body offset helpers (port of compute_object_body_offset etc.) */
/* ------------------------------------------------------------------ */

static int npdf_compute_object_body_offset(const npdf_document *doc,
                                           size_t header_offset,
                                           uint32_t obj_num, uint16_t gen_num,
                                           size_t *body_offset) {
  if (!doc->data || !body_offset || header_offset >= doc->data_size) {
    return 0;
  }
  npdf_parser p;
  npdf_parser_init(&p, npdf_doc_data(doc), doc->data_size);
  p.pos = header_offset;

  uint32_t parsed_obj = 0;
  if (!npdf_parser_read_uint32_ws(&p, &parsed_obj) || parsed_obj != obj_num) {
    return 0;
  }
  if (!npdf_parser_skip_whitespace(&p)) {
    return 0;
  }
  uint32_t parsed_gen = 0;
  if (!npdf_parser_read_uint32_ws(&p, &parsed_gen) || parsed_gen != gen_num) {
    return 0;
  }
  if (!npdf_parser_skip_whitespace(&p)) {
    return 0;
  }
  if (!npdf_parser_consume_keyword(&p, "obj")) {
    return 0;
  }
  if (!npdf_parser_skip_whitespace(&p)) {
    return 0;
  }
  *body_offset = p.pos;
  return 1;
}

static int npdf_find_indirect_object_body_offset(const npdf_document *doc,
                                                 uint32_t obj_num,
                                                 uint16_t gen_num,
                                                 size_t *offset) {
  if (!doc->data || doc->data_size == 0 || !offset) {
    return 0;
  }
  const uint8_t *__bidi_indexable data = npdf_doc_data(doc);
  const size_t size = doc->data_size;

  char token[64];
  int n = snprintf(token, sizeof(token), "%u %u obj", obj_num, gen_num);
  if (n <= 0 || (size_t)n >= sizeof(token)) {
    return 0;
  }
  size_t token_len = (size_t)n;

  for (size_t pos = 0; pos + token_len <= size; ++pos) {
    if (data[pos] != (uint8_t)token[0]) {
      continue;
    }
    int matched = 1;
    for (size_t i = 1; i < token_len; ++i) {
      if (data[pos + i] != (uint8_t)token[i]) {
        matched = 0;
        break;
      }
    }
    if (!matched) {
      continue;
    }
    if (pos > 0) {
      uint8_t before = data[pos - 1];
      if (!npdf_is_ws(before) && before != '(' && before != ')' &&
          before != '<' && before != '>' && before != '[' && before != ']' &&
          before != '{' && before != '}' && before != '/' && before != '%') {
        continue;
      }
    }
    size_t after = pos + token_len;
    if (after < size) {
      uint8_t after_c = data[after];
      if (!npdf_is_ws(after_c) && after_c != '(' && after_c != ')' &&
          after_c != '<' && after_c != '>' && after_c != '[' && after_c != ']' &&
          after_c != '{' && after_c != '}' && after_c != '/' && after_c != '%') {
        continue;
      }
    }

    size_t body_offset = 0;
    if (npdf_compute_object_body_offset(doc, pos, obj_num, gen_num,
                                        &body_offset)) {
      *offset = body_offset;
      return 1;
    }
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* trailer merge                                                       */
/* ------------------------------------------------------------------ */

static void npdf_update_trailer(npdf_document *doc, const npdf_value *dict) {
  if (!dict || dict->kind != NPDF_VALUE_DICT) {
    return;
  }
  if (doc->trailer.kind != NPDF_VALUE_DICT) {
    npdf_value_set_dict(&doc->trailer);
  }

  size_t count = npdf_value_dict_length(dict);
  const npdf_dict_entry *__bidi_indexable entries = dict->dict.entries;
  if (entries) {
    for (size_t i = 0; i < count; ++i) {
      const char *__null_terminated k = NULL;
      k = entries[i].key;
      if (!k) continue;
      if (npdf_value_dict_get(&doc->trailer, k) == NULL) {
        npdf_value copy;
        npdf_value_init(&copy);
        if (npdf_value_copy(&copy, &entries[i].value)) npdf_value_dict_set(&doc->trailer, k, &copy);
        npdf_value_destroy(&copy); /* no-op once moved; frees it if the set failed */
      }
    }
  }

  const npdf_value *size_v = npdf_value_dict_get_const(dict, "Size");
  if (size_v && size_v->kind == NPDF_VALUE_NUMBER) {
    uint32_t s = (uint32_t)npdf_value_as_integer(size_v);
    if (s > doc->size) {
      doc->size = s;
    }
  }

  const npdf_value *root_v = npdf_value_dict_get_const(dict, "Root");
  if (doc->root == 0 && root_v && root_v->kind == NPDF_VALUE_REFERENCE) {
    doc->root = root_v->ref.object_number;
  }
  const npdf_value *info_v = npdf_value_dict_get_const(dict, "Info");
  if (doc->info == 0 && info_v && info_v->kind == NPDF_VALUE_REFERENCE) {
    doc->info = info_v->ref.object_number;
  }
  const npdf_value *enc_v = npdf_value_dict_get_const(dict, "Encrypt");
  if (doc->encrypt == 0 && enc_v && enc_v->kind == NPDF_VALUE_REFERENCE) {
    doc->encrypt = enc_v->ref.object_number;
  }
  const npdf_value *prev_v = npdf_value_dict_get_const(dict, "Prev");
  if (prev_v && prev_v->kind == NPDF_VALUE_NUMBER) {
    doc->prev = (uint32_t)npdf_value_as_integer(prev_v);
  }
}

static void npdf_handle_trailer_offsets(npdf_document *doc,
                                        const npdf_value *dict,
                                        npdf_q64 *worklist) {
  npdf_update_trailer(doc, dict);
  /* A hybrid file's stream belongs to this revision, so it comes first. */
  const npdf_value *xstm_v = npdf_value_dict_get_const(dict, "XRefStm");
  if (xstm_v && xstm_v->kind == NPDF_VALUE_NUMBER) {
    uint64_t off = (uint64_t)npdf_value_as_integer(xstm_v);
    if (off < doc->data_size) {
      npdf_q64_push(worklist, off);
    }
  }
  const npdf_value *prev_v = npdf_value_dict_get_const(dict, "Prev");
  if (prev_v && prev_v->kind == NPDF_VALUE_NUMBER) {
    uint64_t off = (uint64_t)npdf_value_as_integer(prev_v);
    if (off < doc->data_size) {
      npdf_q64_push(worklist, off);
    }
  }
}

/* ------------------------------------------------------------------ */
/* pointer-based digit parsing (bounded, unlike strtoull on a non-NUL
 * terminated buffer)                                                   */
/* ------------------------------------------------------------------ */

/* Cursor-returning variants: Safe C rejects pointer-to-pointer params. */
static const uint8_t *__bidi_indexable npdf_skip_ws_ptr(const uint8_t *__bidi_indexable p,
                                      const uint8_t *__bidi_indexable end) {
  while (p < end && npdf_is_ws(*p)) {
    p++;
  }
  return p;
}

static const uint8_t *__bidi_indexable npdf_parse_u64_digits(const uint8_t *__bidi_indexable p,
                                           const uint8_t *__bidi_indexable end,
                                           uint64_t *out, int *ok) {
  const uint8_t *__bidi_indexable cur = p;
  uint64_t value = 0;
  int has = 0;
  while (cur < end && cur[0] >= '0' && cur[0] <= '9') {
    value = value * 10 + (uint64_t)(cur[0] - '0');
    cur++;
    has = 1;
  }
  *ok = has;
  if (!has) {
    return p;
  }
  *out = value;
  return cur;
}

static const uint8_t *__bidi_indexable npdf_parse_uint_ptr(const uint8_t *__bidi_indexable p,
                                         const uint8_t *__bidi_indexable end,
                                         uint64_t *out, int *ok) {
  const uint8_t *__bidi_indexable start = npdf_skip_ws_ptr(p, end);
  return npdf_parse_u64_digits(start, end, out, ok);
}

/* ------------------------------------------------------------------ */
/* object offset cache build (port of Pdf::build_object_offset_cache)  */
/* ------------------------------------------------------------------ */

/* Marks an entry of object_offsets that must not be used: the object is not where
 * the xref says, or a newer version of it is in an object stream. */
#define NPDF_OFFSET_VOID 1
#define NPDF_OFFSET_FREED 2

/* A free entry carries the NEXT generation. Hide the previous key while
 * walking /Prev, even from the fallback scan. Generation-zero free slots
 * are placeholders, including in hybrid-reference files. */
static int npdf_store_free(npdf_document *doc, uint64_t number, uint64_t next) {
  if (!number || number > UINT32_MAX || !next || next > UINT16_MAX) return 1;
  uint64_t key = (number << 32) | (next - 1);
  return npdf_imap_contains(&doc->object_offsets, key) ||
         npdf_imap_contains(&doc->object_stream_entries, key) ||
         npdf_imap_set(&doc->object_offsets, key, 0, NPDF_OFFSET_FREED);
}

/* Returns 0 if there is no such object at the offset. */
static int npdf_store_entry(npdf_document *doc, uint32_t object_number,
                            uint16_t generation, uint64_t header_offset) {
  const uint64_t key = ((uint64_t)object_number << 32) | (uint64_t)generation;
  size_t body_offset = 0;
  const int found = header_offset < doc->data_size &&
                    npdf_compute_object_body_offset(doc, (size_t)header_offset, object_number,
                                                    generation, &body_offset);
  /* Offset 0 is a common way to say that there is none. */
  if (!found && header_offset == 0) return 0;
  if (!found) doc->xref_damaged = 1;
  /* The xref chain is walked from the newest revision on, so the first entry
   * seen for an object wins, also over one of the other kind. */
  if (!npdf_imap_contains(&doc->object_offsets, key) &&
      !npdf_imap_contains(&doc->object_stream_entries, (uint64_t)object_number << 32))
    npdf_imap_set(&doc->object_offsets, key, body_offset, found ? 0 : NPDF_OFFSET_VOID);
  return found;
}

/* Read a classic table and its trailer; `at` is after the keyword. Offsets of older
 * sections go to `worklist`. */
static int npdf_read_xref_table(npdf_document *doc, size_t at, npdf_q64 *worklist,
                                         int *any_entries) {
  const uint8_t *__bidi_indexable begin = npdf_doc_data(doc);
  const size_t data_size = doc->data_size;
  const uint8_t *end = begin + data_size;
  const uint8_t *p = begin + at;
  p = npdf_skip_ws_ptr(p, end);

  while (p < end) {
    if (p[0] == '%') {
      while (p < end && *p != '\n' && *p != '\r') {
        p++;
      }
      p = npdf_skip_ws_ptr(p, end);
      continue;
    }

    if (p + 7 <= end && npdf_memcmp_bytes(p, "trailer", 7) == 0) {
      p += 7;
      p = npdf_skip_ws_ptr(p, end);
      size_t dict_offset = (size_t)(p - begin);
      npdf_parser pp;
      npdf_parser_init(&pp, npdf_doc_data(doc), doc->data_size);
      pp.pos = dict_offset;
      uint8_t ch1, ch2;
      if (!npdf_parser_read(&pp, &ch1) || !npdf_parser_read(&pp, &ch2) ||
          ch1 != '<' || ch2 != '<') return 0;
      npdf_value trailer_val;
      npdf_value_init(&trailer_val);
      npdf_value_set_dict(&trailer_val);
      if (!npdf_parse_dictionary(&pp, &trailer_val)) {
        npdf_value_destroy(&trailer_val);
        return 0;
      }
      npdf_handle_trailer_offsets(doc, &trailer_val, worklist);
      npdf_value_destroy(&trailer_val);
      return 1;
    }

    uint64_t first_obj = 0;
    int ok = 0;
    p = npdf_parse_uint_ptr(p, end, &first_obj, &ok);
    if (!ok) {
      break;
    }
    uint64_t count = 0;
    p = npdf_parse_uint_ptr(p, end, &count, &ok);
    if (!ok || count > 10000000ULL) return 0;
    p = npdf_skip_ws_ptr(p, end);

    for (uint64_t i = 0; i < count; ++i) {
      if (p >= end) return 0;
      uint64_t entry_offset = 0;
      p = npdf_parse_u64_digits(p, end, &entry_offset, &ok);
      if (!ok) return 0;
      if (p >= end || *p != ' ') return 0;
      p++;
      uint64_t entry_gen = 0;
      p = npdf_parse_u64_digits(p, end, &entry_gen, &ok);
      if (!ok) return 0;
      if (p >= end || *p != ' ') return 0;
      p++;
      if (p >= end) return 0;
      char entry_type = (char)*p++;
      while (p < end && (*p == ' ' || *p == '\t')) {
        p++;
      }
      if (p < end && *p == '\r') {
        p++;
      }
      if (p < end && *p == '\n') {
        p++;
      }

      if (entry_type == 'n' || entry_type == 'f') {
        size_t p_off = (size_t)(p - begin);
        if (first_obj > UINT32_MAX - i || entry_gen > UINT16_MAX) return 0;
        if (entry_type == 'n') {
          *any_entries |= npdf_store_entry(doc, (uint32_t)(first_obj + i), (uint16_t)entry_gen,
                                           entry_offset);
        } else if (!npdf_store_free(doc, first_obj + i, entry_gen)) return 0;
        /* Re-derive the input view: the call may have changed doc state. */
        begin = npdf_doc_data(doc);
        end = begin + data_size;
        p = begin + p_off;
      }
    }
    p = npdf_skip_ws_ptr(p, end);
  }
  return 0; /* no trailer */
}

/* Read the xref sections. Returns 0 if they are of no use; what is wrong with them
 * otherwise is noted in xref_damaged. */
__unsafe static int npdf_build_object_offset_cache(npdf_document *doc) {
  const uint8_t *__bidi_indexable begin = npdf_doc_data(doc);
  const size_t data_size = doc->data_size;
  const uint8_t *end = begin + data_size;
  const char keyword[] = "startxref";
  const size_t keyword_len = sizeof(keyword) - 1;

  if (!begin || data_size == 0) {
    npdf_set_error(doc, NPDF_ERROR_MALFORMED, "no data for xref offset cache");
    return 0;
  }
  if (data_size < keyword_len) {
    npdf_set_error(doc, NPDF_ERROR_MALFORMED, "PDF data too small for xref");
    return 0;
  }

  const uint8_t *startxref_pos = NULL;
  for (size_t pos = data_size - keyword_len;; --pos) {
    if (npdf_memcmp_bytes(begin + pos, keyword, keyword_len) == 0) {
      startxref_pos = begin + pos;
      break;
    }
    if (pos == 0) {
      break;
    }
  }
  if (!startxref_pos) {
    npdf_set_error(doc, NPDF_ERROR_MALFORMED, "startxref keyword not found");
    return 0;
  }

  const uint8_t *cursor = startxref_pos + keyword_len;
  cursor = npdf_skip_ws_ptr(cursor, end);
  if (cursor >= end) {
    npdf_set_error(doc, NPDF_ERROR_MALFORMED,
                   "unexpected end of data after startxref");
    return 0;
  }

  uint64_t initial_xref = 0;
  int has_digit = 0;
  while (cursor < end && cursor[0] >= '0' && cursor[0] <= '9') {
    has_digit = 1;
    initial_xref = initial_xref * 10 + (uint64_t)(cursor[0] - '0');
    cursor++;
  }
  if (!has_digit || initial_xref >= data_size) {
    npdf_set_error(doc, NPDF_ERROR_MALFORMED, "startxref offset beyond file size");
    return 0;
  }

  /* Handle truncated linearized PDFs (startxref == 0). */
  if (initial_xref == 0) {
    size_t scan_limit = data_size < 4096 ? data_size : 4096;
    int is_linearized = 0;
    for (size_t i = 0; i + 12 < scan_limit; ++i) {
      if (npdf_memcmp_bytes(begin + i, "/Linearized", 11) == 0) {
        is_linearized = 1;
        break;
      }
    }
    if (is_linearized) {
      size_t xref_scan_limit = data_size < 65536 ? data_size : 65536;
      for (size_t i = 0; i + 10 < xref_scan_limit; ++i) {
        if (npdf_memcmp_bytes(begin + i, "/Type", 5) != 0) {
          continue;
        }
        size_t j = i + 5;
        while (j < xref_scan_limit &&
               (begin[j] == ' ' || begin[j] == '\t' || begin[j] == '\n' ||
                begin[j] == '\r')) {
          j++;
        }
        if (j + 4 >= xref_scan_limit) {
          continue;
        }
        if (npdf_memcmp_bytes(begin + j, "/XRef", 5) != 0) {
          continue;
        }
        for (size_t k = i; k > 0; --k) {
          if (begin[k] == 'o' && k + 2 < data_size && begin[k + 1] == 'b' &&
              begin[k + 2] == 'j') {
            size_t obj_start = k;
            if (obj_start > 0 && begin[obj_start - 1] == ' ') {
              obj_start--;
              while (obj_start > 0 &&
                     begin[obj_start - 1] >= '0' && begin[obj_start - 1] <= '9') {
                obj_start--;
              }
              if (obj_start > 0 && begin[obj_start - 1] == ' ') {
                obj_start--;
                while (obj_start > 0 &&
                       begin[obj_start - 1] >= '0' && begin[obj_start - 1] <= '9') {
                  obj_start--;
                }
              }
            }
            initial_xref = (uint64_t)obj_start;
            break;
          }
        }
        break;
      }
    }
  }

  npdf_q64 worklist = {0};
  npdf_imap visited_offsets = {0};
  npdf_q64_push(&worklist, initial_xref);

  int any_entries = 0;

  while (!npdf_q64_empty(&worklist)) {
    uint64_t current_offset = npdf_q64_pop(&worklist);
    if (current_offset >= data_size) {
      continue;
    }
    if (npdf_imap_contains(&visited_offsets, current_offset)) {
      continue;
    }
    npdf_imap_set(&visited_offsets, current_offset, 1, 0);

    /* Offsets to the line break before a section are common. */
    current_offset = (uint64_t)(npdf_skip_ws_ptr(begin + current_offset, end) - begin);
    const uint8_t *ptr = begin + current_offset;

    /* --- traditional xref table --- */
    if (current_offset + 4 <= data_size && npdf_memcmp_bytes(ptr, "xref", 4) == 0) {
      if (!npdf_read_xref_table(doc, (size_t)current_offset + 4, &worklist, &any_entries))
        doc->xref_damaged = 1;
      /* Re-derive the input view: the call may have changed doc state. */
      begin = npdf_doc_data(doc);
      end = begin + data_size;
    } else {
      /* --- xref stream --- */
      npdf_parser pp;
      npdf_parser_init(&pp, npdf_doc_data(doc), doc->data_size);
      pp.pos = (size_t)current_offset;

      npdf_value xref_obj;
      npdf_value_init(&xref_obj);
      if (!npdf_parse_indirect_object(&pp, &xref_obj)) {
        npdf_value_destroy(&xref_obj);
        doc->xref_damaged = 1;
        continue;
      }

      if (xref_obj.kind != NPDF_VALUE_STREAM) {
        npdf_value_destroy(&xref_obj);
        doc->xref_damaged = 1;
        continue;
      }

      npdf_value *dict = npdf_value_stream_dict(&xref_obj);
      if (!dict) {
        npdf_value_destroy(&xref_obj);
        doc->xref_damaged = 1;
        continue;
      }
      const npdf_value *type_v = npdf_value_dict_get_const(dict, "Type");
      if (type_v && (type_v->kind != NPDF_VALUE_NAME ||
                     strcmp(npdf_name_cstr(type_v), "XRef") != 0)) {
        npdf_value_destroy(&xref_obj);
        doc->xref_damaged = 1;
        continue;
      }

      const npdf_value *w_v = npdf_value_dict_get_const(dict, "W");
      if (!w_v || w_v->kind != NPDF_VALUE_ARRAY ||
          npdf_value_array_length(w_v) != 3) {
        npdf_value_destroy(&xref_obj);
        doc->xref_damaged = 1;
        continue;
      }
      int w[3] = {0, 0, 0};
      int w_ok = 1;
      for (size_t i = 0; i < 3; ++i) {
        const npdf_value *item = npdf_value_array_get_const(w_v, i);
        if (!item || item->kind != NPDF_VALUE_NUMBER) {
          w_ok = 0;
          break;
        }
        int width = (int)npdf_value_as_integer(item);
        if (width < 0 || width > 8) {
          w_ok = 0;
          break;
        }
        w[i] = width;
      }
      if (!w_ok) {
        npdf_value_destroy(&xref_obj);
        doc->xref_damaged = 1;
        continue;
      }

      const npdf_value *size_v = npdf_value_dict_get_const(dict, "Size");
      if (!size_v || size_v->kind != NPDF_VALUE_NUMBER) {
        npdf_value_destroy(&xref_obj);
        doc->xref_damaged = 1;
        continue;
      }
      uint64_t doc_size = (uint64_t)npdf_value_as_integer(size_v);

      uint64_t index_pairs[256];
      size_t index_count = 0;
      const npdf_value *index_v = npdf_value_dict_get_const(dict, "Index");
      if (index_v && index_v->kind == NPDF_VALUE_ARRAY) {
        size_t arr_len = npdf_value_array_length(index_v);
        if (arr_len % 2 != 0) {
          npdf_value_destroy(&xref_obj);
          doc->xref_damaged = 1;
          continue;
        }
        for (size_t i = 0; i < arr_len; ++i) {
          const npdf_value *item = npdf_value_array_get_const(index_v, i);
          if (!item || item->kind != NPDF_VALUE_NUMBER) {
            index_count = 0;
            break;
          }
          if (index_count >= 256) {
            break;
          }
          index_pairs[index_count++] = (uint64_t)npdf_value_as_integer(item);
        }
      } else {
        index_pairs[0] = 0;
        index_pairs[1] = doc_size;
        index_count = 2;
      }

      npdf_decoded_stream decoded;
      npdf_document_decode_stream(doc, &xref_obj, 0, 0, &decoded);
      /* Re-derive the input view: the decode call may have changed doc state. */
      begin = npdf_doc_data(doc);
      end = begin + data_size;
      if (!decoded.success) {
        npdf_decoded_stream_destroy(&decoded);
        npdf_value_destroy(&xref_obj);
        doc->xref_damaged = 1;
        continue;
      }

      size_t pos = 0;
      size_t bytes_len = decoded.size;
      const uint8_t *__bidi_indexable bytes =
          npdf_stream_bytes(decoded.data, bytes_len);

      for (size_t i = 0; i + 1 < index_count; i += 2) {
        uint64_t obj = index_pairs[i];
        uint64_t count = index_pairs[i + 1];
        if (count > doc_size) {
          continue;
        }
        for (uint64_t j = 0; j < count; ++j, ++obj) {
          if (pos > bytes_len) {
            break;
          }
          uint64_t type_field = 1;
          if (w[0]) {
            if (pos + (size_t)w[0] > bytes_len) break;
            type_field = 0;
            for (int b = 0; b < w[0]; ++b) type_field = (type_field << 8) | bytes[pos++];
          }
          uint64_t field2 = 0;
          if (w[1]) {
            if (pos + (size_t)w[1] > bytes_len) break;
            for (int b = 0; b < w[1]; ++b) field2 = (field2 << 8) | bytes[pos++];
          }
          uint64_t field3 = 0;
          if (w[2]) {
            if (pos + (size_t)w[2] > bytes_len) break;
            for (int b = 0; b < w[2]; ++b) field3 = (field3 << 8) | bytes[pos++];
          }

          if (type_field == 0) {
            if (!npdf_store_free(doc, obj, field3)) doc->xref_damaged = 1;
          } else if (type_field == 1) {
            any_entries |= npdf_store_entry(doc, (uint32_t)obj, (uint16_t)field3, field2);
          } else if (type_field == 2) {
            uint32_t stream_object = (uint32_t)field2;
            uint32_t index = (uint32_t)field3;
            uint64_t key = (uint64_t)obj << 32;
            if (!npdf_imap_contains(&doc->object_stream_entries, key) &&
                !npdf_imap_contains(&doc->object_offsets, key))
              npdf_imap_set(&doc->object_stream_entries, key, stream_object,
                            index);
            any_entries = 1;
          }
        }
      }

      npdf_decoded_stream_destroy(&decoded);
      npdf_handle_trailer_offsets(doc, dict, &worklist);
      npdf_value_destroy(&xref_obj);
      /* Re-derive the input view: the call may have changed doc state. */
      begin = npdf_doc_data(doc);
      end = begin + data_size;
    }
  }

  npdf_q64_destroy(&worklist);
  npdf_imap_destroy(&visited_offsets);

  return any_entries;
}


/* ------------------------------------------------------------------ */
/* decode params extraction (port of filters::parse_decode_params)     */
/* ------------------------------------------------------------------ */

/* Clamp an attacker-controlled int64 to [lo, hi]. Used for DecodeParms so
 * huge values cannot reach the predictor's int multiplication (signed
 * overflow is UB). */
static int npdf_decode_param_int(int64_t v, int lo, int hi) {
  if (v < (int64_t)lo) return lo;
  if (v > (int64_t)hi) return hi;
  return (int)v;
}

static void npdf_parse_decode_params(const npdf_value *params, npdf_decode_params *out) {
  npdf_decode_params *result = out;
  npdf_zero_decode_params(result);
  result->predictor = 1;
  result->colors = 1;
  result->bits_per_component = 8;
  result->columns = 1;
  result->early_change = 1;
  result->end_of_block = 1;

  if (!params || params->kind != NPDF_VALUE_DICT) {
    return;
  }

  const npdf_value *v;
  v = npdf_value_dict_get_const(params, "Predictor");
  if (v && v->kind == NPDF_VALUE_NUMBER)
    result->predictor = npdf_decode_param_int(npdf_value_as_integer(v), 0, 15);
  v = npdf_value_dict_get_const(params, "Colors");
  if (v && v->kind == NPDF_VALUE_NUMBER)
    result->colors = npdf_decode_param_int(npdf_value_as_integer(v), 1, 32);
  v = npdf_value_dict_get_const(params, "BitsPerComponent");
  if (v && v->kind == NPDF_VALUE_NUMBER)
    result->bits_per_component = npdf_decode_param_int(npdf_value_as_integer(v), 1, 32);
  v = npdf_value_dict_get_const(params, "Columns");
  if (v && v->kind == NPDF_VALUE_NUMBER)
    result->columns = npdf_decode_param_int(npdf_value_as_integer(v), 1, 65535);
  v = npdf_value_dict_get_const(params, "EarlyChange");
  if (v && v->kind == NPDF_VALUE_NUMBER) result->early_change = npdf_value_as_integer(v) != 0;
  v = npdf_value_dict_get_const(params, "K");
  if (v && v->kind == NPDF_VALUE_NUMBER) result->k = (int)npdf_value_as_integer(v);
  v = npdf_value_dict_get_const(params, "EndOfLine");
  if (v && v->kind == NPDF_VALUE_BOOL) result->end_of_line = v->boolean;
  v = npdf_value_dict_get_const(params, "EncodedByteAlign");
  if (v && v->kind == NPDF_VALUE_BOOL) result->encoded_byte_align = v->boolean;
  v = npdf_value_dict_get_const(params, "EndOfBlock");
  if (v && v->kind == NPDF_VALUE_BOOL) result->end_of_block = v->boolean;
  v = npdf_value_dict_get_const(params, "BlackIs1");
  if (v && v->kind == NPDF_VALUE_BOOL) result->black_is_1 = v->boolean;
  v = npdf_value_dict_get_const(params, "Rows");
  if (v && v->kind == NPDF_VALUE_NUMBER) result->rows = (int)npdf_value_as_integer(v);
  v = npdf_value_dict_get_const(params, "DamagedRowsBeforeError");
  if (v && v->kind == NPDF_VALUE_NUMBER) result->damaged_rows_before_error = (int)npdf_value_as_integer(v);
  return;
}

/* Estimate the raw bytes produced by FlateDecode for image streams. The
 * estimate is exact for the common device-color and stencil cases and for
 * predictors with explicit row geometry. It is deliberately omitted for
 * indirect/complex color spaces: a missing hint is cheaper than speculative
 * over-allocation in the constrained WASM heap. */
static size_t npdf_flate_output_hint(const npdf_value *dict,
                                     const npdf_decode_params *params) {
  const size_t max_hint = (size_t)256 * 1024 * 1024;
  const npdf_value *height_v = npdf_value_dict_get_const(dict, "Height");
  if (!height_v || height_v->kind != NPDF_VALUE_NUMBER) return 0;
  int64_t height_i = npdf_value_as_integer(height_v);
  if (height_i <= 0 || (uint64_t)height_i > (uint64_t)SIZE_MAX) return 0;
  size_t height = (size_t)height_i;

  size_t columns = 0;
  size_t colors = 0;
  size_t bpc = 0;
  if (params && params->predictor > 1) {
    columns = (size_t)params->columns;
    colors = (size_t)params->colors;
    bpc = (size_t)params->bits_per_component;
  } else {
    const npdf_value *subtype_v = npdf_value_dict_get_const(dict, "Subtype");
    if (!subtype_v || subtype_v->kind != NPDF_VALUE_NAME ||
        strcmp(npdf_name_cstr(subtype_v), "Image") != 0) {
      return 0;
    }
    const npdf_value *width_v = npdf_value_dict_get_const(dict, "Width");
    if (!width_v || width_v->kind != NPDF_VALUE_NUMBER) return 0;
    int64_t width_i = npdf_value_as_integer(width_v);
    if (width_i <= 0 || (uint64_t)width_i > (uint64_t)SIZE_MAX) return 0;
    columns = (size_t)width_i;

    const npdf_value *mask_v = npdf_value_dict_get_const(dict, "ImageMask");
    int image_mask = mask_v && mask_v->kind == NPDF_VALUE_BOOL &&
                     mask_v->boolean;
    if (image_mask) {
      colors = 1;
      bpc = 1;
    } else {
      const npdf_value *bpc_v =
          npdf_value_dict_get_const(dict, "BitsPerComponent");
      int64_t bpc_i = bpc_v && bpc_v->kind == NPDF_VALUE_NUMBER
                          ? npdf_value_as_integer(bpc_v)
                          : 8;
      if (bpc_i <= 0 || bpc_i > 32) return 0;
      bpc = (size_t)bpc_i;

      const npdf_value *cs_v = npdf_value_dict_get_const(dict, "ColorSpace");
      if (cs_v && cs_v->kind == NPDF_VALUE_NAME) {
        const char *name = npdf_value_name(cs_v);
        if (!name) return 0;
        if (strcmp(name, "DeviceGray") == 0 || strcmp(name, "G") == 0) {
          colors = 1;
        } else if (strcmp(name, "DeviceRGB") == 0 || strcmp(name, "RGB") == 0) {
          colors = 3;
        } else if (strcmp(name, "DeviceCMYK") == 0 ||
                   strcmp(name, "CMYK") == 0) {
          colors = 4;
        }
      } else if (cs_v && cs_v->kind == NPDF_VALUE_ARRAY &&
                 npdf_value_array_length(cs_v) > 0) {
        const npdf_value *kind = npdf_value_array_get_const(cs_v, 0);
        if (kind && kind->kind == NPDF_VALUE_NAME &&
            strcmp(npdf_name_cstr(kind), "Indexed") == 0) {
          colors = 1;
        }
      }
      if (colors == 0) return 0;
    }
  }

  size_t row_samples = 0, row_bits = 0, rounded_bits = 0, row_bytes = 0;
  size_t output_size = 0;
  if (!npdf_size_mul(columns, colors, &row_samples) ||
      !npdf_size_mul(row_samples, bpc, &row_bits) ||
      !npdf_size_add(row_bits, 7, &rounded_bits)) {
    return 0;
  }
  row_bytes = rounded_bits / 8;
  if (params && params->predictor >= 10 && params->predictor <= 15 &&
      !npdf_size_add(row_bytes, 1, &row_bytes)) {
    return 0;
  }
  if (!npdf_size_mul(row_bytes, height, &output_size) ||
      output_size == 0 || output_size > max_hint) {
    return 0;
  }
  return output_size;
}

/* ------------------------------------------------------------------ */
/* single-filter dispatch (port of apply_single_filter)                */
/* ------------------------------------------------------------------ */

static int npdf_apply_single_filter(
    const char *filter_name, const uint8_t *__counted_by(size) data, size_t size,
    const npdf_decode_params *params, int dct_reduction,
    int *decoded_width, int *decoded_height, int *decoded_channels,
    npdf_decoded_stream *out) {
  npdf_decoded_stream *result = out;
  npdf_zero_decoded_stream(result);

  npdf_decode_result step = {0};
#ifdef NPDF_NO_IMAGES
  (void)dct_reduction; (void)decoded_width; (void)decoded_height; (void)decoded_channels;
#endif
  if (strcmp(filter_name, "FlateDecode") == 0 || strcmp(filter_name, "Fl") == 0) {
    (void)npdf_decode_flate(data, size, params, &step);
  } else if (strcmp(filter_name, "ASCII85Decode") == 0 || strcmp(filter_name, "A85") == 0) {
    (void)npdf_decode_ascii85(data, size, params, &step);
  } else if (strcmp(filter_name, "ASCIIHexDecode") == 0 || strcmp(filter_name, "AHx") == 0) {
    (void)npdf_decode_asciihex(data, size, params, &step);
  } else if (strcmp(filter_name, "LZWDecode") == 0 || strcmp(filter_name, "LZW") == 0) {
    (void)npdf_decode_lzw(data, size, params, &step);
  } else if (strcmp(filter_name, "RunLengthDecode") == 0 || strcmp(filter_name, "RL") == 0) {
    (void)npdf_decode_runlength(data, size, params, &step);
  }
#ifndef NPDF_NO_IMAGES
  else if (strcmp(filter_name, "CCITTFaxDecode") == 0 ||
             strcmp(filter_name, "CCF") == 0) {
    /* CCITT needs the image dimensions from the caller (DecodeParms). For
     * CCITTFaxDecode the Width/Height come from the image XObject dict, which
     * the filter layer does not see; without dimensions we cannot decode. */
    size_t out_len = 0;
    int rows = params ? params->rows : 0;
    int k = params ? params->k : 0;
    if (rows > 0) {
      uint8_t *_Owned _Nullable out_data = npdf_ccitt_decode(
          data, size, params->columns, rows, k, params->end_of_line,
          params->encoded_byte_align, params->black_is_1, &out_len);
      if (out_data != NULL) {
        result->size = out_len;
        result->data = out_data;
        result->success = 1;
        return result->success;
      }
    }
    result->error = "CCITTFaxDecode: decode failed";
    return result->success;
  } else if (strcmp(filter_name, "DCTDecode") == 0 || strcmp(filter_name, "DCT") == 0) {
    /* Decode the JPEG to raw pixels. */
    size_t pixel_size = 0;
    uint8_t * _Owned _Nullable pixels = npdf_dct_decode_reduced_counted(
        data, size, dct_reduction, &pixel_size, decoded_width, decoded_height,
        decoded_channels);
    if (pixels != NULL) {
      result->size = pixel_size;
      result->data = pixels;
      result->success = 1;
      return result->success;
    }
    result->error = "DCTDecode: failed to decode JPEG data";
    return result->success;

  }
#ifndef NPDF_NO_JBIG2
  else if (strcmp(filter_name, "JBIG2Decode") == 0) {
    size_t jb_size = 0;
    uint8_t *_Owned _Nullable bits =
        npdf_jbig2_decode_owned(data, size, params, &jb_size);
    if (bits != NULL) {
      result->size = jb_size;
      result->data = bits;
      result->success = 1;
      return result->success;
    }
    result->error = "JBIG2Decode: failed to decode JBIG2 data";
    return result->success;
  }
#endif
#ifndef NPDF_NO_JPX
  else if (strcmp(filter_name, "JPXDecode") == 0) {
    /* 8-bit interleaved samples; the component count comes from the
     * codestream (the image dictionary may omit ColorSpace/BitsPerComponent,
     * PDF 32000-1 7.4.9), so report the geometry like DCTDecode does. */
    size_t jpx_size = 0;
    uint8_t *_Owned _Nullable samples = npdf_jpx_decode_owned(
        data, size, &jpx_size, decoded_width, decoded_height, decoded_channels);
    if (samples != NULL) {
      result->size = jpx_size;
      result->data = samples;
      result->success = 1;
      return result->success;
    }
    result->error = "JPXDecode: failed to decode JPEG 2000 data";
    return result->success;
  }
#endif
#endif
  else if (strcmp(filter_name, "Crypt") == 0) {
    /* Identity crypt filter (decryption is handled at the higher layer). */
    uint8_t *copy = npdf_bytes_dup(data, size);
    if (!copy) {
      result->error = "out of memory";
      return result->success;
    }
    result->size = size;
    result->data = copy;
    result->success = 1;
    return result->success;
  } else {
    result->error = "Unsupported filter type";
    return result->success;
  }

  result->success = step.success;
  if (step.success) {
    size_t step_len = step.length;
    uint8_t *step_data = _Take(step.data);
    result->size = step_len;
    result->data = step_data;
    result->error = NULL;
  } else {
    /* Failed filter: release the partial output; result->data stays NULL. */
    free(_Take(step.data));
    result->size = step.length;
    result->data = NULL;
    result->error = step.error;
  }
  return result->success;
}

/* ------------------------------------------------------------------ */
/* stream decode (port of decode_stream)                               */
/* ------------------------------------------------------------------ */

__unsafe static int npdf_document_decode_stream_impl(
    npdf_document *doc, const npdf_value *stream_obj, uint32_t obj_num,
    uint16_t gen, int dct_reduction, int *decoded_width, int *decoded_height,
    int *decoded_channels, npdf_decoded_stream *out) {
  npdf_decoded_stream *result = out;
  npdf_zero_decoded_stream(result);
  if (decoded_width) *decoded_width = 0;
  if (decoded_height) *decoded_height = 0;
  if (decoded_channels) *decoded_channels = 0;

  if (!stream_obj || stream_obj->kind != NPDF_VALUE_STREAM) {
    result->error = "decode_stream: not a stream object";
    return result->success;
  }

  /* Resolved streams retain the identity used by object-key encryption. */
  if (!obj_num && stream_obj->object_number) {
    obj_num = stream_obj->object_number;
    gen = stream_obj->generation;
  }
  const npdf_value *dict = npdf_value_stream_dict_const(stream_obj);
  if (!dict) {
    result->error = "decode_stream: stream has no dictionary";
    return result->success;
  }
  size_t current_size = npdf_value_stream_size(stream_obj);
  const uint8_t *__bidi_indexable current_data =
      npdf_stream_bytes(npdf_value_stream_data(stream_obj), current_size);
  uint8_t *_Owned _Nullable decrypted = NULL; /* owned when decryption happened */

  /* Decrypt the stream bytes before decompression; inline images were decrypted
   * with their content stream. */
  char crypt_filter[32];
  if (obj_num && npdf_security_stream_filter(&doc->security, dict, crypt_filter)) {
    uint8_t *__single _Owned _Nullable dec = NULL;
    size_t dec_len = 0;
    int dec_ok = npdf_security_decrypt_stream(&doc->security, current_data, current_size,
                                              obj_num, gen, crypt_filter, &dec, &dec_len);
    if (dec_ok && dec != NULL) {
      decrypted = _Take(dec);
      current_size = dec_len;
      current_data = npdf_stream_bytes(decrypted, dec_len);
    }
  }

  const npdf_value *filter_v = npdf_value_dict_get_const(dict, "Filter");
  if (!filter_v) {
    /* Decryption already produced caller-owned storage. Transfer it directly
     * for an identity filter instead of allocating and copying it again. */
    uint8_t *_Owned _Nullable _dec = _Take(decrypted);
    uint8_t *_Owned _Nullable _dup = npdf_bytes_dup(current_data, current_size);
    result->size = current_size;
    result->data = _dup;
    free(_dec);
    if (!result->data) {
      result->error = "out of memory";
      return result->success;
    }
    result->success = 1;
    return result->success;
  }

  /* Filter names are terminated strings owned by the value tree, which lives
   * for the duration of this decode. */
  const char *__null_terminated filter_names[16] = {0};
  size_t filter_count = 0;
  if (filter_v->kind == NPDF_VALUE_NAME) {
    const char *__null_terminated fn = npdf_value_name(filter_v);
    if (!fn) {
      free(decrypted);
      result->error = "decode_stream: invalid filter name";
      return result->success;
    }
    filter_names[filter_count] = fn;
    filter_count++;
  } else if (filter_v->kind == NPDF_VALUE_ARRAY) {
    size_t arr_len = npdf_value_array_length(filter_v);
    for (size_t i = 0; i < arr_len; ++i) {
      const npdf_value *item = npdf_value_array_get_const(filter_v, i);
      if (!item || item->kind != NPDF_VALUE_NAME) {
        free(decrypted);
        result->error = "decode_stream: Filter array contains non-name element";
        return result->success;
      }
      if (filter_count >= 16) {
        free(decrypted);
        result->error = "decode_stream: too many filters";
        return result->success;
      }
      const char *__null_terminated fn = npdf_value_name(item);
      if (!fn) {
        free(decrypted);
        result->error = "decode_stream: invalid filter name";
        return result->success;
      }
      filter_names[filter_count] = fn;
      filter_count++;
    }
  } else {
    free(decrypted);
    result->error = "decode_stream: Filter must be a name or array";
    return result->success;
  }

  /* An empty Filter array is the identity transform. It is unusual but valid
   * enough to handle consistently with a missing Filter entry. */
  if (filter_count == 0) {
    uint8_t *_Owned _Nullable _dec = _Take(decrypted);
    uint8_t *_Owned _Nullable _dup = npdf_bytes_dup(current_data, current_size);
    result->size = current_size;
    result->data = _dup;
    free(_dec);
    if (!result->data) {
      result->error = "out of memory";
      return result->success;
    }
    result->success = 1;
    return result->success;
  }

  /* Build per-filter decode parameters from DecodeParms. */
  npdf_decode_params params_list[16];
  size_t params_count = 0;
  const npdf_value *params_v = npdf_value_dict_get_const(dict, "DecodeParms");
  if (params_v && params_v->kind == NPDF_VALUE_DICT) {
    if (params_count < 16) {
      npdf_parse_decode_params(params_v, &params_list[params_count++]);
    }
  } else if (params_v && params_v->kind == NPDF_VALUE_ARRAY) {
    size_t arr_len = npdf_value_array_length(params_v);
    for (size_t i = 0; i < arr_len; ++i) {
      const npdf_value *item = npdf_value_array_get_const(params_v, i);
      if (!item) continue;
      if (params_count >= 16) {
        break;
      }
      if (item->kind == NPDF_VALUE_DICT) {
        npdf_parse_decode_params(item, &params_list[params_count++]);
      } else if (item->kind == NPDF_VALUE_NULL) {
        npdf_decode_params def;
        npdf_zero_decode_params(&def);
        def.predictor = 1;
        def.colors = 1;
        def.bits_per_component = 8;
        def.columns = 1;
        def.early_change = 1;
        def.end_of_block = 1;
        npdf_params_copy(&params_list[params_count++], &def);
      } else {
        free(decrypted);
        result->error = "decode_stream: DecodeParms array contains invalid element";
        return result->success;
      }
    }
  }
  while (params_count < filter_count) {
    npdf_decode_params def;
    npdf_zero_decode_params(&def);
    def.predictor = 1;
    def.colors = 1;
    def.bits_per_component = 8;
    def.columns = 1;
    def.early_change = 1;
    def.end_of_block = 1;
    npdf_params_copy(&params_list[params_count++], &def);
  }
  for (size_t i = 0; i < params_count; ++i) {
    params_list[i].flate_context = doc->flate_context;
    const char *__null_terminated fn = filter_names[i];
    if (fn && (strcmp(fn, "FlateDecode") == 0 || strcmp(fn, "Fl") == 0)) {
      params_list[i].expected_output_size =
          npdf_flate_output_hint(dict, &params_list[i]);
    }
  }

  /* JBIG2Decode: resolve + decode /JBIG2Globals once; params borrow it until
   * the filter chain has run (destroyed on every exit below). */
  npdf_decoded_stream jbig2_globals_ds;
  npdf_zero_decoded_stream(&jbig2_globals_ds);
  for (size_t i = 0; i < params_count && i < filter_count; ++i) {
    const char *__null_terminated fn = filter_names[i];
    if (!fn || strcmp(fn, "JBIG2Decode") != 0) continue;
    const npdf_value *dp = NULL;
    if (params_v && params_v->kind == NPDF_VALUE_DICT && i == 0) {
      dp = params_v;
    } else if (params_v && params_v->kind == NPDF_VALUE_ARRAY) {
      dp = npdf_value_array_get_const(params_v, i);
    }
    const npdf_value *g = (dp && dp->kind == NPDF_VALUE_DICT)
                              ? npdf_value_dict_get_const(dp, "JBIG2Globals")
                              : NULL;
    if (g && g->kind == NPDF_VALUE_REFERENCE && !jbig2_globals_ds.success) {
      npdf_resolved_object gro;
      npdf_zero_resolved_object(&gro);
      if (npdf_document_load_object(doc, g->ref.object_number,
                                    g->ref.generation, &gro) &&
          gro.success && gro.value.kind == NPDF_VALUE_STREAM) {
        npdf_document_decode_stream(doc, &gro.value, g->ref.object_number,
                                    g->ref.generation, &jbig2_globals_ds);
      }
      npdf_resolved_object_destroy(&gro);
    }
    if (jbig2_globals_ds.success && jbig2_globals_ds.data) {
      npdf_jbig2_borrow_globals(&params_list[i], &jbig2_globals_ds);
    }
  }

  /* Apply filters in sequence. */
  const uint8_t *__bidi_indexable cur = current_data;
  size_t cur_size = current_size;
  uint8_t *owned = NULL;

  for (size_t i = 0; i < filter_count; ++i) {
    npdf_decoded_stream step;
    const char *__null_terminated fn = filter_names[i];
    if (!fn) break;
    npdf_apply_single_filter(fn, cur, cur_size,
                             &params_list[i], dct_reduction,
                             decoded_width, decoded_height,
                             decoded_channels, &step);
    if (!step.success) {
      free(owned);
      free(decrypted);
      npdf_decoded_stream_destroy(&jbig2_globals_ds);
      result->error = step.error;
      return result->success;
    }
    free(owned);
    owned = step.data;
    /* A filter may legitimately produce 0 bytes (non-null, size 0): a
     * zero-length counted pointer cannot become a single-element view. */
    cur = step.size ? npdf_stream_bytes(step.data, step.size) : NULL;
    cur_size = step.size;
  }

  npdf_decoded_stream_destroy(&jbig2_globals_ds);
  free(decrypted);
  result->size = cur_size;
  result->data = owned;
  result->success = 1;
  return result->success;
}

int npdf_document_decode_stream(npdf_document *doc,
                                const npdf_value *stream_obj,
                                uint32_t obj_num,
                                uint16_t gen,
                                npdf_decoded_stream *out) {
  return npdf_document_decode_stream_impl(doc, stream_obj, obj_num, gen, 1,
                                          NULL, NULL, NULL, out);
}

int npdf_document_decode_stream_reduced_dct(
    npdf_document *doc, const npdf_value *stream_obj, uint32_t obj_num,
    uint16_t gen, int reduction, int *decoded_width, int *decoded_height,
    int *decoded_channels, npdf_decoded_stream *out) {
  return npdf_document_decode_stream_impl(
      doc, stream_obj, obj_num, gen, reduction, decoded_width, decoded_height,
      decoded_channels, out);
}

/* Joined page contents stop growing here; arrays can repeat a stream. */
#define NPDF_CONTENTS_MAX ((size_t)512 << 20)

typedef struct {
  size_t cap;
  uint8_t *_Owned _Nullable __counted_by_or_null(cap) data;
  size_t used;
} npdf_contents_buffer;

static int npdf_contents_append(npdf_contents_buffer *out,
                                const npdf_decoded_stream *part) {
  if (part->size >= NPDF_CONTENTS_MAX - out->used) return 0;
  const size_t need = out->used + part->size + 1;
  if (need > out->cap) {
    size_t cap = out->cap * 2 > need ? out->cap * 2 : need;
    uint8_t *_Owned _Nullable grown = (uint8_t *)malloc(cap);
    if (!grown) return 0;
    const uint8_t *_Nullable __bidi_indexable before = out->data;
    uint8_t *__bidi_indexable to = grown;
    if (before && out->used) npdf_memcpy_bytes(to, before, out->used);
    free(_Take(out->data));
    out->cap = cap;
    out->data = grown;
  }
  uint8_t *_Nullable __bidi_indexable to = out->data;
  const uint8_t *_Nullable __bidi_indexable added = part->data;
  if (!to) return 0;
  if (added && part->size) npdf_memcpy_bytes(to + out->used, added, part->size);
  to[need - 1] = '\n';
  out->used = need;
  return 1;
}

__unsafe static void npdf_contents_collect(npdf_document *doc, const npdf_value *v,
                                  npdf_contents_buffer *out, uint32_t *failed,
                                  int depth) {
  (void)depth;
  if (!v) return;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  npdf_worklist_init(&cleanup, (size_t)1 << 20);
  if (!npdf_worklist_push(&stack, (uintptr_t)v)) {
    ++*failed;
    goto done;
  }
  while (stack.count) {
    const npdf_value *cur =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&stack));
    if (cur->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object *ro =
          (npdf_resolved_object *)malloc(sizeof(npdf_resolved_object));
      if (!ro) {
        ++*failed;
        continue;
      }
      npdf_document_load_object(doc, cur->ref.object_number, cur->ref.generation, ro);
      if (ro->success) {
        if (!npdf_worklist_push(&cleanup, (uintptr_t)ro) ||
            !npdf_worklist_push(&stack, (uintptr_t)&ro->value)) {
          npdf_resolved_object_destroy(ro);
          free(ro);
          ++*failed;
        }
      } else {
        npdf_resolved_object_destroy(ro);
        free(ro);
        ++*failed;
      }
    } else if (cur->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(cur);
      for (size_t i = n; i > 0; --i) {
        const npdf_value *item = npdf_value_array_get_const(cur, i - 1);
        if (item && !npdf_worklist_push(&stack, (uintptr_t)item)) {
          ++*failed;
          break;
        }
      }
    } else if (cur->kind == NPDF_VALUE_STREAM) {
      npdf_decoded_stream part;
      npdf_document_decode_stream(doc, cur, cur->object_number, cur->generation, &part);
      if (!part.success || !npdf_contents_append(out, &part)) ++*failed;
      npdf_decoded_stream_destroy(&part);
    }
  }
done:
  while (cleanup.count) {
    npdf_resolved_object *ro =
        __unsafe_forge_single(npdf_resolved_object *, (void *)npdf_worklist_pop(&cleanup));
    npdf_resolved_object_destroy(ro);
    free(ro);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&cleanup);
}

int npdf_document_stream_is_empty(npdf_document *doc, const npdf_value *stream_obj,
                                  uint32_t obj_num, uint16_t gen) {
  size_t size = npdf_value_stream_size(stream_obj);
  if (size == 0) return 1;
  if (size > 64) return 0; /* 16 bytes for AES to start with, up to 16 to fill up, and Flate */
  npdf_decoded_stream d = {0};
  int empty = npdf_document_decode_stream(doc, stream_obj, obj_num, gen, &d) && d.size == 0;
  npdf_decoded_stream_destroy(&d);
  return empty;
}

int npdf_page_decode_contents(npdf_document *doc, const npdf_value *page_dict,
                              npdf_decoded_stream *out,
                              uint32_t *_Nullable failed) {
  uint32_t bad = 0;
  npdf_zero_decoded_stream(out);
  const npdf_value *_Nullable contents =
      npdf_value_dict_get_const(page_dict, "Contents");
  npdf_contents_buffer joined = {0};
  if (contents) npdf_contents_collect(doc, contents, &joined, &bad, 0);
  const size_t used = joined.used;
  uint8_t *_Owned _Nullable data = _Take(joined.data);
  if (data && used) {
    out->data = data;
    out->size = used;
    out->success = 1;
  } else {
    free(data);
  }
  if (failed) *failed = bad;
  return out->success;
}

void npdf_decoded_stream_destroy(npdf_decoded_stream *_Empties stream) {
  free(_Take(stream->data));
  _Set(stream->data, stream->size, NULL, 0);
  stream->success = 0;
  stream->error = NULL;
}

/* ------------------------------------------------------------------ */
/* object cache                                                        */
/* ------------------------------------------------------------------ */

#define NPDF_OBJECT_CACHE_MAX 1024
/* Keep `value` as object `key`, in place of what is known about it. */
__unsafe static int npdf_put_object(npdf_document *doc, uint64_t key, const npdf_value *value) {
  const npdf_imap_entry *known = npdf_imap_get(&doc->object_cache, key);
  if (known && known->v0 < doc->cached_count) {
    npdf_value copy;
    npdf_value_init(&copy);
    if (!npdf_value_copy(&copy, value)) return 0;
    npdf_value *_Nullable __bidi_indexable all = doc->cached_values;
    if (!all || known->v0 >= doc->cached_cap) return 0;
    npdf_value_destroy(&all[known->v0]);
    npdf_value_init(&all[known->v0]);
    npdf_value_move(&all[known->v0], &copy);
    return 1;
  }
  if (doc->cached_count >= doc->cached_cap) {
    size_t new_cap = doc->cached_cap ? doc->cached_cap * 2 : 16;
    npdf_value *tmp = (npdf_value *)calloc(new_cap, sizeof(npdf_value));
    if (!tmp) {
      return 0;
    }
    if (doc->cached_values && doc->cached_count > 0) {
      for (size_t i = 0; i < doc->cached_count; ++i) tmp[i] = doc->cached_values[i];
    }
    free(doc->cached_values);
    doc->cached_cap = new_cap;
    doc->cached_values = tmp;
  }
  size_t index = doc->cached_count;
  if (!doc->cached_values || index >= doc->cached_cap) return 0;
  npdf_value *slot = &doc->cached_values[index];
  npdf_value_init(slot);
  if (!npdf_value_copy(slot, value)) {
    npdf_value_destroy(slot);
    return 0;
  }
  doc->cached_count++;
  npdf_imap_set(&doc->object_cache, key, index, 0);
  return 1;
}

static int npdf_cache_object(npdf_document *doc, uint64_t key, const npdf_value *value) {
  return doc->cached_count < NPDF_OBJECT_CACHE_MAX && npdf_put_object(doc, key, value);
}

/* ------------------------------------------------------------------ */
/* object stream cache (LRU of decoded object streams)                 */
/* ------------------------------------------------------------------ */


static void npdf_osc_touch(npdf_document *doc, size_t idx) {
  if (!doc->osc_order) return;
  size_t *__bidi_indexable order = doc->osc_order;
  size_t at = doc->osc_order_count;
  for (size_t i = 0; i < doc->osc_order_count; ++i) {
    if (order[i] == idx) {
      at = i;
      break;
    }
  }
  if (at == doc->osc_order_count) {
    if (doc->osc_order_count < doc->osc_capacity) {
      order[doc->osc_order_count++] = idx;
    }
    return;
  }
  /* Capacity is deliberately tiny (currently four). Calling the general
   * memmove runtime for a 0--24 byte LRU rotation costs more than the copies,
   * especially in WASM and for PDFs containing thousands of compressed
   * objects. */
  for (size_t i = at; i + 1 < doc->osc_order_count; ++i) {
    order[i] = order[i + 1];
  }
  order[doc->osc_order_count - 1] = idx;
}


__unsafe static size_t npdf_osc_insert(npdf_document *doc, uint32_t stream_num,
                              uint8_t *data, size_t size) {
  npdf_osc_entry *oe = doc->osc_entries;
  size_t slot;
  if (doc->osc_count < doc->osc_capacity) {
    slot = doc->osc_count++;
  } else {
    size_t *order = doc->osc_order;
    slot = order[0];
    free(oe[slot].data);
  }
  oe[slot].data = data;
  oe[slot].size = size;
  oe[slot].stream_num = stream_num;
  npdf_imap_set(&doc->object_stream_cache, stream_num, slot, 0);
  npdf_osc_touch(doc, slot);
  return slot;
}

typedef struct { uint8_t *_Nullable _Unchecked data; size_t size; } npdf_osc_out;

__unsafe static int npdf_osc_get(npdf_document *doc, uint32_t stream_num,
                        const npdf_value *stream_value, npdf_osc_out *out) {
  npdf_osc_entry *oe = doc->osc_entries;
  const npdf_imap_entry *e =
      npdf_imap_get(&doc->object_stream_cache, (uint64_t)stream_num);
  if (e && e->v0 < doc->osc_capacity && oe[e->v0].stream_num == stream_num) {
    npdf_osc_touch(doc, e->v0);
    out->data = oe[e->v0].data;
    out->size = oe[e->v0].size;
    return 1;
  }
  npdf_decoded_stream decoded;
  npdf_document_decode_stream(doc, stream_value, stream_num, 0, &decoded);
  if (!decoded.success) {
    npdf_decoded_stream_destroy(&decoded);
    return 0;
  }
  size_t slot = npdf_osc_insert(doc, stream_num, decoded.data, decoded.size);
  oe = doc->osc_entries;
  out->data = oe[slot].data;
  out->size = oe[slot].size;
  return 1;
}

/* ------------------------------------------------------------------ */
/* object resolution                                                   */
/* ------------------------------------------------------------------ */

__unsafe static int npdf_load_object_from_stream(npdf_document *doc,
                                        uint32_t object_number,
                                        uint16_t generation,
                                        uint32_t stream_object_number,
                                        uint32_t index, npdf_value *out) {
  if (!out) {
    return 0;
  }
  /* Compressed objects are always generation 0 per PDF spec. */
  if (generation != 0) {
    generation = 0;
  }

  npdf_resolved_object stream_obj;
  npdf_document_load_object(doc, stream_object_number, 0, &stream_obj);
  if (!stream_obj.success || stream_obj.value.kind != NPDF_VALUE_STREAM) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }

  npdf_value *dict = npdf_value_stream_dict(&stream_obj.value);
  if (!dict) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }
  npdf_value *n_v = npdf_value_dict_get(dict, "N");
  if (!n_v || n_v->kind != NPDF_VALUE_NUMBER) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }
  uint32_t object_count = (uint32_t)npdf_value_as_integer(n_v);
  npdf_value *first_v = npdf_value_dict_get(dict, "First");
  if (!first_v || first_v->kind != NPDF_VALUE_NUMBER) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }
  uint32_t first_offset = (uint32_t)npdf_value_as_integer(first_v);
  if (object_count == 0 || index >= object_count) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }

  npdf_osc_out osc_out = {0};
  size_t size = 0;
  if (!npdf_osc_get(doc, stream_object_number, &stream_obj.value, &osc_out)) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }
  size = osc_out.size;
  const uint8_t *__bidi_indexable data = npdf_stream_bytes(osc_out.data, size);
  if (first_offset > size) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }

  /* Parse the header: pairs of (object id, offset). Bound the count before
   * allocating: it must fit size_t arithmetic and make sense for the header
   * bytes that actually exist (each entry needs >= 2 bytes in `data`). */
  size_t entries_bytes = 0;
  if (!npdf_size_mul((size_t)object_count, sizeof(uint32_t), &entries_bytes) ||
      (size_t)object_count > (first_offset / 2) + 1 ||
      (size_t)object_count > 10000000ULL) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }
  uint32_t *entry_ids = (uint32_t *)malloc(entries_bytes);
  uint32_t *entry_offsets = (uint32_t *)malloc(entries_bytes);
  if (!entry_ids || !entry_offsets) {
    free(entry_ids);
    free(entry_offsets);
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }

  size_t pos = 0;
  for (uint32_t i = 0; i < object_count; ++i) {
    while (pos < first_offset) {
      uint8_t c = data[pos];
      if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
        break;
      }
      pos++;
    }
    uint32_t id = 0;
    int has_digit = 0;
    while (pos < first_offset) {
      uint8_t c = data[pos];
      if (c < '0' || c > '9') {
        break;
      }
      has_digit = 1;
      id = id * 10 + (uint32_t)(c - '0');
      pos++;
    }
    if (!has_digit) {
      free(entry_ids);
      free(entry_offsets);
      npdf_resolved_object_destroy(&stream_obj);
      return 0;
    }
    while (pos < first_offset) {
      uint8_t c = data[pos];
      if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
        break;
      }
      pos++;
    }
    uint32_t offset_val = 0;
    has_digit = 0;
    while (pos < first_offset) {
      uint8_t c = data[pos];
      if (c < '0' || c > '9') {
        break;
      }
      has_digit = 1;
      offset_val = offset_val * 10 + (uint32_t)(c - '0');
      pos++;
    }
    if (!has_digit) {
      free(entry_ids);
      free(entry_offsets);
      npdf_resolved_object_destroy(&stream_obj);
      return 0;
    }
    entry_ids[i] = id;
    entry_offsets[i] = offset_val;
  }

  if (index >= object_count) {
    free(entry_ids);
    free(entry_offsets);
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }

  uint32_t object_offset = entry_offsets[index];
  uint32_t object_id_from_stream = entry_ids[index];

  size_t content_start = (size_t)first_offset + object_offset;
  size_t content_end = size;
  if (index + 1 < object_count) {
    size_t next_offset = (size_t)first_offset + entry_offsets[index + 1];
    if (next_offset <= size) {
      content_end = next_offset;
    }
  }
  free(entry_ids);
  free(entry_offsets);

  if (object_id_from_stream != object_number) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }

  if (content_start >= size || content_end <= content_start) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }

  npdf_parser p;
  npdf_parser_init(&p, data + content_start, content_end - content_start);
  npdf_value parsed;
  npdf_value_init(&parsed);
  int ok = npdf_parse_object(&p, &parsed);
  if (!ok) {
    npdf_value_destroy(&parsed);
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }

  npdf_value_move(out, &parsed);
  npdf_resolved_object_destroy(&stream_obj);
  return 1;
}

/* The parser finds the end of a stream with an indirect /Length by its
 * keyword and so cannot tell a line break before it from data that ends in
 * one, or "endstream" within the data. Use the real length if the keyword
 * follows there, and return the position after it; else 0. */
static size_t npdf_use_indirect_length(npdf_document *doc, npdf_value *v,
                                              size_t start) {
  const npdf_value *dict = npdf_value_stream_dict_const(v);
  const npdf_value *length = dict ? npdf_value_dict_get_const(dict, "Length") : NULL;
  if (!length || length->kind != NPDF_VALUE_REFERENCE ||
      doc->resolve_depth >= NPDF_MAX_RESOLVE_DEPTH)
    return 0;
  npdf_resolved_object r;
  doc->resolve_depth++;
  int ok = npdf_document_load_object(doc, length->ref.object_number,
                                     length->ref.generation, &r);
  doc->resolve_depth--;
  int64_t n = ok && r.value.kind == NPDF_VALUE_NUMBER ? npdf_value_as_integer(&r.value) : -1;
  npdf_resolved_object_destroy(&r);
  if (n < 0 || (uint64_t)n > doc->data_size - start || (size_t)n == v->stream.size) return 0;
  npdf_parser p;
  npdf_parser_init(&p, npdf_doc_data(doc), doc->data_size);
  p.pos = start + (size_t)n;
  uint8_t c = 0;
  while (npdf_parser_peek(&p, &c) && (c == '\r' || c == '\n' || c == ' ')) p.pos++;
  if (!npdf_parser_consume_keyword(&p, "endstream")) return 0;
  uint8_t *__bidi_indexable sd;
  __unsafe {
    sd = npdf_mut_bytes_view((void *)(npdf_doc_data(doc) + start),
                             n > 0 ? (size_t)n : 1);
  }
  v->stream.data = sd;
  v->stream.size = (size_t)n;
  return p.pos;
}

/* Read a number of at most ten digits. Returns the offset after it, or 0. */
static size_t npdf_scan_number(const uint8_t *__counted_by(size) d, size_t size, size_t at,
                               uint64_t *out) {
  const size_t start = at;
  uint64_t v = 0;
  for (; at < size && at - start < 10 && d[at] >= '0' && d[at] <= '9'; ++at)
    v = v * 10 + (uint64_t)(d[at] - '0');
  *out = v;
  return at > start ? at : 0;
}

static size_t npdf_scan_space(const uint8_t *__counted_by(size) d, size_t size, size_t at) {
  while (at < size && npdf_is_ws(d[at])) ++at;
  return at;
}

/* If an object header "N G obj" starts at `at`: the offset of what follows it. */
static size_t npdf_scan_header(const uint8_t *__counted_by(size) d, size_t size, size_t at,
                               uint64_t *key) {
  uint64_t number = 0, generation = 0;
  size_t next = npdf_scan_number(d, size, at, &number);
  at = next ? npdf_scan_space(d, size, next) : next;
  if (at == next) return 0;
  next = npdf_scan_number(d, size, at, &generation);
  at = next ? npdf_scan_space(d, size, next) : next;
  if (at == next || size - at < 3 || d[at] != 'o' || d[at + 1] != 'b' || d[at + 2] != 'j')
    return 0;
  if (number == 0 || number > UINT32_MAX || generation > UINT16_MAX) return 0;
  *key = number << 32 | generation;
  return npdf_scan_space(d, size, at + 3);
}

static int npdf_scan_word(const uint8_t *__counted_by(size) d, size_t size, size_t at,
                                   const char *__null_terminated word) {
  const size_t n = strlen(word);
  return size - at >= n &&
         npdf_memcmp_bytes(d + at, __null_terminated_to_indexable(word), n) == 0;
}

/* Whether an object that lacks its "endobj" is complete all the same: something else
 * starts there, or the file ends. */
static int npdf_object_ends_at(const npdf_document *doc, size_t at) {
  const uint8_t *__bidi_indexable d = npdf_doc_data(doc);
  uint64_t key = 0;
  return at >= doc->data_size || npdf_scan_header(d, doc->data_size, at, &key) != 0 ||
         npdf_scan_word(d, doc->data_size, at, "xref") ||
         npdf_scan_word(d, doc->data_size, at, "trailer") ||
         npdf_scan_word(d, doc->data_size, at, "startxref");
}

int npdf_document_load_object(npdf_document *doc,
                              uint32_t obj_num, uint16_t gen,
                              npdf_resolved_object *out) {
  npdf_resolved_object *result = out;
  npdf_zero_resolved_object(result);
  npdf_value_init(&result->value);

  uint64_t key = ((uint64_t)obj_num << 32) | (uint64_t)gen;

  /* Object cache. */
  const npdf_imap_entry *ce = npdf_imap_get(&doc->object_cache, key);
  if (ce) {
    size_t ci = ce->v0;
    result->success = 0;
    if (doc->cached_values && ci < doc->cached_count)
      result->success = npdf_value_copy(&result->value, &doc->cached_values[ci]);
    if (!result->success) {
      result->error = "out of memory";
    }
    return result->success;
  }

  if (!doc->xref_built) {
    if (!npdf_build_object_offset_cache(doc)) {
      result->error = "failed to build xref offset cache";
      return result->success;
    }
    doc->xref_built = 1;
  }

  size_t body_offset = 0;
  int have_offset = 0;

  const npdf_imap_entry *oe = npdf_imap_get(&doc->object_offsets, key);
  if (oe && oe->v1 == NPDF_OFFSET_FREED) {
    result->error = "Object was freed";
    return 0;
  }
  if ((!oe || oe->v1) && gen != 0) {
    oe = npdf_imap_get(&doc->object_offsets, (uint64_t)obj_num << 32);
  }
  if (oe && !oe->v1) {
    body_offset = (size_t)oe->v0;
    have_offset = 1;
  }

  if (!have_offset) {
    const npdf_imap_entry *se =
        npdf_imap_get(&doc->object_stream_entries, key);
    if (!se && gen != 0) {
      se = npdf_imap_get(&doc->object_stream_entries, (uint64_t)obj_num << 32);
    }
    if (se) {
      if (doc->resolve_depth >= NPDF_MAX_RESOLVE_DEPTH) {
        result->error = "Object stream resolution exceeded depth limit";
        return result->success;
      }
      npdf_value from_stream;
      npdf_value_init(&from_stream);
      doc->resolve_depth++;
      int ok = npdf_load_object_from_stream(doc, obj_num, gen,
                                            (uint32_t)se->v0, (uint32_t)se->v1,
                                            &from_stream);
      doc->resolve_depth--;
      if (ok) {
        from_stream.object_number = obj_num;
        from_stream.generation = gen;
        if (npdf_should_cache_resolved_object(&from_stream)) {
          npdf_cache_object(doc, key, &from_stream);
        }
        npdf_value_move(&result->value, &from_stream);
        result->success = 1;
        return result->success;
      }
      npdf_value_destroy(&from_stream);
      result->error = "Failed to load object from object stream";
      return result->success;
    }

    if (doc->scanned || /* then it is not there */
        !npdf_find_indirect_object_body_offset(doc, obj_num, gen,
                                               &body_offset)) {
      result->error = "Failed to locate object";
      return result->success;
    }
  }

  npdf_parser p;
  npdf_parser_init(&p, npdf_doc_data(doc), doc->data_size);
  p.borrow_stream_data = 1;
  p.pos = body_offset;

  if (!npdf_parser_skip_whitespace(&p)) {
    result->error = "Failed to prepare object stream";
    return result->success;
  }
  if (!npdf_parse_object(&p, &result->value)) {
    npdf_value_destroy(&result->value);
    npdf_value_init(&result->value);
    result->error = "Failed to parse object";
    return result->success;
  }
  if (result->value.kind == NPDF_VALUE_STREAM) {
    size_t end = npdf_use_indirect_length(doc, &result->value, p.stream_start);
    if (end) p.pos = end;
  }
  if (!npdf_parser_skip_whitespace(&p)) {
    npdf_value_destroy(&result->value);
    npdf_value_init(&result->value);
    result->error = "Failed to parse object";
    return result->success;
  }
  const size_t after = p.pos;
  if (!npdf_parser_consume_keyword(&p, "endobj") && !npdf_object_ends_at(doc, after)) {
    npdf_value_destroy(&result->value);
    npdf_value_init(&result->value);
    result->error = "Missing endobj for object";
    return result->success;
  }

  result->value.object_number = obj_num;
  result->value.generation = gen;
  if (obj_num != doc->encrypt &&
      !npdf_security_decrypt_strings(&doc->security, &result->value, obj_num,
                                     gen, 0)) {
    npdf_value_destroy(&result->value);
    npdf_value_init(&result->value);
    result->error = "out of memory";
    return result->success;
  }
  result->success = 1;
  if (npdf_should_cache_resolved_object(&result->value)) {
    npdf_cache_object(doc, key, &result->value);
  }
  return result->success;
}

/* __unsafe: the checker can't see that the NULL early return leaves nothing
 * owned (same false positive as npdf_value_destroy). */
__unsafe void npdf_resolved_object_destroy(npdf_resolved_object *_Empties result) {
  if (!result) {
    return;
  }
  npdf_value_destroy(&result->value);
  npdf_zero_resolved_object(result);
}

/* ------------------------------------------------------------------ */
/* open / close / accessors                                            */
/* ------------------------------------------------------------------ */

static int npdf_open_parse_header(const uint8_t *__counted_by(size) addr, size_t size,
                                  npdf_document *doc) {
  if (size < 8) {
    npdf_set_error(doc, NPDF_ERROR_MALFORMED, "data too small");
    return 0;
  }

  size_t pdf_offset = 0;
  if (addr[0] == '%' && addr[1] == 'P' && addr[2] == 'D' && addr[3] == 'F' &&
      addr[4] == '-' && addr[6] == '.') {
    pdf_offset = 0;
  } else {
    size_t scan_limit = size < 4096 ? size : 4096;
    int found = 0;
    for (size_t i = 1; i + 7 < scan_limit; ++i) {
      if (addr[i] == '%' && addr[i + 1] == 'P' && addr[i + 2] == 'D' &&
          addr[i + 3] == 'F' && addr[i + 4] == '-' && addr[i + 6] == '.') {
        pdf_offset = i;
        found = 1;
        break;
      }
    }
    if (!found) {
      npdf_set_error(doc, NPDF_ERROR_MALFORMED, "PDF header not found");
      return 0;
    }
  }

  doc->data_size = size - pdf_offset;
  doc->data = addr + pdf_offset;
  doc->version_major = (int)(npdf_doc_data(doc)[5] - '0');
  doc->version_minor = (int)(npdf_doc_data(doc)[7] - '0');
  return 1;
}

int npdf_document_open(const uint8_t *__counted_by(size) data, size_t size, npdf_document_out *out) {
  return npdf_document_open_password(data, size, "", out);
}

int npdf_document_open_password(const uint8_t *__counted_by(size) data, size_t size,
                                const char *__null_terminated password,
                                npdf_document_out *out) {
  return npdf_document_open_secured(data, size, password, NULL, out);
}
/* ------------------------------------------------------------------ */
/* repair: an index made from the file itself                          */
/* ------------------------------------------------------------------ */

/* Object streams are decoded for the index only up to this many bytes in all. */
#define NPDF_REPAIR_MAX_DECODED ((size_t)256 * 1024 * 1024)
/* So many objects are tried as the catalog. */
#define NPDF_REPAIR_MAX_ROOTS 2000

typedef struct {
  npdf_imap direct;  /* (obj<<32|gen) -> body offset of the last one in the file */
  npdf_q64 packs;    /* object streams: number, body offset, ... */
  npdf_q64 trailers; /* offsets of dictionaries and of xref streams */
  npdf_q64 catalogs; /* numbers of objects that may be one */
  npdf_imap pages;   /* number of an object that may be a page -> its first place */
  size_t stream_end; /* the next "endstream", or SIZE_MAX */
  int cut_streams;   /* without an end that were looked at */
} npdf_scan;

/* A cut-off file has one stream without an end; some more may be damaged. */
#define NPDF_REPAIR_MAX_CUT_STREAMS 8

static void npdf_scan_destroy(npdf_scan *_Empties s) {
  npdf_imap_destroy(&s->direct);
  npdf_q64_destroy(&s->packs);
  npdf_q64_destroy(&s->trailers);
  npdf_q64_destroy(&s->catalogs);
  npdf_imap_destroy(&s->pages);
}

/* Whether the name Page starts at `at`. */
static int npdf_scan_page(const uint8_t *__counted_by(size) d, size_t size, size_t at) {
  if (d[at] != '/' || !npdf_scan_word(d, size, at, "/Page")) return 0;
  if (size - at == 5) return 1;
  const uint8_t c = d[at + 5];
  return npdf_is_ws(c) || c == '/' || c == '>' || c == '<' || c == '[' || c == '(' || c == '%';
}

/* Object `number`, the `index`th in the stream at `offset`, may be a page. */
static void npdf_scan_note_page(npdf_scan *s, uint64_t number, size_t offset, size_t index) {
  const size_t most = ((size_t)1 << 20) - 1;
  const uint64_t place = (uint64_t)offset << 20 | (index < most ? index : most);
  const npdf_imap_entry *known = npdf_imap_get(&s->pages, number);
  if (!known || known->v0 > place) npdf_imap_set(&s->pages, number, place, 0);
}

/* Take note of the stream object with that body, and return where it ends: what is
 * inside may look like objects. `at` is after the keyword "stream". */
static size_t npdf_scan_stream(npdf_document *doc, npdf_scan *s, uint64_t key,
                                        size_t body, size_t at) {
  const size_t size = doc->data_size;
  if (s->stream_end < at) {
    const uint8_t *__bidi_indexable d = npdf_doc_data(doc);
    size_t e = at;
    while (e < size && !(d[e] == 'e' && npdf_scan_word(d, size, e, "endstream"))) ++e;
    s->stream_end = e < size ? e : SIZE_MAX;
  }
  const int cut = s->stream_end == SIZE_MAX;
  if (cut && s->cut_streams++ >= NPDF_REPAIR_MAX_CUT_STREAMS) return at;
  npdf_parser p;
  npdf_parser_init(&p, npdf_doc_data(doc), doc->data_size);
  p.borrow_stream_data = 1;
  p.pos = body;
  npdf_value v;
  npdf_value_init(&v);
  size_t end = cut ? at : s->stream_end;
  if (npdf_parse_object(&p, &v) && v.kind == NPDF_VALUE_STREAM && p.pos > at) {
    if (!cut || p.pos < size) end = p.pos;
    const npdf_value *dict = npdf_value_stream_dict_const(&v);
    const npdf_value *type = dict ? npdf_value_dict_get_const(dict, "Type") : NULL;
    if (type && type->kind == NPDF_VALUE_NAME) {
      if (strcmp(npdf_name_cstr(type), "XRef") == 0) npdf_q64_push(&s->trailers, body);
      if (strcmp(npdf_name_cstr(type), "ObjStm") == 0 &&
          npdf_q64_push(&s->packs, key >> 32))
        npdf_q64_push(&s->packs, body);
    }
  }
  npdf_value_destroy(&v);
  return end;
}

/* Find all objects and trailers of the file. The last of equal ones counts. */
static void npdf_scan_file(npdf_document *doc, npdf_scan *s) {
  const uint8_t *__bidi_indexable d = npdf_doc_data(doc);
  const size_t size = doc->data_size;
  uint64_t key = 0; /* the object that is open, if any */
  size_t body = 0;
  int looked = 0; /* at its stream */
  for (size_t at = 0; at < size;) {
    const uint8_t c = d[at];
    if (c >= '0' && c <= '9') {
      uint64_t found = 0;
      const size_t next = npdf_scan_header(d, size, at, &found);
      if (next) {
        if (key) npdf_imap_set(&s->direct, key, body, 0);
        key = found;
        body = at = next;
        looked = 0;
      } else {
        while (at < size && d[at] >= '0' && d[at] <= '9') ++at;
      }
    } else if (c == 'e' && npdf_scan_word(d, size, at, "endobj")) {
      if (key) npdf_imap_set(&s->direct, key, body, 0);
      key = 0;
      at += 6;
    } else if (c == 'e' && npdf_scan_word(d, size, at, "endstream")) {
      at += 9;
    } else if (c == 's' && key && !looked && npdf_scan_word(d, size, at, "stream")) {
      looked = 1;
      at = npdf_scan_stream(doc, s, key, body, at + 6);
      d = npdf_doc_data(doc); /* the call may have changed doc state */
    } else if (c == '/' && key && npdf_scan_word(d, size, at, "/Catalog")) {
      npdf_q64_push(&s->catalogs, key >> 32);
      at += 8;
    } else if (c == '/' && key && npdf_scan_page(d, size, at)) {
      npdf_scan_note_page(s, key >> 32, body, 0);
      at += 5;
    } else if (c == 't' && npdf_scan_word(d, size, at, "trailer")) {
      at = npdf_scan_space(d, size, at + 7);
      npdf_q64_push(&s->trailers, at);
    } else {
      ++at;
    }
  }
  /* One that is cut off is better than nothing, but not than an older one. */
  if (key && !npdf_imap_contains(&s->direct, key)) npdf_imap_set(&s->direct, key, body, 0);
}

/* Entries that belong to an xref section rather than to the document. */
static int npdf_is_section_key(const char *__null_terminated k) {
  return strcmp(k, "Prev") == 0 || strcmp(k, "XRefStm") == 0 || strcmp(k, "Length") == 0 ||
         strcmp(k, "Filter") == 0 || strcmp(k, "DecodeParms") == 0 || strcmp(k, "W") == 0 ||
         strcmp(k, "Index") == 0 || strcmp(k, "Type") == 0;
}

/* Merge the trailers that were found; later ones replace what earlier ones say. */
__unsafe static void npdf_repair_trailer(npdf_document *doc, npdf_scan *s) {
  npdf_value merged;
  npdf_value_init(&merged);
  npdf_value_set_dict(&merged);
  while (!npdf_q64_empty(&s->trailers)) {
    npdf_parser p;
    npdf_parser_init(&p, npdf_doc_data(doc), doc->data_size);
    p.borrow_stream_data = 1;
    p.pos = (size_t)npdf_q64_pop(&s->trailers);
    npdf_value v;
    npdf_value_init(&v);
    const npdf_value *dict = NULL;
    if (npdf_parse_object(&p, &v))
      dict = v.kind == NPDF_VALUE_STREAM ? npdf_value_stream_dict_const(&v) : &v;
    if (dict && dict->kind == NPDF_VALUE_DICT) {
      const size_t count = npdf_value_dict_length(dict);
      const npdf_dict_entry *__bidi_indexable entries = dict->dict.entries;
      if (entries)
        for (size_t i = 0; i < count; ++i) {
          const char *__null_terminated k = entries[i].key;
          const npdf_value *value = &entries[i].value;
          if (!k || npdf_is_section_key(k)) continue;
          if (strcmp(k, "Root") == 0 &&
              (value->kind != NPDF_VALUE_REFERENCE || value->ref.object_number == 0))
            continue;
          npdf_value copy;
          npdf_value_init(&copy);
          if (npdf_value_copy(&copy, value)) npdf_value_dict_set(&merged, k, &copy);
          npdf_value_destroy(&copy); /* no-op once moved */
        }
    }
    npdf_value_destroy(&v);
  }
  npdf_update_trailer(doc, &merged);
  npdf_value_destroy(&merged);
}

/* Drop all that is known about objects and the trailer. */
__unsafe static void npdf_forget_objects(npdf_document *doc) {
  npdf_value *__bidi_indexable cached = doc->cached_values;
  for (size_t i = 0; i < doc->cached_count; ++i) npdf_value_destroy(&cached[i]);
  doc->cached_count = 0;
  npdf_osc_entry *__bidi_indexable packs = doc->osc_entries;
  for (size_t i = 0; i < doc->osc_count; ++i) {
    free(packs[i].data);
    packs[i].data = NULL;
    packs[i].size = 0;
    packs[i].stream_num = 0;
  }
  doc->osc_count = doc->osc_order_count = 0;
  npdf_imap_destroy(&doc->object_cache);
  npdf_imap_destroy(&doc->object_stream_cache);
  npdf_imap_destroy(&doc->object_offsets);
  npdf_imap_destroy(&doc->object_stream_entries);
  npdf_value_destroy(&doc->trailer);
  npdf_value_init(&doc->trailer);
  doc->size = doc->root = doc->info = doc->encrypt = doc->prev = 0;
}

/* Take over the objects that stand by themselves. Unless `all`, only what the xref
 * sections tell wrong or not at all. */
static void npdf_repair_objects(npdf_document *doc, npdf_scan *s, int all) {
  uint32_t last = 0;
  size_t slot = 0;
  for (int more = npdf_imap_first(&s->direct, &slot); more;
       ++slot, more = npdf_imap_next(&s->direct, &slot)) {
    const npdf_imap_entry *e = npdf_imap_entry_at(&s->direct, slot);
    if (!e) continue;
    const npdf_imap_entry *known = npdf_imap_get(&doc->object_offsets, e->key);
    if (!all && ((known && known->v1 != NPDF_OFFSET_VOID) ||
                 npdf_imap_contains(&doc->object_stream_entries, e->key >> 32 << 32)))
      continue;
    npdf_imap_set(&doc->object_offsets, e->key, e->v0, 0);
    if ((uint32_t)(e->key >> 32) > last) last = (uint32_t)(e->key >> 32);
  }
  if (all || !doc->root) npdf_repair_trailer(doc, s);
  if (last < UINT32_MAX && doc->size <= last) doc->size = last + 1;
}

/* The same for the objects in object stream `number`, whose body is at `offset`.
 * Returns the size of its contents. */
__unsafe static size_t npdf_repair_pack(npdf_document *doc, npdf_scan *s, uint32_t number,
                                        uint64_t offset, int all) {
  const npdf_imap_entry *self = npdf_imap_get(&s->direct, (uint64_t)number << 32);
  if (!self || self->v0 != offset) return 0; /* there is a newer one */
  npdf_resolved_object o;
  npdf_document_load_object(doc, number, 0, &o);
  const npdf_value *dict =
      o.success && o.value.kind == NPDF_VALUE_STREAM ? npdf_value_stream_dict_const(&o.value) : NULL;
  const npdf_value *n = dict ? npdf_value_dict_get_const(dict, "N") : NULL;
  const npdf_value *first = dict ? npdf_value_dict_get_const(dict, "First") : NULL;
  npdf_osc_out out = {0};
  if (!n || !first || n->kind != NPDF_VALUE_NUMBER || first->kind != NPDF_VALUE_NUMBER ||
      npdf_value_as_integer(n) <= 0 || npdf_value_as_integer(first) <= 0 ||
      !npdf_osc_get(doc, number, &o.value, &out)) {
    npdf_resolved_object_destroy(&o);
    return 0;
  }
  const uint8_t *__bidi_indexable d = npdf_stream_bytes(out.data, out.size);
  const size_t count = (size_t)npdf_value_as_integer(n);
  size_t limit = (size_t)npdf_value_as_integer(first);
  if (limit > out.size) limit = out.size;
  int catalog = 0;
  for (size_t i = limit; d && i < out.size && !catalog; ++i)
    catalog = d[i] == '/' && npdf_scan_word(d, out.size, i, "/Catalog");
  size_t at = 0, from = limit; /* the header; where to look for pages */
  uint64_t last = 0;
  for (size_t i = 0; d && i < count; ++i) {
    uint64_t id = 0, skipped = 0;
    at = npdf_scan_number(d, limit, npdf_scan_space(d, limit, at), &id);
    if (at) at = npdf_scan_number(d, limit, npdf_scan_space(d, limit, at), &skipped);
    if (!at) break;
    if (skipped >= out.size - limit) break; /* cut off */
    int page = 0;
    for (; from < limit + (size_t)skipped; ++from) page |= npdf_scan_page(d, out.size, from);
    if (page && last) npdf_scan_note_page(s, last, (size_t)offset, i - 1);
    last = id;
    if (id == 0 || id >= UINT32_MAX) continue;
    const uint64_t key = id << 32;
    const npdf_imap_entry *alone = npdf_imap_get(&s->direct, key);
    if (alone && alone->v0 > offset) continue;
    const npdf_imap_entry *known = npdf_imap_get(&doc->object_offsets, key);
    if (!all && ((known && known->v1 != NPDF_OFFSET_VOID) || npdf_imap_contains(&doc->object_stream_entries, key)))
      continue;
    npdf_imap_set(&doc->object_stream_entries, key, number, i);
    if (known) npdf_imap_set(&doc->object_offsets, key, 0, NPDF_OFFSET_VOID);
    if (doc->size <= id) doc->size = (uint32_t)id + 1;
    if (catalog) npdf_q64_push(&s->catalogs, id); /* any of them */
  }
  int page = 0;
  for (; d && from < out.size; ++from) page |= npdf_scan_page(d, out.size, from);
  if (page && last) npdf_scan_note_page(s, last, (size_t)offset, count);
  npdf_resolved_object_destroy(&o);
  return out.size;
}

static void npdf_repair_packs(npdf_document *doc, npdf_scan *s, int all) {
  size_t decoded = 0;
  while (!npdf_q64_empty(&s->packs) && decoded < NPDF_REPAIR_MAX_DECODED) {
    const uint32_t number = (uint32_t)npdf_q64_pop(&s->packs);
    decoded += npdf_repair_pack(doc, s, number, npdf_q64_pop(&s->packs), all);
  }
}

static int npdf_has_pages(npdf_document *doc) {
  npdf_value pages;
  npdf_value_init(&pages);
  const int ok = npdf_document_get_pages(doc, &pages);
  npdf_value_destroy(&pages);
  return ok;
}

static int npdf_is_type(const npdf_value *_Nullable v, const char *__null_terminated name) {
  const npdf_value *type = v && v->kind == NPDF_VALUE_DICT ? npdf_value_dict_get_const(v, "Type") : NULL;
  return type && type->kind == NPDF_VALUE_NAME && strcmp(npdf_name_cstr(type), name) == 0;
}

/* Load object `number` if it is a dictionary. The caller destroys `out` in any case. */
static int npdf_load_dict(npdf_document *doc, uint32_t number, npdf_resolved_object *out) {
  npdf_document_load_object(doc, number, 0, out);
  return out->success && out->value.kind == NPDF_VALUE_DICT;
}

/* The number of the object that entry `key` of `v` refers to, or 0. */
static uint32_t npdf_ref_number(const npdf_value *v, const char *__null_terminated _Noescape key) {
  const npdf_value *ref = npdf_value_dict_get_const(v, key);
  return ref && ref->kind == NPDF_VALUE_REFERENCE ? ref->ref.object_number : 0;
}

/* Get what entry `key` of the dictionary that is object `number` refers to, 0 for
 * nothing. Returns 0 if there is no such object. */
static int npdf_load_ref(npdf_document *doc, uint32_t number, const char *__null_terminated _Noescape key,
                         uint32_t *ref) {
  npdf_resolved_object o;
  const int ok = npdf_load_dict(doc, number, &o);
  *ref = ok ? npdf_ref_number(&o.value, key) : 0;
  npdf_resolved_object_destroy(&o);
  return ok;
}

static int npdf_is_page(npdf_document *doc, uint32_t number) {
  npdf_resolved_object o;
  const int ok = npdf_load_dict(doc, number, &o) && npdf_is_type(&o.value, "Page");
  npdf_resolved_object_destroy(&o);
  return ok;
}

/* Look for a catalog that no trailer mentions: the last one that has pages, or else
 * the last one if the trailer names none that is there. */
static void npdf_repair_root(npdf_document *doc, npdf_scan *s) {
  uint32_t pages_of = 0;
  uint32_t best = npdf_load_ref(doc, doc->root, "Pages", &pages_of) ? doc->root : 0;
  const int none = best == 0;
  int found = 0;
  for (int tries = 0; tries < NPDF_REPAIR_MAX_ROOTS && !npdf_q64_empty(&s->catalogs); ++tries) {
    const uint32_t number = (uint32_t)npdf_q64_pop(&s->catalogs);
    npdf_resolved_object o;
    npdf_document_load_object(doc, number, 0, &o);
    const npdf_value *type = o.success && o.value.kind == NPDF_VALUE_DICT
                                 ? npdf_value_dict_get_const(&o.value, "Type")
                                 : NULL;
    if (type && type->kind == NPDF_VALUE_NAME && strcmp(npdf_name_cstr(type), "Catalog") == 0) {
      doc->root = number;
      const int pages = npdf_has_pages(doc);
      if (pages || (none && !found)) best = number;
      found |= pages;
    }
    npdf_resolved_object_destroy(&o);
  }
  doc->root = best;
}

/* ---- pages of a file that has lost a part of its page tree ---- */

#define NPDF_TREE_MAX_DEPTH 32

static void npdf_sort_keys(uint64_t *__counted_by(n) keys, size_t n);

typedef struct {
  npdf_imap seen;     /* objects in the tree -> whether it is lost */
  npdf_q64 lost;      /* those that are, in order */
  npdf_imap placed;   /* objects that got a place */
  npdf_imap above;    /* number of a node -> its parent or 0, and whether it is there */
  npdf_imap index;    /* number of a node to be made -> index in `nodes` */
  npdf_value nodes;   /* array of their kids; object_number is the node's, 0 for the root */
} npdf_tree;

/* Go through what is left of the tree below object `number`. */
typedef struct {
  uint32_t number;
  int depth;
} npdf_mark_task;

__unsafe static void npdf_tree_mark(npdf_document *doc, npdf_tree *t, uint32_t number, int depth) {
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  npdf_mark_task *first = (npdf_mark_task *)malloc(sizeof(*first));
  if (!first) {
    npdf_worklist_destroy(&stack);
    return;
  }
  first->number = number;
  first->depth = depth;
  if (!npdf_worklist_push(&stack, (uintptr_t)first)) {
    free(first);
    npdf_worklist_destroy(&stack);
    return;
  }
  while (stack.count) {
    npdf_mark_task *task =
        __unsafe_forge_single(npdf_mark_task *, (void *)npdf_worklist_pop(&stack));
    uint32_t cur = task->number;
    int dep = task->depth;
    free(task);
    npdf_resolved_object o;
    const int ok = npdf_load_dict(doc, cur, &o);
    if (!npdf_imap_contains(&t->seen, cur)) {
      npdf_imap_set(&t->seen, cur, !ok, 0);
      if (!ok) npdf_q64_push(&t->lost, cur);
    }
    const npdf_value *kids =
        ok && !npdf_is_type(&o.value, "Page") ? npdf_value_dict_get_const(&o.value, "Kids") : NULL;
    if (kids && kids->kind == NPDF_VALUE_ARRAY && dep < NPDF_TREE_MAX_DEPTH) {
      const size_t n = npdf_value_array_length(kids);
      for (size_t i = n; i > 0; --i) {
        const npdf_value *kid = npdf_value_array_get_const(kids, i - 1);
        if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
        if (npdf_imap_contains(&t->seen, kid->ref.object_number)) continue;
        npdf_mark_task *next = (npdf_mark_task *)malloc(sizeof(*next));
        if (!next) continue;
        next->number = kid->ref.object_number;
        next->depth = dep + 1;
        if (!npdf_worklist_push(&stack, (uintptr_t)next)) free(next);
      }
    }
    npdf_resolved_object_destroy(&o);
  }
  npdf_worklist_destroy(&stack);
}

/* Add `kid` to the node at `index`. */
static int npdf_tree_add(npdf_tree *t, size_t index, uint32_t kid) {
  npdf_value *node = npdf_value_array_get(&t->nodes, index);
  if (!node) return 0;
  npdf_value ref;
  npdf_value_init(&ref);
  npdf_value_set_reference(&ref, kid, 0);
  const int ok = npdf_value_array_push(node, &ref);
  npdf_value_destroy(&ref);
  return ok;
}

/* Start a node to be made. */
static int npdf_tree_node(npdf_tree *t, uint32_t number) {
  npdf_value kids;
  npdf_value_init(&kids);
  npdf_value_set_array(&kids);
  kids.object_number = number;
  const size_t index = npdf_value_array_length(&t->nodes);
  const int ok = npdf_value_array_push(&t->nodes, &kids) && npdf_imap_set(&t->index, number, index, 0);
  npdf_value_destroy(&kids);
  return ok;
}

/* Find a place for a page: with the others of its nearest lost ancestor. One whose
 * ancestors are all there but don't mention it was deleted. `top` is the lost root of
 * the tree, or 0. */
static void npdf_tree_place(npdf_document *doc, npdf_tree *t, uint32_t page, uint32_t top) {
  if (!npdf_is_page(doc, page)) return;
  uint32_t number = page, parent = 0;
  npdf_load_ref(doc, page, "Parent", &parent);
  int lost = 0;
  for (int depth = 0; parent && !lost; ++depth) {
    if (depth >= NPDF_TREE_MAX_DEPTH) return;
    const npdf_imap_entry *seen = npdf_imap_get(&t->seen, parent);
    if (seen && !seen->v0) return;
    const npdf_imap_entry *known = npdf_imap_get(&t->above, parent);
    if (!known) {
      uint32_t above = 0;
      const int there = npdf_load_ref(doc, parent, "Parent", &above);
      npdf_imap_set(&t->above, parent, above, there);
      known = npdf_imap_get(&t->above, parent);
    }
    lost = seen || !known || !known->v1;
    if (!lost && known) {
      number = parent;
      parent = (uint32_t)known->v0;
    }
  }
  if (npdf_imap_contains(&t->placed, number)) return;
  npdf_imap_set(&t->placed, number, 1, 0);
  if (!lost || parent == top) {
    npdf_tree_add(t, 0, number);
    return;
  }
  const npdf_imap_entry *node = npdf_imap_get(&t->index, parent);
  if (!node) {
    if (!npdf_tree_node(t, parent)) return;
    if (!npdf_imap_contains(&t->seen, parent)) npdf_tree_add(t, 0, parent);
    node = npdf_imap_get(&t->index, parent);
  }
  if (node) npdf_tree_add(t, (size_t)node->v0, number);
}

/* Make the counts below object `number` right and drop kids that are not there.
 * Returns the number of pages. */
typedef struct {
  npdf_resolved_object o;
  npdf_value kept;
  uint32_t number;
  uint32_t pages;
  size_t i;
  size_t n;
  int depth;
  int phase;
  int ok;
  int leaf;
} npdf_tidy_frame;

static uint32_t npdf_tree_tidy(npdf_document *doc, npdf_imap *seen, uint32_t number, int depth) {
  npdf_tidy_frame *frames =
      (npdf_tidy_frame *)calloc((size_t)NPDF_TREE_MAX_DEPTH + 2, sizeof(*frames));
  if (!frames) return 0;
  size_t nf = 0;
  uint32_t result = 0;
  int have_result = 0;
  frames[nf].number = number;
  frames[nf].depth = depth;
  frames[nf].phase = 0;
  nf++;
  while (nf > 0) {
    npdf_tidy_frame *f = &frames[nf - 1];
    if (have_result) {
      have_result = 0;
      uint32_t below = result;
      if (below) {
        f->pages += below;
        const npdf_value *kids_v = npdf_value_dict_get_const(&f->o.value, "Kids");
        const npdf_value *kid =
            kids_v ? npdf_value_array_get_const(kids_v, f->i - 1) : NULL;
        if (kid && kid->kind == NPDF_VALUE_REFERENCE) {
          npdf_value ref;
          npdf_value_init(&ref);
          npdf_value_set_reference(&ref, kid->ref.object_number, kid->ref.generation);
          npdf_value_array_push(&f->kept, &ref);
          npdf_value_destroy(&ref);
        }
      }
      continue;
    }
    if (f->phase == 0) {
      npdf_imap_set(seen, f->number, 0, 0);
      f->ok = npdf_load_dict(doc, f->number, &f->o);
      f->pages = 0;
      f->leaf = 0;
      npdf_value_init(&f->kept);
      const npdf_value *kids_v =
          f->ok ? npdf_value_dict_get_const(&f->o.value, "Kids") : NULL;
      if (f->ok && npdf_is_type(&f->o.value, "Page")) {
        f->leaf = 1;
        f->pages = 1;
        f->phase = 2;
      } else if (kids_v && kids_v->kind == NPDF_VALUE_ARRAY &&
                 f->depth < NPDF_TREE_MAX_DEPTH) {
        f->n = npdf_value_array_length(kids_v);
        npdf_value_set_array(&f->kept);
        f->i = 0;
        f->phase = 1;
      } else {
        f->phase = 2;
      }
    }
    if (f->phase == 1) {
      int pushed = 0;
      while (f->i < f->n) {
        const npdf_value *kids_v = npdf_value_dict_get_const(&f->o.value, "Kids");
        const npdf_value *kid =
            kids_v ? npdf_value_array_get_const(kids_v, f->i) : NULL;
        f->i++;
        if (!kid || kid->kind != NPDF_VALUE_REFERENCE ||
            npdf_imap_contains(seen, kid->ref.object_number))
          continue;
        if (nf >= (size_t)NPDF_TREE_MAX_DEPTH + 2) break;
        uint32_t kid_number = kid->ref.object_number;
        int kid_depth = f->depth + 1;
        npdf_tidy_frame *child = &frames[nf++];
        child->o.success = 0;
        npdf_value_init(&child->o.value);
        child->o.error = NULL;
        npdf_value_init(&child->kept);
        child->pages = 0;
        child->i = 0;
        child->n = 0;
        child->ok = 0;
        child->leaf = 0;
        child->number = kid_number;
        child->depth = kid_depth;
        child->phase = 0;
        pushed = 1;
        break;
      }
      if (pushed) continue;
      f = &frames[nf - 1];
      f->phase = 2;
    }
    if (f->phase == 2) {
      const npdf_value *kids_v =
          f->ok ? npdf_value_dict_get_const(&f->o.value, "Kids") : NULL;
      if (!f->leaf && f->ok && kids_v && kids_v->kind == NPDF_VALUE_ARRAY) {
        const npdf_value *said = npdf_value_dict_get_const(&f->o.value, "Count");
        if (npdf_value_array_length(&f->kept) != f->n || !said ||
            said->kind != NPDF_VALUE_NUMBER ||
            npdf_value_as_integer(said) != (int64_t)f->pages) {
          npdf_value count;
          npdf_value_init(&count);
          npdf_value_set_integer(&count, f->pages);
          if (npdf_value_dict_set(&f->o.value, "Kids", &f->kept) &&
              npdf_value_dict_set(&f->o.value, "Count", &count))
            npdf_put_object(doc, (uint64_t)f->number << 32, &f->o.value);
          npdf_value_destroy(&count);
        }
      }
      npdf_value_destroy(&f->kept);
      result = f->pages;
      npdf_resolved_object_destroy(&f->o);
      nf--;
      have_result = 1;
    }
  }
  free(frames);
  return result;
}

/* Keep a dictionary of that type as object `number`, with one more entry. */
static void npdf_put_typed(npdf_document *doc, uint32_t number, const char *__null_terminated type,
                           const char *__null_terminated _Noescape key, npdf_value *value) {
  npdf_value v, name;
  npdf_value_init(&v);
  npdf_value_init(&name);
  npdf_value_set_dict(&v);
  if (npdf_value_set_name(&name, type) && npdf_value_dict_set(&v, "Type", &name) &&
      npdf_value_dict_set(&v, key, value)) {
    v.object_number = number;
    npdf_put_object(doc, (uint64_t)number << 32, &v);
  }
  npdf_value_destroy(&name);
  npdf_value_destroy(&v);
}

/* Two object numbers that are free, from the returned one on, or 0. */
static uint32_t npdf_free_numbers(npdf_document *doc) {
  uint64_t last = doc->size;
  size_t slot = 0;
  for (int more = npdf_imap_first(&doc->object_offsets, &slot); more;
       ++slot, more = npdf_imap_next(&doc->object_offsets, &slot)) {
    const npdf_imap_entry *e = npdf_imap_entry_at(&doc->object_offsets, slot);
    if (e && e->key >> 32 > last) last = e->key >> 32;
  }
  slot = 0;
  for (int more = npdf_imap_first(&doc->object_stream_entries, &slot); more;
       ++slot, more = npdf_imap_next(&doc->object_stream_entries, &slot)) {
    const npdf_imap_entry *e = npdf_imap_entry_at(&doc->object_stream_entries, slot);
    if (e && e->key >> 32 > last) last = e->key >> 32;
  }
  if (last > UINT32_MAX - 4) return 0;
  doc->size = (uint32_t)last + 3;
  return (uint32_t)last + 1;
}

/* Make the nodes for the pages that were found in the order of `places`. */
static void npdf_tree_build(npdf_document *doc, npdf_tree *t, const npdf_imap *numbers,
                            const uint64_t *__counted_by(n) places, size_t n) {
  uint32_t top = 0;
  const int catalog = npdf_load_ref(doc, doc->root, "Pages", &top) && top;
  if (catalog) {
    npdf_tree_mark(doc, t, top, 0);
    if (npdf_q64_empty(&t->lost)) return; /* it is complete */
  }
  const npdf_imap_entry *seen = npdf_imap_get(&t->seen, top);
  const int rooted = catalog && seen && !seen->v0;
  if (!npdf_tree_node(t, 0)) return;
  for (size_t i = 0; i < n; ++i) {
    const npdf_imap_entry *e = npdf_imap_get(numbers, places[i]);
    if (e && !npdf_imap_contains(&t->seen, e->v0)) npdf_tree_place(doc, t, (uint32_t)e->v0, rooted ? 0 : top);
  }
  const npdf_value *loose = npdf_value_array_get_const(&t->nodes, 0);
  if (rooted) {
    /* What is known to be in the tree has its place. For the rest take that of a node
     * nothing is known about. */
    top = 0;
    while (!top && !npdf_q64_empty(&t->lost)) {
      const uint32_t number = (uint32_t)npdf_q64_pop(&t->lost);
      if (!npdf_imap_contains(&t->index, number)) top = number;
    }
  } else if (!loose || npdf_value_array_length(loose) == 0) {
    return; /* no page at all */
  } else if (!catalog) {
    top = npdf_free_numbers(doc);
    if (!top) return;
    npdf_value ref;
    npdf_value_init(&ref);
    npdf_value_set_reference(&ref, top, 0);
    npdf_put_typed(doc, top + 1, "Catalog", "Pages", &ref);
    npdf_value_destroy(&ref);
    doc->root = top + 1;
  }
  const size_t nodes = npdf_value_array_length(&t->nodes);
  for (size_t i = 0; i < nodes; ++i) {
    npdf_value *kids = npdf_value_array_get(&t->nodes, i);
    const uint32_t number = !kids ? 0 : i ? kids->object_number : top;
    if (kids && number && npdf_value_array_length(kids)) npdf_put_typed(doc, number, "Pages", "Kids", kids);
  }
  if (npdf_load_ref(doc, doc->root, "Pages", &top)) {
    npdf_imap tidy = {0};
    npdf_tree_tidy(doc, &tidy, top, 0);
    npdf_imap_destroy(&tidy);
  }
}

/* Give the pages that are not in the tree, because a part of it is lost, a place in it.
 * What is missing is made: nodes, their root and the catalog. */
static void npdf_repair_pages(npdf_document *doc, npdf_scan *s) {
  const size_t most = npdf_imap_count(&s->pages);
  if (!most) return;
  uint64_t *places = (uint64_t *)calloc(most, sizeof(uint64_t));
  if (!places) return;
  npdf_imap numbers = {0}; /* place -> number */
  size_t n = 0, slot = 0;
  for (int more = npdf_imap_first(&s->pages, &slot); more && n < most;
       ++slot, more = npdf_imap_next(&s->pages, &slot)) {
    const npdf_imap_entry *e = npdf_imap_entry_at(&s->pages, slot);
    if (e && npdf_imap_set(&numbers, e->v0, e->key, 0)) places[n++] = e->v0;
  }
  npdf_sort_keys(places, n);
  npdf_tree t = {0};
  npdf_value_init(&t.nodes);
  npdf_value_set_array(&t.nodes);
  npdf_tree_build(doc, &t, &numbers, places, n);
  npdf_value_destroy(&t.nodes);
  npdf_imap_destroy(&t.index);
  npdf_imap_destroy(&t.above);
  npdf_imap_destroy(&t.placed);
  npdf_q64_destroy(&t.lost);
  npdf_imap_destroy(&t.seen);
  npdf_imap_destroy(&numbers);
  free(places);
}

/* Complete the index from the file if it is `partial`, or make it anew in a repaired
 * document, and get ready to decrypt. */
static void npdf_open_objects(npdf_document *doc, int partial,
                              const char *__null_terminated password,
                              const npdf_security *_Nullable known) {
  const int scan = partial || doc->repaired;
  npdf_scan found = {0};
  if (doc->repaired) npdf_forget_objects(doc);
  if (scan) {
    doc->scanned = 1;
    npdf_scan_file(doc, &found);
    npdf_repair_objects(doc, &found, doc->repaired);
  }
  /* Initialize into a stack copy first: npdf_security_init resolves objects
   * (mutating doc caches), and passing &doc->security alongside doc trips
   * the same-owner rule. npdf_security holds no pointers, so the copy is
   * a plain data move. */
  npdf_security sec_init;
  if (known && npdf_document_has_encryption(doc))
    sec_init = *known;
  else
    npdf_security_init(&sec_init, doc, password);
  doc->security = sec_init;
  if (scan && !npdf_document_is_encrypted(doc)) {
    npdf_repair_packs(doc, &found, doc->repaired);
    if (doc->repaired && !npdf_has_pages(doc)) npdf_repair_root(doc, &found);
    if (doc->repaired) npdf_repair_pages(doc, &found);
  }
  npdf_scan_destroy(&found);
}

int npdf_document_open_secured(const uint8_t *__counted_by(size) data, size_t size,
                               const char *__null_terminated password,
                               const npdf_security *_Nullable known,
                               npdf_document_out *out) {
  if (!out) {
    return 0;
  }
  /* Defensive: the caller is expected to pass a zeroed out-param, but make
   * sure we never overwrite a (misused) owning value without releasing it. */
  if (out->doc) {
    npdf_document_close(_Take(out->doc));
  }

  npdf_document *doc = (npdf_document *)calloc(1, sizeof(npdf_document));
  if (!doc) {
    return 0;
  }
  doc->last_error_kind = NPDF_ERROR_NONE;
  doc->flate_context = npdf_flate_context_create();
  npdf_value_init(&doc->trailer);

  {
    npdf_osc_entry *_Nullable _Owned entries =
        calloc(NPDF_OBJECT_STREAM_CACHE_CAPACITY, sizeof(npdf_osc_entry));
    size_t *_Nullable _Owned order = calloc(NPDF_OBJECT_STREAM_CACHE_CAPACITY, sizeof(size_t));
    doc->osc_capacity = NPDF_OBJECT_STREAM_CACHE_CAPACITY;
    doc->osc_entries = entries;
    doc->osc_order = order;
  }
  if (!doc->osc_entries || !doc->osc_order) {
    npdf_document_close(doc);
    return 0;
  }

  if (!npdf_open_parse_header(data, size, doc)) {
    npdf_document_close(doc);
    return 0;
  }

  const int usable = npdf_build_object_offset_cache(doc);
  doc->xref_built = 1;
  if (!usable) doc->repaired = 1;
  npdf_open_objects(doc, usable && doc->xref_damaged, password, known);
  if (!doc->repaired && !npdf_document_is_encrypted(doc) && !npdf_has_pages(doc)) {
    doc->repaired = 1;
    npdf_open_objects(doc, 0, password, known);
  }
  if (npdf_document_xref_count(doc) == 0) {
    npdf_document_close(doc);
    return 0;
  }

  out->doc = doc;
  return 1;
}

__unsafe void npdf_document_close(npdf_document *_Owned doc) {
  if (!doc) {
    return;
  }
  {
    npdf_value *__bidi_indexable cv = doc->cached_values;
    for (size_t i = 0; i < doc->cached_count; ++i) {
      npdf_value_destroy(&cv[i]);
    }
  }
  free(doc->cached_values);
  {
    npdf_osc_entry *__bidi_indexable oe = doc->osc_entries;
    for (size_t i = 0; i < doc->osc_count; ++i) {
      free(oe[i].data);
    }
  }
  free(doc->osc_entries);
  free(doc->osc_order);
  npdf_value_destroy(&doc->trailer);
  {
    npdf_outline_item *__bidi_indexable oi = doc->outline_items;
    for (uint32_t i = 0; i < doc->outline_count; ++i) {
      npdf_outline_item_destroy(&oi[i]);
    }
  }
  free(doc->outline_items);
  for (size_t i = 0; doc->layers && i < doc->layer_total; ++i) {
    npdf_layer *_Owned _Nullable layer = _Take(doc->layers[i]);
    if (!layer) continue;
    free(_Take(layer->heading));
    free(layer);
  }
  free(_Take(doc->layers));
  npdf_imap_destroy(&doc->layer_index);
  free(doc->page_obj_numbers);
  free(_Take(doc->page_refs));
  for (size_t i = 0; doc->page_nodes && i < doc->page_node_count; ++i)
    npdf_value_destroy(&doc->page_nodes[i]);
  free(_Take(doc->page_nodes));
  {
    npdf_named_destination *__bidi_indexable nd = doc->named_dests;
    for (uint32_t i = 0; i < doc->named_dest_count; ++i) {
      npdf_named_destination_destroy(&nd[i]);
    }
  }
  free(doc->named_dests);
  npdf_imap_destroy(&doc->named_dest_pages);
  {
    npdf_page_label *__bidi_indexable pl = doc->page_labels;
    for (uint32_t i = 0; i < doc->page_label_count; ++i) {
      npdf_page_label_destroy(&pl[i]);
    }
  }
  free(doc->page_labels);
  npdf_imap_destroy(&doc->object_offsets);
  npdf_imap_destroy(&doc->object_stream_entries);
  npdf_imap_destroy(&doc->object_cache);
  npdf_imap_destroy(&doc->object_stream_cache);
  npdf_flate_context_destroy(doc->flate_context);
  npdf_fallback_fonts_destroy(doc->fallback_fonts);
  while (doc->color_profiles) {
    npdf_known_profile *_Owned known = _Take(doc->color_profiles);
    doc->color_profiles = _Take(known->next);
    npdf_color_profile_destroy(_Take(known->profile));
    free(known);
  }
  free(doc);
}

const npdf_color_profile *_Nullable _Unchecked npdf_document_color_profile(
    npdf_document *doc, const npdf_value *stream, int components) {
  const uint32_t number = stream->object_number;
  for (const npdf_known_profile *_Nullable known = doc->color_profiles; known; known = known->next)
    if (number && known->number == number && known->components == components) return known->profile;
  npdf_known_profile *_Owned _Nullable known = calloc(1, sizeof(npdf_known_profile));
  if (!known) return NULL;
  npdf_decoded_stream d;
  if (npdf_document_decode_stream(doc, stream, number, stream->generation, &d) && d.data)
    known->profile = npdf_color_profile_load(npdf_bytes_view(d.data, d.size), d.size, components);
  npdf_decoded_stream_destroy(&d);
  known->number = number;
  known->components = components;
  known->next = _Take(doc->color_profiles);
  const npdf_color_profile *_Nullable _Unchecked found = known->profile;
  doc->color_profiles = known;
  return found;
}

void npdf_document_hide_annotations(npdf_document *doc, unsigned kinds) {
  doc->hidden_annotations = kinds;
}

unsigned npdf_document_hidden_annotations(const npdf_document *doc) {
  return doc->hidden_annotations;
}

int npdf_document_version_major(const npdf_document *doc) {
  return doc->version_major;
}

int npdf_document_version_minor(const npdf_document *doc) {
  return doc->version_minor;
}

int npdf_document_is_repaired(const npdf_document *doc) {
  return doc->repaired ? 2 : doc->xref_damaged != 0;
}

int npdf_document_has_encryption(const npdf_document *doc) {
  if (doc->encrypt) return 1;
  if (doc->trailer.kind != NPDF_VALUE_DICT) return 0;
  const npdf_value *direct = npdf_value_dict_get_const(&doc->trailer, "Encrypt");
  return direct && direct->kind == NPDF_VALUE_DICT;
}

int npdf_document_is_encrypted(const npdf_document *doc) {
  /* A document is "encrypted" from the consumer's viewpoint when it requires
   * decryption that we cannot perform (no authenticated security handler). */
  if (!npdf_document_has_encryption(doc)) {
    return 0;
  }
  return !(doc->security.authenticated && doc->security.file_key_len > 0);
}

const npdf_security *npdf_document_security(const npdf_document *doc) { return &doc->security; }

uint32_t npdf_document_permissions(const npdf_document *doc) {
  if (!npdf_document_has_encryption(doc) ||
      (doc->security.authenticated && doc->security.owner))
    return UINT32_MAX;
  return doc->security.dict.permissions;
}

size_t npdf_document_file_size(const npdf_document *doc) { return doc->data_size; }

size_t npdf_document_size(const npdf_document *doc) { return doc->size; }

/* Shell sort: the keys are nearly in order as a rule. */
static void npdf_sort_keys(uint64_t *__counted_by(n) keys, size_t n) {
  for (size_t gap = n / 2; gap; gap = gap == 2 ? 1 : gap * 5 / 11)
    for (size_t i = gap; i < n; ++i) {
      uint64_t key = keys[i];
      size_t j = i;
      for (; j >= gap && keys[j - gap] > key; j -= gap) keys[j] = keys[j - gap];
      keys[j] = key;
    }
}

__unsafe int npdf_document_objects(npdf_document *doc, npdf_object_list *out) {
  if (!doc->xref_built) {
    if (!npdf_build_object_offset_cache(doc)) return 0;
    doc->xref_built = 1;
  }
  size_t cap = npdf_imap_count(&doc->object_offsets) +
               npdf_imap_count(&doc->object_stream_entries);
  uint64_t *keys = (uint64_t *)malloc((cap ? cap : 1) * sizeof(uint64_t));
  if (!keys) return 0;
  uint64_t *__bidi_indexable k = (uint64_t *)npdf_mut_bytes_view(
      keys, (cap ? cap : 1) * sizeof(uint64_t));
  size_t n = 0, slot = 0;
  for (int more = npdf_imap_first(&doc->object_offsets, &slot); more && n < cap;
       more = (++slot, npdf_imap_next(&doc->object_offsets, &slot))) {
    const npdf_imap_entry *e = npdf_imap_entry_at(&doc->object_offsets, slot);
    if (e && e->v1 != NPDF_OFFSET_FREED) k[n++] = e->key;
  }
  slot = 0;
  for (int more = npdf_imap_first(&doc->object_stream_entries, &slot); more && n < cap;
       more = (++slot, npdf_imap_next(&doc->object_stream_entries, &slot))) {
    uint64_t key = npdf_imap_entry_at(&doc->object_stream_entries, slot)->key;
    if (!npdf_imap_contains(&doc->object_offsets, key)) k[n++] = key;
  }
  npdf_sort_keys(k, n);
  free(out->keys);
  out->keys = keys;
  out->count = n;
  return 1;
}

int npdf_document_object_place(npdf_document *doc, uint64_t key, uint64_t place[2]) {
  const npdf_imap_entry *e = npdf_imap_get(&doc->object_offsets, key);
  if (e && e->v1) return 0;
  if (e) {
    place[0] = e->v0;
    place[1] = UINT64_MAX;
    return 1;
  }
  e = npdf_imap_get(&doc->object_stream_entries, key);
  if (!e) return 0;
  place[0] = e->v0;
  place[1] = e->v1;
  return 1;
}

size_t npdf_document_xref_count(const npdf_document *doc) {
  return npdf_imap_count(&doc->object_offsets) +
         npdf_imap_count(&doc->object_stream_entries);
}

uint32_t npdf_document_root_object(const npdf_document *doc) {
  return doc->root;
}

uint32_t npdf_document_info_object(const npdf_document *doc) {
  return doc->info;
}

uint32_t npdf_document_encrypt_object(const npdf_document *doc) {
  return doc->encrypt;
}

const npdf_value *_Nullable npdf_document_trailer(const npdf_document *doc) {
  if (doc->trailer.kind != NPDF_VALUE_DICT) {
    return NULL;
  }
  return &doc->trailer;
}

npdf_error_kind npdf_document_last_error_kind(const npdf_document *doc) {
  return doc->last_error_kind;
}

char *_Nullable _Owned __null_terminated npdf_document_last_error(const npdf_document *doc) {
  if (!doc->last_error[0]) {
    return NULL;
  }
  return npdf_strndup(doc->last_error, strlen(doc->last_error));
}

/* ------------------------------------------------------------------ */
/* page tree                                                           */
/* ------------------------------------------------------------------ */

__unsafe static int npdf_pages_walk(npdf_document *doc, npdf_value *node,
                           uint32_t want, uint32_t *cur, npdf_value *out,
                           int depth, npdf_imap *visited) {
  (void)depth;
  if (!node) return 0;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  npdf_worklist_init(&cleanup, (size_t)1 << 20);
  int found = 0;
  if (!npdf_worklist_push(&stack, (uintptr_t)node)) goto done;
  while (stack.count && !found) {
    const npdf_value *cur_node =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&stack));
    const npdf_value *type_v = npdf_value_dict_get_const(cur_node, "Type");
    if (type_v && type_v->kind == NPDF_VALUE_NAME &&
        strcmp(npdf_name_cstr(type_v), "Page") == 0) {
      if (*cur == want) {
        if (npdf_value_copy(out, cur_node)) found = 1;
      } else {
        (*cur)++;
      }
      continue;
    }
    const npdf_value *kids_v = npdf_value_dict_get_const(cur_node, "Kids");
    if (!kids_v || kids_v->kind != NPDF_VALUE_ARRAY) continue;
    size_t n = npdf_value_array_length(kids_v);
    for (size_t i = n; i > 0; --i) {
      const npdf_value *kid = npdf_value_array_get_const(kids_v, i - 1);
      if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
      if (npdf_imap_contains(visited, (uint64_t)kid->ref.object_number)) continue;
      if (!npdf_imap_set(visited, (uint64_t)kid->ref.object_number, 0, 0)) continue;
      npdf_resolved_object *ro =
          (npdf_resolved_object *)malloc(sizeof(npdf_resolved_object));
      if (!ro) continue;
      npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, ro);
      if (!ro->success || ro->value.kind != NPDF_VALUE_DICT) {
        npdf_resolved_object_destroy(ro);
        free(ro);
        continue;
      }
      static const char *const inherited[] = {"Resources", "MediaBox", "CropBox", "Rotate"};
      for (size_t k = 0; k < 4; ++k) {
        const npdf_value *v = npdf_value_dict_get_const(cur_node, inherited[k]);
        if (v && !npdf_value_dict_get_const(&ro->value, inherited[k])) {
          npdf_value copy;
          npdf_value_init(&copy);
          if (npdf_value_copy(&copy, v)) npdf_value_dict_set(&ro->value, inherited[k], &copy);
          npdf_value_destroy(&copy);
        }
      }
      if (!npdf_worklist_push(&cleanup, (uintptr_t)ro) ||
          !npdf_worklist_push(&stack, (uintptr_t)&ro->value)) {
        npdf_resolved_object_destroy(ro);
        free(ro);
      }
    }
  }
done:
  while (cleanup.count) {
    npdf_resolved_object *ro =
        __unsafe_forge_single(npdf_resolved_object *, (void *)npdf_worklist_pop(&cleanup));
    npdf_resolved_object_destroy(ro);
    free(ro);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&cleanup);
  return found;
}

int npdf_document_get_pages(npdf_document *doc, npdf_value *out_pages) {
  if (!doc || !out_pages) {
    return 0;
  }
  npdf_value_init(out_pages);
  uint32_t root_num = npdf_document_root_object(doc);
  if (root_num == 0) {
    return 0;
  }
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  if (!root.success || root.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  const npdf_value *pv = npdf_value_dict_get_const(&root.value, "Pages");
  if (!pv || pv->kind != NPDF_VALUE_REFERENCE) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  npdf_resolved_object pages;
  npdf_document_load_object(
      doc, pv->ref.object_number, pv->ref.generation, &pages);
  int ok = 0;
  if (pages.success && pages.value.kind == NPDF_VALUE_DICT) {
    npdf_value_move(out_pages, &pages.value);
    ok = 1;
  }
  npdf_resolved_object_destroy(&pages);
  npdf_resolved_object_destroy(&root);
  return ok;
}

static const char *const kInherited[] = {"Resources", "MediaBox", "CropBox", "Rotate"};

/* Copy the inheritable attributes `to` lacks. */
static void npdf_page_inherit(npdf_value *to, const npdf_value *from) {
  for (size_t k = 0; k < sizeof(kInherited) / sizeof(kInherited[0]); ++k) {
    const npdf_value *v = npdf_value_dict_get_const(from, kInherited[k]);
    if (!v || npdf_value_dict_get_const(to, kInherited[k])) continue;
    npdf_value copy;
    npdf_value_init(&copy);
    if (npdf_value_copy(&copy, v)) npdf_value_dict_set(to, kInherited[k], &copy);
    npdf_value_destroy(&copy);
  }
}

static int npdf_page_add_ref(npdf_document *doc, uint32_t number, uint16_t generation,
                             uint32_t node) {
  if (doc->page_ref_count >= doc->page_ref_cap) {
    size_t cap = doc->page_ref_cap ? doc->page_ref_cap * 2 : 64;
    npdf_page_ref *_Owned _Nullable refs = calloc(cap, sizeof(*refs));
    if (!refs) return 0;
    if (doc->page_refs) {
      for (size_t i = 0; i < doc->page_ref_count; ++i) refs[i] = doc->page_refs[i];
      free(_Take(doc->page_refs));
    }
    _Set(doc->page_refs, doc->page_ref_cap, _Take(refs), cap);
  }
  if (!doc->page_refs || doc->page_ref_count >= doc->page_ref_cap) return 0;
  npdf_page_ref *r = &doc->page_refs[doc->page_ref_count++];
  r->number = number;
  r->generation = generation;
  r->node = node;
  return 1;
}

/* Keep what the pages below `node` inherit; UINT32_MAX on failure. */
__unsafe static uint32_t npdf_page_add_node(npdf_document *doc, const npdf_value *node,
                                            uint32_t parent) {
  if (doc->page_node_count >= doc->page_node_cap) {
    size_t cap = doc->page_node_cap ? doc->page_node_cap * 2 : 16;
    npdf_value *nodes = (npdf_value *)realloc(doc->page_nodes, cap * sizeof(npdf_value));
    if (!nodes) return UINT32_MAX;
    doc->page_nodes = nodes;
    doc->page_node_cap = cap;
  }
  uint32_t index = (uint32_t)doc->page_node_count++;
  npdf_value *kept = &doc->page_nodes[index];
  npdf_value_init(kept);
  npdf_value_set_dict(kept);
  npdf_page_inherit(kept, node);
  if (parent != UINT32_MAX) npdf_page_inherit(kept, &doc->page_nodes[parent]);
  return index;
}

/* The same traversal as npdf_pages_walk. */
typedef struct _View {
  const npdf_value *node;
  uint32_t parent;
  int leaf_page;
  uint32_t number;
  uint16_t generation;
} npdf_page_task;

__unsafe static int npdf_page_task_push(npdf_worklist *stack, const npdf_value *node,
                                        uint32_t parent, int leaf, uint32_t number,
                                        uint16_t generation) {
  npdf_page_task *t = (npdf_page_task *)malloc(sizeof(*t));
  if (!t) return 0;
  t->node = node;
  t->parent = parent;
  t->leaf_page = leaf;
  t->number = number;
  t->generation = generation;
  if (!npdf_worklist_push(stack, (uintptr_t)t)) {
    free(t);
    return 0;
  }
  return 1;
}

__unsafe static void npdf_page_index_walk(npdf_document *doc, const npdf_value *node,
                                          uint32_t parent, int depth, npdf_imap *visited) {
  (void)depth;
  if (!node) return;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  npdf_worklist_init(&cleanup, (size_t)1 << 20);
  if (!npdf_page_task_push(&stack, node, parent, 0, 0, 0)) goto done;
  while (stack.count) {
    npdf_page_task *task =
        __unsafe_forge_single(npdf_page_task *, (void *)npdf_worklist_pop(&stack));
    const npdf_value *cur = task->node;
    uint32_t par = task->parent;
    int leaf = task->leaf_page;
    uint32_t leaf_num = task->number;
    uint16_t leaf_gen = task->generation;
    free(task);
    if (leaf) {
      (void)npdf_page_add_ref(doc, leaf_num, leaf_gen, par);
      continue;
    }
    const npdf_value *kids = npdf_value_dict_get_const(cur, "Kids");
    if (!kids || kids->kind != NPDF_VALUE_ARRAY) continue;
    uint32_t index = npdf_page_add_node(doc, cur, par);
    if (index == UINT32_MAX) continue;
    size_t n = npdf_value_array_length(kids);
    for (size_t i = n; i > 0; --i) {
      const npdf_value *kid = npdf_value_array_get_const(kids, i - 1);
      if (!kid || kid->kind != NPDF_VALUE_REFERENCE ||
          npdf_imap_contains(visited, kid->ref.object_number))
        continue;
      if (!npdf_imap_set(visited, kid->ref.object_number, 0, 0)) continue;
      npdf_resolved_object *ro =
          (npdf_resolved_object *)malloc(sizeof(npdf_resolved_object));
      if (!ro) continue;
      npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, ro);
      if (!ro->success || ro->value.kind != NPDF_VALUE_DICT) {
        npdf_resolved_object_destroy(ro);
        free(ro);
        continue;
      }
      const npdf_value *type = npdf_value_dict_get_const(&ro->value, "Type");
      int is_page = type && type->kind == NPDF_VALUE_NAME &&
                    strcmp(npdf_name_cstr(type), "Page") == 0;
      if (!npdf_worklist_push(&cleanup, (uintptr_t)ro)) {
        npdf_resolved_object_destroy(ro);
        free(ro);
        continue;
      }
      int pushed = is_page
                       ? npdf_page_task_push(&stack, NULL, index, 1,
                                             kid->ref.object_number, kid->ref.generation)
                       : npdf_page_task_push(&stack, &ro->value, index, 0, 0, 0);
      if (!pushed) {
        /* leave ro for cleanup */
      }
    }
  }
done:
  while (cleanup.count) {
    npdf_resolved_object *ro =
        __unsafe_forge_single(npdf_resolved_object *, (void *)npdf_worklist_pop(&cleanup));
    npdf_resolved_object_destroy(ro);
    free(ro);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&cleanup);
}

static void npdf_page_index_build(npdf_document *doc) {
  if (doc->page_index_built) return;
  doc->page_index_built = 1;
  npdf_value pages;
  npdf_value_init(&pages);
  if (npdf_document_get_pages(doc, &pages)) {
    npdf_imap visited = {0};
    const npdf_value *type = npdf_value_dict_get_const(&pages, "Type");
    if (type && type->kind == NPDF_VALUE_NAME && strcmp(npdf_name_cstr(type), "Page") == 0) {
      /* a single page in place of the tree */
      uint32_t node = npdf_page_add_node(doc, &pages, UINT32_MAX);
      if (node != UINT32_MAX) npdf_page_add_ref(doc, pages.object_number, pages.generation, node);
    } else {
      npdf_page_index_walk(doc, &pages, UINT32_MAX, 0, &visited);
    }
    npdf_imap_destroy(&visited);
  }
  npdf_value_destroy(&pages);
}

uint32_t npdf_document_page_count(npdf_document *doc) {
  if (!doc) return 0;
  npdf_page_index_build(doc);
  return (uint32_t)doc->page_ref_count;
}

int npdf_document_get_page(npdf_document *doc, uint32_t index,
                           npdf_value *out_page) {
  if (!doc || !out_page) {
    return 0;
  }
  npdf_value_init(out_page);
  if (!doc->page_index_built && index < 4) {
    /* The first pages are quick to find without going through all. */
    npdf_value pages;
    npdf_value_init(&pages);
    int ok = 0;
    if (npdf_document_get_pages(doc, &pages)) {
      npdf_imap visited = {0};
      uint32_t cur = 0;
      ok = npdf_pages_walk(doc, &pages, index, &cur, out_page, 0, &visited);
      npdf_imap_destroy(&visited);
    }
    npdf_value_destroy(&pages);
    if (!ok) {
      npdf_value_destroy(out_page);
      npdf_value_init(out_page);
    }
    return ok;
  }
  npdf_page_index_build(doc);
  if (!doc->page_refs || !doc->page_nodes || index >= doc->page_ref_count) return 0;
  npdf_page_ref ref = doc->page_refs[index];
  npdf_resolved_object ro;
  npdf_document_load_object(doc, ref.number, ref.generation, &ro);
  int ok = ro.success && ro.value.kind == NPDF_VALUE_DICT;
  if (ok) {
    npdf_page_inherit(&ro.value, &doc->page_nodes[ref.node]);
    npdf_value_move(out_page, &ro.value);
  }
  npdf_resolved_object_destroy(&ro);
  return ok;
}

int npdf_document_get_info(npdf_document *doc, npdf_value *out_info) {
  if (!doc || !out_info) {
    return 0;
  }
  npdf_value_init(out_info);
  uint32_t info_num = npdf_document_info_object(doc);
  if (info_num == 0) {
    return 0;
  }
  npdf_resolved_object info;
  npdf_document_load_object(doc, info_num, 0, &info);
  if (!info.success || info.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&info);
    return 0;
  }
  npdf_value_move(out_info, &info.value);
  npdf_resolved_object_destroy(&info);
  return 1;
}

/* ------------------------------------------------------------------ */
/* document outline (bookmarks)                                        */
/* ------------------------------------------------------------------ */

void npdf_outline_item_destroy(npdf_outline_item *_Empties item) {
  free(_Take(item->title));
  free(_Take(item->target));
  item->title_len = 0;
  item->depth = 0;
  item->dest_page = 0xFFFFFFFF;
  item->action = NPDF_OUTLINE_NONE;
  for (int i = 0; i < 3; ++i) item->color[i] = 0;
  item->bold = item->italic = item->closed = 0;
}

/* Collect page object numbers in document order (lazily cached). */
/* Same traversal rules as npdf_pages_walk (skip kids already visited), so a
 * page index here matches npdf_document_get_page and a DAG-shaped /Kids tree
 * stays linear instead of 2^depth. */
__unsafe static void npdf_collect_page_objects(npdf_document *doc, npdf_value *node,
                                       int depth, npdf_imap *visited) {
  (void)depth;
  if (!node) return;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  npdf_worklist_init(&cleanup, (size_t)1 << 20);
  if (!npdf_worklist_push(&stack, (uintptr_t)node)) goto done;
  while (stack.count) {
    const npdf_value *cur =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&stack));
    const npdf_value *type_v = npdf_value_dict_get_const(cur, "Type");
    if (type_v && type_v->kind == NPDF_VALUE_NAME &&
        strcmp(npdf_name_cstr(type_v), "Page") == 0) {
      if (doc->page_obj_count >= doc->page_obj_cap) {
        size_t nc = doc->page_obj_cap ? doc->page_obj_cap * 2 : 16;
        uint32_t *_Owned tmp = (uint32_t *)calloc(nc, sizeof(uint32_t));
        if (!tmp) continue;
        if (doc->page_obj_numbers) {
          for (uint32_t i = 0; i < doc->page_obj_count && i < doc->page_obj_cap; ++i)
            tmp[i] = doc->page_obj_numbers[i];
          free(_Take(doc->page_obj_numbers));
        }
        doc->page_obj_cap = (uint32_t)nc;
        doc->page_obj_numbers = tmp;
      }
      if (doc->page_obj_numbers && doc->page_obj_count < doc->page_obj_cap)
        doc->page_obj_numbers[doc->page_obj_count++] = cur->object_number;
      continue;
    }
    const npdf_value *kids_v = npdf_value_dict_get_const(cur, "Kids");
    if (!kids_v || kids_v->kind != NPDF_VALUE_ARRAY) continue;
    size_t n = npdf_value_array_length(kids_v);
    for (size_t i = n; i > 0; --i) {
      const npdf_value *kid = npdf_value_array_get_const(kids_v, i - 1);
      if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
      if (npdf_imap_contains(visited, (uint64_t)kid->ref.object_number)) continue;
      if (!npdf_imap_set(visited, (uint64_t)kid->ref.object_number, 0, 0)) continue;
      npdf_resolved_object *ro =
          (npdf_resolved_object *)malloc(sizeof(npdf_resolved_object));
      if (!ro) continue;
      npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, ro);
      if (!ro->success || ro->value.kind != NPDF_VALUE_DICT) {
        npdf_resolved_object_destroy(ro);
        free(ro);
        continue;
      }
      if (!npdf_worklist_push(&cleanup, (uintptr_t)ro) ||
          !npdf_worklist_push(&stack, (uintptr_t)&ro->value)) {
        npdf_resolved_object_destroy(ro);
        free(ro);
      }
    }
  }
done:
  while (cleanup.count) {
    npdf_resolved_object *ro =
        __unsafe_forge_single(npdf_resolved_object *, (void *)npdf_worklist_pop(&cleanup));
    npdf_resolved_object_destroy(ro);
    free(ro);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&cleanup);
}

/* 0-based page index for a page object number, or 0xFFFFFFFF. */
uint32_t npdf_document_page_index_of_object(npdf_document *doc,
                                            uint32_t object_number) {
  if (!doc->page_obj_built) {
    doc->page_obj_built = 1;
    npdf_value pages;
    npdf_value_init(&pages);
    npdf_imap visited = {0};
    if (npdf_document_get_pages(doc, &pages)) npdf_collect_page_objects(doc, &pages, 0, &visited);
    npdf_imap_destroy(&visited);
    npdf_value_destroy(&pages);
  }
  {
    for (uint32_t i = 0; doc->page_obj_numbers && i < doc->page_obj_count && i < doc->page_obj_cap; ++i) {
      if (doc->page_obj_numbers[i] == object_number) {
        return i;
      }
    }
  }
  return 0xFFFFFFFF;
}

uint32_t npdf_document_object_of_page(npdf_document *doc, uint32_t index) {
  npdf_document_page_index_of_object(doc, 0); /* makes the list */
  return doc->page_obj_numbers && index < doc->page_obj_count && index < doc->page_obj_cap
             ? doc->page_obj_numbers[index] : 0;
}

/* Read an outline item's /Title, resolving an indirect reference. */
static int npdf_outline_read_title(npdf_document *doc, const npdf_value *dict,
                                   npdf_outline_item *item) {
  const npdf_value *title = npdf_value_dict_get_const(dict, "Title");
  if (!title) {
    return 1;
  }
  if (title->kind == NPDF_VALUE_STRING) {
    free(_Take(item->title));
    item->title_len = npdf_value_string_size(title);
    item->title = npdf_new_bytes(npdf_value_string_data(title), item->title_len);
    return item->title != NULL;
  }
  if (title->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(
        doc, title->ref.object_number, title->ref.generation, &ro);
    if (ro.success && ro.value.kind == NPDF_VALUE_STRING) {
      free(_Take(item->title));
      item->title_len = npdf_value_string_size(&ro.value);
      item->title = npdf_new_bytes(npdf_value_string_data(&ro.value), item->title_len);
      if (!item->title) {
        npdf_resolved_object_destroy(&ro);
        return 0;
      }
    }
    npdf_resolved_object_destroy(&ro);
  }
  return 1;
}

static uint32_t npdf_named_dest_page(npdf_document *doc,
                                     const uint8_t *__counted_by(len) name, size_t len);

/* The 0-based page of a destination: an array, a dictionary with one in /D, a name
 * if `named`, or a reference to any of these. 0xFFFFFFFF if there is none. */
__unsafe static uint32_t npdf_dest_page(npdf_document *doc, const npdf_value *_Nullable dest,
                               int named, int depth) {
  (void)depth;
  uint32_t page = 0xFFFFFFFF;
  uint32_t visited = 0;
  npdf_worklist cleanup;
  npdf_worklist_init(&cleanup, 64);
  const npdf_value *cur = dest;
  while (cur && visited < 16) {
    visited++;
    if (cur->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object *ro =
          (npdf_resolved_object *)malloc(sizeof(npdf_resolved_object));
      if (!ro) break;
      npdf_document_load_object(doc, cur->ref.object_number, cur->ref.generation, ro);
      if (!ro->success) {
        npdf_resolved_object_destroy(ro);
        free(ro);
        break;
      }
      if (!npdf_worklist_push(&cleanup, (uintptr_t)ro)) {
        npdf_resolved_object_destroy(ro);
        free(ro);
        break;
      }
      cur = &ro->value;
      continue;
    }
    if (cur->kind == NPDF_VALUE_DICT) {
      cur = npdf_value_dict_get_const(cur, "D");
      continue;
    }
    if (cur->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(cur) > 0) {
      const npdf_value *first = npdf_value_array_get_const(cur, 0);
      if (first && first->kind == NPDF_VALUE_REFERENCE) {
        page = npdf_document_page_index_of_object(doc, first->ref.object_number);
      } else if (first && first->kind == NPDF_VALUE_NUMBER) {
        int64_t n = npdf_value_as_integer(first);
        if (n >= 0 && n < (int64_t)npdf_document_page_count(doc)) page = (uint32_t)n;
      }
    } else if (named && cur->kind == NPDF_VALUE_STRING) {
      size_t len = npdf_value_string_size(cur);
      const uint8_t *_Nullable data = npdf_value_string_data(cur);
      if (data) page = npdf_named_dest_page(doc, npdf_bytes_view(data, len), len);
    } else if (named && cur->kind == NPDF_VALUE_NAME) {
      const char *__null_terminated name = npdf_name_cstr(cur);
      page = npdf_named_dest_page(
          doc, (const uint8_t *)__null_terminated_to_indexable(name), strlen(name));
    }
    break;
  }
  while (cleanup.count) {
    npdf_resolved_object *ro =
        __unsafe_forge_single(npdf_resolved_object *, (void *)npdf_worklist_pop(&cleanup));
    npdf_resolved_object_destroy(ro);
    free(ro);
  }
  npdf_worklist_destroy(&cleanup);
  return page;
}

/* The value of `key`, following a reference; `out` must be destroyed. */
static void npdf_outline_entry(npdf_document *doc, const npdf_value *dict,
                               const char *__null_terminated key, npdf_value *out) {
  npdf_value_init(out);
  const npdf_value *_Nullable v = npdf_value_dict_get_const(dict, key);
  if (v) npdf_resolve_copy(doc, v, out);
}

/* An address or file name as UTF-8, or NULL. */
static char *_Nullable _Owned __null_terminated npdf_outline_text(const npdf_value *v) {
  if (v->kind != NPDF_VALUE_STRING) return NULL;
  size_t len = npdf_value_string_size(v);
  const uint8_t *_Nullable data = npdf_value_string_data(v);
  if (!data) return NULL;
  return npdf_pdf_string(npdf_bytes_view(data, len), len);
}

/* Where an item leads, and how it is shown. */
static void npdf_outline_read_target(npdf_document *doc, const npdf_value *dict,
                                              npdf_outline_item *item) {
  const npdf_value *_Nullable dest = npdf_value_dict_get_const(dict, "Dest");
  free(_Take(item->target));
  npdf_value action, v;
  npdf_outline_entry(doc, dict, "A", &action);
  if (dest) {
    item->action = NPDF_OUTLINE_GOTO;
    item->dest_page = npdf_dest_page(doc, dest, 1, 0);
  } else if (action.kind == NPDF_VALUE_DICT) {
    npdf_outline_entry(doc, &action, "S", &v);
    const char *__null_terminated kind = v.kind == NPDF_VALUE_NAME ? npdf_name_cstr(&v) : "";
    if (strcmp(kind, "GoTo") == 0) item->action = NPDF_OUTLINE_GOTO;
    else if (strcmp(kind, "URI") == 0) item->action = NPDF_OUTLINE_URI;
    else if (strcmp(kind, "GoToR") == 0) item->action = NPDF_OUTLINE_GOTO_R;
    else if (strcmp(kind, "Launch") == 0) item->action = NPDF_OUTLINE_LAUNCH;
    npdf_value_destroy(&v);
    if (item->action == NPDF_OUTLINE_GOTO) {
      item->dest_page = npdf_dest_page(doc, npdf_value_dict_get_const(&action, "D"), 1, 0);
    } else if (item->action == NPDF_OUTLINE_URI) {
      npdf_outline_entry(doc, &action, "URI", &v);
      item->target = npdf_outline_text(&v);
      npdf_value_destroy(&v);
    } else if (item->action != NPDF_OUTLINE_NONE) {
      npdf_outline_entry(doc, &action, "F", &v);
      if (v.kind == NPDF_VALUE_DICT) {
        npdf_value file;
        npdf_outline_entry(doc, &v, "UF", &file);
        if (file.kind != NPDF_VALUE_STRING) {
          npdf_value_destroy(&file);
          npdf_outline_entry(doc, &v, "F", &file);
        }
        item->target = npdf_outline_text(&file);
        npdf_value_destroy(&file);
      } else {
        item->target = npdf_outline_text(&v);
      }
      npdf_value_destroy(&v);
    }
  }
  npdf_value_destroy(&action);

  npdf_outline_entry(doc, dict, "F", &v);
  if (v.kind == NPDF_VALUE_NUMBER) {
    int64_t flags = npdf_value_as_integer(&v);
    item->italic = (flags & 1) != 0;
    item->bold = (flags & 2) != 0;
  }
  npdf_value_destroy(&v);
  npdf_outline_entry(doc, dict, "Count", &v);
  item->closed = v.kind == NPDF_VALUE_NUMBER && npdf_value_as_integer(&v) < 0;
  npdf_value_destroy(&v);
  npdf_outline_entry(doc, dict, "C", &v);
  if (v.kind == NPDF_VALUE_ARRAY && npdf_value_array_length(&v) == 3)
    for (size_t i = 0; i < 3; ++i) {
      const npdf_value *c = npdf_value_array_get_const(&v, i);
      double x = c && c->kind == NPDF_VALUE_NUMBER ? npdf_value_as_real(c) : 0;
      item->color[i] = x > 0 ? x < 1 ? (float)x : 1.0f : 0.0f;
    }
  npdf_value_destroy(&v);
}

static int npdf_outline_walk(npdf_document *doc, const npdf_value *item_dict,
                             uint32_t depth, npdf_imap *seen);

/* Walk a chain of /Next siblings starting at `first_ref`. */
static void npdf_outline_walk_siblings(npdf_document *doc, const npdf_value *first_ref,
                                       uint32_t depth, npdf_imap *seen) {
  if (!first_ref || first_ref->kind != NPDF_VALUE_REFERENCE) {
    return;
  }
  uint32_t num = first_ref->ref.object_number;
  uint16_t gen = first_ref->ref.generation;
  int guard = 0;
  while (guard++ < 100000) {
    /* In a damaged file the items can lead back to each other. */
    if (npdf_imap_contains(seen, num) || !npdf_imap_set(seen, num, 0, 0)) break;
    npdf_resolved_object ro;
    npdf_document_load_object(doc, num, gen, &ro);
    if (!ro.success || ro.value.kind != NPDF_VALUE_DICT) {
      npdf_resolved_object_destroy(&ro);
      break;
    }
    const npdf_value *next = npdf_value_dict_get_const(&ro.value, "Next");
    uint32_t next_num = 0;
    uint16_t next_gen = 0;
    int has_next = 0;
    if (next && next->kind == NPDF_VALUE_REFERENCE) {
      next_num = next->ref.object_number;
      next_gen = next->ref.generation;
      has_next = 1;
    }
    npdf_outline_walk(doc, &ro.value, depth, seen);
    npdf_resolved_object_destroy(&ro);
    if (!has_next) {
      break;
    }
    num = next_num;
    gen = next_gen;
  }
}

__unsafe static int npdf_outline_walk(npdf_document *doc, const npdf_value *item_dict,
                                      uint32_t depth, npdf_imap *seen) {
  if (depth > 64 || doc->outline_count >= 100000) {
    return 0;
  }
  /* append this item */
  if (doc->outline_count >= doc->outline_cap) {
    size_t nc = doc->outline_cap ? doc->outline_cap * 2 : 32;
    npdf_outline_item *tmp =
        (npdf_outline_item *)calloc(nc, sizeof(npdf_outline_item));
    if (!tmp) {
      return 0;
    }
    if (doc->outline_items && doc->outline_count > 0) {
      npdf_memcpy_bytes(tmp, doc->outline_items, doc->outline_count * sizeof(*tmp));
    }
    free(doc->outline_items);
    doc->outline_items = tmp;
    doc->outline_cap = (uint32_t)nc;
  }
  npdf_outline_item *item = &doc->outline_items[doc->outline_count];
  npdf_zero_outline_item(item);
  item->dest_page = 0xFFFFFFFF;
  item->depth = depth;
  npdf_outline_read_title(doc, item_dict, item);
  npdf_outline_read_target(doc, item_dict, item);
  doc->outline_count++;

  /* children via /First (a chain of siblings) */
  const npdf_value *first = npdf_value_dict_get_const(item_dict, "First");
  if (first && first->kind == NPDF_VALUE_REFERENCE) {
    npdf_outline_walk_siblings(doc, first, depth + 1, seen);
  }
  return 1;
}

uint32_t npdf_document_outline_count(npdf_document *doc) {
  if (doc->outline_built) {
    return doc->outline_count;
  }
  doc->outline_built = 1;

  uint32_t root_num = npdf_document_root_object(doc);
  if (root_num == 0) {
    return 0;
  }
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  if (!root.success || root.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  npdf_value outlines;
  npdf_outline_entry(doc, &root.value, "Outlines", &outlines);
  npdf_resolved_object_destroy(&root);
  if (outlines.kind != NPDF_VALUE_DICT) {
    npdf_value_destroy(&outlines);
    return 0;
  }
  const npdf_value *type_v = npdf_value_dict_get_const(&outlines, "Type");
  if (type_v && type_v->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_name_cstr(type_v), "Outlines") != 0) {
    npdf_value_destroy(&outlines);
    return 0;
  }
  const npdf_value *first = npdf_value_dict_get_const(&outlines, "First");
  if (first && first->kind == NPDF_VALUE_REFERENCE) {
    npdf_imap seen = {0};
    npdf_outline_walk_siblings(doc, first, 0, &seen);
    npdf_imap_destroy(&seen);
  }
  npdf_value_destroy(&outlines);
  return doc->outline_count;
}

int npdf_document_get_outline(npdf_document *doc, uint32_t index,
                              npdf_outline_item *out) {
  if (!doc || !out) {
    return 0;
  }
  npdf_zero_outline_item(out);
  out->dest_page = 0xFFFFFFFF;
  npdf_document_outline_count(doc);
  if (index >= doc->outline_count) {
    return 0;
  }
  if (!doc->outline_items) {
    return 0;
  }
  npdf_outline_item *src = &doc->outline_items[index];
  if (src->title) {
    out->title_len = src->title_len;
    out->title = npdf_new_bytes(__null_terminated_to_indexable(src->title),
                                src->title_len);
    if (!out->title) {
      npdf_outline_item_destroy(out);
      return 0;
    }
  }
  if (src->target) {
    size_t len = strlen(src->target);
    free(_Take(out->target));
    out->target = npdf_new_string(__null_terminated_to_indexable(src->target), len);
    if (!out->target) {
      npdf_outline_item_destroy(out);
      return 0;
    }
  }
  out->depth = src->depth;
  out->dest_page = src->dest_page;
  out->action = src->action;
  for (size_t i = 0; i < 3; ++i) out->color[i] = src->color[i];
  out->bold = src->bold;
  out->italic = src->italic;
  out->closed = src->closed;
  return 1;
}

/* ------------------------------------------------------------------ */
/* named destinations                                                  */
/* ------------------------------------------------------------------ */

void npdf_named_destination_destroy(npdf_named_destination *_Empties d) {
  free(_Take(d->name));
  npdf_zero_named_destination(d);
  d->page_index = 0xFFFFFFFF;
}

/* FNV-1a over the whole name, which may be UTF-16. */
static uint64_t npdf_dest_name_hash(const uint8_t *__counted_by(len) name, size_t len) {
  uint64_t h = 14695981039346656037ull;
  for (size_t i = 0; i < len; ++i) h = (h ^ name[i]) * 1099511628211ull;
  return h;
}

/* The page of a named destination, or 0xFFFFFFFF. */
static uint32_t npdf_named_dest_page(npdf_document *doc,
                                     const uint8_t *__counted_by(len) name, size_t len) {
  npdf_document_named_destination_count(doc);
  const npdf_imap_entry *e =
      npdf_imap_get(&doc->named_dest_pages, npdf_dest_name_hash(name, len));
  return e ? (uint32_t)e->v0 : 0xFFFFFFFF;
}

__unsafe static int npdf_named_dest_append(npdf_document *doc, const char *__null_terminated _Noescape name,
                                           uint64_t hash, const npdf_value *dest) {
  uint32_t page = npdf_dest_page(doc, dest, 0, 0);
  if (doc->named_dest_count >= doc->named_dest_cap) {
    size_t nc = doc->named_dest_cap ? doc->named_dest_cap * 2 : 16;
    npdf_named_destination *tmp =
        (npdf_named_destination *)calloc(nc, sizeof(npdf_named_destination));
    if (!tmp) {
      return 0;
    }
    if (doc->named_dests && doc->named_dest_count > 0) {
      npdf_named_destination *__bidi_indexable old = doc->named_dests;
      for (uint32_t i = 0; i < doc->named_dest_count; ++i) {
        tmp[i].name = _Take(old[i].name);
        tmp[i].page_index = old[i].page_index;
      }
    }
    free(_Take(doc->named_dests));
    doc->named_dests = tmp;
    doc->named_dest_cap = (uint32_t)nc;
  }
  if (!doc->named_dests) return 0;
  npdf_named_destination *nd = &doc->named_dests[doc->named_dest_count];
  npdf_zero_named_destination(nd);
  nd->page_index = 0xFFFFFFFF;
  {
    size_t nlen = strlen(name);
    nd->name = npdf_new_string(__null_terminated_to_indexable(name), nlen);
    if (!nd->name) {
      return 0;
    }
  }
  nd->page_index = page;
  if (!npdf_imap_contains(&doc->named_dest_pages, hash))
    npdf_imap_set(&doc->named_dest_pages, hash, page, 0);
  doc->named_dest_count++;
  return 1;
}

/* Collect all [name, dest] pairs from a name-tree node (recursively). */
__unsafe static void npdf_name_tree_collect(npdf_document *doc, const npdf_value *node,
                                    int depth, npdf_imap *visited) {
  (void)depth;
  if (!node) return;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  npdf_worklist_init(&cleanup, (size_t)1 << 20);
  if (!npdf_worklist_push(&stack, (uintptr_t)node)) goto done;
  while (stack.count) {
    const npdf_value *cur =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&stack));
    if (!cur || cur->kind != NPDF_VALUE_DICT) continue;
    const npdf_value *kids = npdf_value_dict_get_const(cur, "Kids");
    if (kids && kids->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(kids);
      for (size_t i = n; i > 0; --i) {
        const npdf_value *kid = npdf_value_array_get_const(kids, i - 1);
        if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
        if (npdf_imap_contains(visited, (uint64_t)kid->ref.object_number)) continue;
        if (!npdf_imap_set(visited, (uint64_t)kid->ref.object_number, 0, 0)) continue;
        npdf_resolved_object *ro =
            (npdf_resolved_object *)malloc(sizeof(npdf_resolved_object));
        if (!ro) continue;
        npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, ro);
        if (!ro->success || ro->value.kind != NPDF_VALUE_DICT) {
          npdf_resolved_object_destroy(ro);
          free(ro);
          continue;
        }
        if (!npdf_worklist_push(&cleanup, (uintptr_t)ro) ||
            !npdf_worklist_push(&stack, (uintptr_t)&ro->value)) {
          npdf_resolved_object_destroy(ro);
          free(ro);
        }
      }
      continue;
    }
    const npdf_value *names = npdf_value_dict_get_const(cur, "Names");
    if (!names || names->kind != NPDF_VALUE_ARRAY) continue;
    size_t n = npdf_value_array_length(names);
    for (size_t i = 0; i + 1 < n; i += 2) {
      const npdf_value *name = npdf_value_array_get_const(names, i);
      const npdf_value *dest = npdf_value_array_get_const(names, i + 1);
      if (!name || name->kind != NPDF_VALUE_STRING) continue;
      char buf[512];
      size_t nl = npdf_value_string_size(name);
      const uint8_t *_Nullable whole = npdf_value_string_data(name);
      uint64_t hash = whole ? npdf_dest_name_hash(npdf_stream_bytes(whole, nl), nl)
                            : npdf_dest_name_hash((const uint8_t *)buf, 0);
      if (nl >= sizeof(buf)) nl = sizeof(buf) - 1;
      { const uint8_t *__bidi_indexable sd =
            npdf_stream_bytes(npdf_value_string_data(name), nl);
        if (sd && nl > 0) npdf_memcpy_bytes(buf, sd, nl); }
      buf[nl] = '\0';
      npdf_named_dest_append(doc, buf, hash, dest);
    }
  }
done:
  while (cleanup.count) {
    npdf_resolved_object *ro =
        __unsafe_forge_single(npdf_resolved_object *, (void *)npdf_worklist_pop(&cleanup));
    npdf_resolved_object_destroy(ro);
    free(ro);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&cleanup);
}

uint32_t npdf_document_named_destination_count(npdf_document *doc) {
  if (doc->named_dest_built) {
    return doc->named_dest_count;
  }
  doc->named_dest_built = 1;
  uint32_t root_num = npdf_document_root_object(doc);
  if (root_num == 0) {
    return 0;
  }
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  if (!root.success || root.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  npdf_imap visited = {0};
  npdf_value names, dests;
  npdf_outline_entry(doc, &root.value, "Names", &names);
  npdf_outline_entry(doc, &names, "Dests", &dests);
  if (dests.kind == NPDF_VALUE_DICT) {
    npdf_imap_set(&visited, (uint64_t)dests.object_number, 0, 0);
    npdf_name_tree_collect(doc, &dests, 0, &visited);
  }
  npdf_value_destroy(&dests);
  npdf_value_destroy(&names);
  npdf_imap_destroy(&visited);
  /* PDF 1.1: a dictionary in the catalog. */
  npdf_value old;
  npdf_outline_entry(doc, &root.value, "Dests", &old);
  if (old.kind == NPDF_VALUE_DICT) {
    size_t count = npdf_value_dict_length(&old);
    const npdf_dict_entry *__bidi_indexable entries = old.dict.entries;
    if (entries)
      for (size_t i = 0; i < count; ++i) {
        const char *__null_terminated k = NULL;
        k = entries[i].key;
        if (!k) continue;
        npdf_named_dest_append(
            doc, k,
            npdf_dest_name_hash((const uint8_t *)__null_terminated_to_indexable(k), strlen(k)),
            &entries[i].value);
      }
  }
  npdf_value_destroy(&old);
  npdf_resolved_object_destroy(&root);
  return doc->named_dest_count;
}

int npdf_document_get_named_destination(npdf_document *doc, uint32_t index,
                                        npdf_named_destination *out) {
  if (!doc || !out) {
    return 0;
  }
  npdf_zero_named_destination(out);
  out->page_index = 0xFFFFFFFF;
  npdf_document_named_destination_count(doc);
  if (index >= doc->named_dest_count) {
    return 0;
  }
  if (!doc->named_dests) {
    return 0;
  }
  npdf_named_destination *src = &doc->named_dests[index];
  if (!src->name) {
    out->page_index = src->page_index;
    return 1;
  }
  size_t nlen = strlen(src->name);
  out->name = npdf_new_string(__null_terminated_to_indexable(src->name), nlen);
  if (!out->name) {
    return 0;
  }
  out->page_index = src->page_index;
  return 1;
}

/* ------------------------------------------------------------------ */
/* page labels                                                         */
/* ------------------------------------------------------------------ */

void npdf_page_label_destroy(npdf_page_label *_Empties label) {
  free(_Take(label->prefix));
  npdf_zero_page_label(label);
}

static npdf_page_label_style npdf_label_style(const char *name) {
  if (strcmp(name, "D") == 0) return NPDF_PAGE_LABEL_DECIMAL;
  if (strcmp(name, "R") == 0) return NPDF_PAGE_LABEL_UPPERCASE_ROMAN;
  if (strcmp(name, "r") == 0) return NPDF_PAGE_LABEL_LOWERCASE_ROMAN;
  if (strcmp(name, "A") == 0) return NPDF_PAGE_LABEL_UPPERCASE_LETTERS;
  if (strcmp(name, "a") == 0) return NPDF_PAGE_LABEL_LOWERCASE_LETTERS;
  return NPDF_PAGE_LABEL_NONE;
}

__unsafe static int npdf_page_label_append(npdf_document *doc, uint32_t page_index,
                                           const npdf_value *dict) {
  if (doc->page_label_count >= doc->page_label_cap) {
    size_t nc = doc->page_label_cap ? doc->page_label_cap * 2 : 8;
    npdf_page_label *tmp =
        (npdf_page_label *)calloc(nc, sizeof(npdf_page_label));
    if (!tmp) {
      return 0;
    }
    if (doc->page_labels && doc->page_label_count > 0) {
      npdf_page_label *__bidi_indexable old = doc->page_labels;
      for (uint32_t i = 0; i < doc->page_label_count; ++i) {
        tmp[i].style = old[i].style;
        tmp[i].start_value = old[i].start_value;
        tmp[i].page_index = old[i].page_index;
        tmp[i].prefix = _Take(old[i].prefix);
      }
    }
    free(_Take(doc->page_labels));
    doc->page_labels = tmp;
    doc->page_label_cap = (uint32_t)nc;
  }
  if (!doc->page_labels) return 0;
  npdf_page_label *pl = &doc->page_labels[doc->page_label_count];
  npdf_zero_page_label(pl);
  pl->style = NPDF_PAGE_LABEL_NONE;
  pl->start_value = 1;
  pl->page_index = page_index;
  if (dict && dict->kind == NPDF_VALUE_DICT) {
    const npdf_value *s = npdf_value_dict_get_const(dict, "S");
    if (s && s->kind == NPDF_VALUE_NAME) {
      pl->style = npdf_label_style(npdf_name_cstr(s));
    }
    const npdf_value *p = npdf_value_dict_get_const(dict, "P");
    if (p && p->kind == NPDF_VALUE_STRING) {
      size_t len = npdf_value_string_size(p);
      pl->prefix = npdf_new_string(npdf_value_string_data(p), len);
    }
    const npdf_value *st = npdf_value_dict_get_const(dict, "St");
    if (st && st->kind == NPDF_VALUE_NUMBER) {
      pl->start_value = (uint32_t)npdf_value_as_integer(st);
    }
  }
  doc->page_label_count++;
  return 1;
}

__unsafe static void npdf_number_tree_collect(npdf_document *doc, const npdf_value *node,
                                      int depth, npdf_imap *visited) {
  (void)depth;
  if (!node) return;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  npdf_worklist_init(&cleanup, (size_t)1 << 20);
  if (!npdf_worklist_push(&stack, (uintptr_t)node)) goto done;
  while (stack.count) {
    const npdf_value *cur =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&stack));
    if (!cur || cur->kind != NPDF_VALUE_DICT) continue;
    const npdf_value *kids = npdf_value_dict_get_const(cur, "Kids");
    if (kids && kids->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(kids);
      for (size_t i = n; i > 0; --i) {
        const npdf_value *kid = npdf_value_array_get_const(kids, i - 1);
        if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
        if (npdf_imap_contains(visited, (uint64_t)kid->ref.object_number)) continue;
        if (!npdf_imap_set(visited, (uint64_t)kid->ref.object_number, 0, 0)) continue;
        npdf_resolved_object *ro =
            (npdf_resolved_object *)malloc(sizeof(npdf_resolved_object));
        if (!ro) continue;
        npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, ro);
        if (!ro->success || ro->value.kind != NPDF_VALUE_DICT) {
          npdf_resolved_object_destroy(ro);
          free(ro);
          continue;
        }
        if (!npdf_worklist_push(&cleanup, (uintptr_t)ro) ||
            !npdf_worklist_push(&stack, (uintptr_t)&ro->value)) {
          npdf_resolved_object_destroy(ro);
          free(ro);
        }
      }
      continue;
    }
    const npdf_value *nums = npdf_value_dict_get_const(cur, "Nums");
    if (!nums || nums->kind != NPDF_VALUE_ARRAY) continue;
    size_t n = npdf_value_array_length(nums);
    for (size_t i = 0; i + 1 < n; i += 2) {
      const npdf_value *idx = npdf_value_array_get_const(nums, i);
      const npdf_value *dict = npdf_value_array_get_const(nums, i + 1);
      if (!idx || idx->kind != NPDF_VALUE_NUMBER) continue;
      int64_t page_index = npdf_value_as_integer(idx);
      if (page_index < 0 || (uint64_t)page_index > UINT32_MAX) continue;
      npdf_page_label_append(doc, (uint32_t)page_index, dict);
    }
  }
done:
  while (cleanup.count) {
    npdf_resolved_object *ro =
        __unsafe_forge_single(npdf_resolved_object *, (void *)npdf_worklist_pop(&cleanup));
    npdf_resolved_object_destroy(ro);
    free(ro);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&cleanup);
}

uint32_t npdf_document_page_label_count(npdf_document *doc) {
  if (doc->page_label_built) {
    return doc->page_label_count;
  }
  doc->page_label_built = 1;
  uint32_t root_num = npdf_document_root_object(doc);
  if (root_num == 0) {
    return 0;
  }
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  if (!root.success || root.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  npdf_imap visited = {0};
  const npdf_value *pl = npdf_value_dict_get_const(&root.value, "PageLabels");
  if (pl && pl->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object plo;
    npdf_document_load_object(
        doc, pl->ref.object_number, pl->ref.generation, &plo);
    if (plo.success && plo.value.kind == NPDF_VALUE_DICT) {
      npdf_imap_set(&visited, (uint64_t)pl->ref.object_number, 0, 0);
      npdf_number_tree_collect(doc, &plo.value, 0, &visited);
    }
    npdf_resolved_object_destroy(&plo);
  } else if (pl && pl->kind == NPDF_VALUE_DICT) {
    npdf_number_tree_collect(doc, pl, 0, &visited);
  }
  npdf_imap_destroy(&visited);
  npdf_resolved_object_destroy(&root);
  return doc->page_label_count;
}

int npdf_document_get_page_label(npdf_document *doc, uint32_t index,
                                 npdf_page_label *out) {
  if (!doc || !out) {
    return 0;
  }
  npdf_zero_page_label(out);
  npdf_document_page_label_count(doc);
  if (index >= doc->page_label_count) {
    return 0;
  }
  if (!doc->page_labels) {
    return 0;
  }
  npdf_page_label *src = &doc->page_labels[index];
  out->style = src->style;
  out->start_value = src->start_value;
  out->page_index = src->page_index;
  if (src->prefix) {
    size_t plen = strlen(src->prefix);
    out->prefix = npdf_new_string(__null_terminated_to_indexable(src->prefix), plen);
    if (!out->prefix) {
      return 0;
    }
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* page annotations                                                    */
/* ------------------------------------------------------------------ */

void npdf_annotation_destroy(npdf_annotation *_Empties a) {
  free(_Take(a->contents));
  free(_Take(a->uri));
  npdf_zero_annotation(a);
}

static npdf_annotation_type npdf_annotation_type_from_name(const char *name) {
  if (strcmp(name, "Text") == 0) return NPDF_ANNOTATION_TEXT;
  if (strcmp(name, "Link") == 0) return NPDF_ANNOTATION_LINK;
  if (strcmp(name, "FreeText") == 0) return NPDF_ANNOTATION_FREE_TEXT;
  if (strcmp(name, "Line") == 0) return NPDF_ANNOTATION_LINE;
  if (strcmp(name, "Square") == 0) return NPDF_ANNOTATION_SQUARE;
  if (strcmp(name, "Circle") == 0) return NPDF_ANNOTATION_CIRCLE;
  if (strcmp(name, "Polygon") == 0) return NPDF_ANNOTATION_POLYGON;
  if (strcmp(name, "PolyLine") == 0) return NPDF_ANNOTATION_POLY_LINE;
  if (strcmp(name, "Highlight") == 0) return NPDF_ANNOTATION_HIGHLIGHT;
  if (strcmp(name, "Underline") == 0) return NPDF_ANNOTATION_UNDERLINE;
  if (strcmp(name, "Squiggly") == 0) return NPDF_ANNOTATION_SQUIGGLY;
  if (strcmp(name, "StrikeOut") == 0) return NPDF_ANNOTATION_STRIKE_OUT;
  if (strcmp(name, "Stamp") == 0) return NPDF_ANNOTATION_STAMP;
  if (strcmp(name, "Caret") == 0) return NPDF_ANNOTATION_CARET;
  if (strcmp(name, "Ink") == 0) return NPDF_ANNOTATION_INK;
  if (strcmp(name, "Popup") == 0) return NPDF_ANNOTATION_POPUP;
  if (strcmp(name, "FileAttachment") == 0) return NPDF_ANNOTATION_FILE_ATTACHMENT;
  if (strcmp(name, "Sound") == 0) return NPDF_ANNOTATION_SOUND;
  if (strcmp(name, "Movie") == 0) return NPDF_ANNOTATION_MOVIE;
  if (strcmp(name, "Widget") == 0) return NPDF_ANNOTATION_WIDGET;
  if (strcmp(name, "Screen") == 0) return NPDF_ANNOTATION_SCREEN;
  if (strcmp(name, "PrinterMark") == 0) return NPDF_ANNOTATION_PRINTER_MARK;
  if (strcmp(name, "TrapNet") == 0) return NPDF_ANNOTATION_TRAP_NET;
  if (strcmp(name, "Watermark") == 0) return NPDF_ANNOTATION_WATERMARK;
  if (strcmp(name, "3D") == 0) return NPDF_ANNOTATION_3D;
  if (strcmp(name, "Redact") == 0) return NPDF_ANNOTATION_REDACT;
  return NPDF_ANNOTATION_UNKNOWN;
}

typedef struct {
  char *_Nullable _Owned __null_terminated uri;
} npdf_uri_out;

static npdf_annotation_action_type npdf_annotation_action_from_dict(
    npdf_document *doc, const npdf_value *dict, npdf_uri_out *out_uri) {
  free(_Take(out_uri->uri));
  if (!dict || dict->kind != NPDF_VALUE_DICT) {
    return NPDF_ANNOTATION_ACTION_NONE;
  }
  const npdf_value *s = npdf_value_dict_get_const(dict, "S");
  if (!s || s->kind != NPDF_VALUE_NAME) {
    return NPDF_ANNOTATION_ACTION_NONE;
  }
  const char *sn = npdf_name_cstr(s);
  if (strcmp(sn, "GoTo") == 0) {
    return NPDF_ANNOTATION_ACTION_GOTO;
  }
  if (strcmp(sn, "GoToR") == 0) {
    return NPDF_ANNOTATION_ACTION_GOTO_REMOTE;
  }
  if (strcmp(sn, "Launch") == 0) {
    return NPDF_ANNOTATION_ACTION_LAUNCH;
  }
  if (strcmp(sn, "URI") == 0) {
    const npdf_value *uri = npdf_value_dict_get_const(dict, "URI");
    if (uri && uri->kind == NPDF_VALUE_STRING) {
      out_uri->uri = npdf_new_string(npdf_value_string_data(uri),
                                     npdf_value_string_size(uri));
    }
    return NPDF_ANNOTATION_ACTION_URI;
  }
  if (strcmp(sn, "Named") == 0) {
    return NPDF_ANNOTATION_ACTION_NAMED;
  }
  if (strcmp(sn, "JavaScript") == 0) {
    return NPDF_ANNOTATION_ACTION_JAVASCRIPT;
  }
  (void)doc;
  return NPDF_ANNOTATION_ACTION_NONE;
}

static void npdf_annotation_from_dict(npdf_document *doc, const npdf_value *dict,
                                      npdf_annotation *out) {
  npdf_zero_annotation(out);
  if (!dict || dict->kind != NPDF_VALUE_DICT) {
    out->type = NPDF_ANNOTATION_UNKNOWN;
    return;
  }
  const npdf_value *sub = npdf_value_dict_get_const(dict, "Subtype");
  out->type = (sub && sub->kind == NPDF_VALUE_NAME)
                  ? npdf_annotation_type_from_name(npdf_name_cstr(sub))
                  : NPDF_ANNOTATION_UNKNOWN;

  const npdf_value *rect = npdf_value_dict_get_const(dict, "Rect");
  if (rect && rect->kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(rect);
    for (size_t i = 0; i < n && i < 4; ++i) {
      const npdf_value *v = npdf_value_array_get_const(rect, i);
      if (v && v->kind == NPDF_VALUE_NUMBER) {
        out->rect[i] = npdf_value_as_real(v);
      }
    }
  }

  const npdf_value *contents = npdf_value_dict_get_const(dict, "Contents");
  if (contents && contents->kind == NPDF_VALUE_STRING) {
    size_t len = npdf_value_string_size(contents);
    out->contents = npdf_new_string(npdf_value_string_data(contents), len);
  }

  const npdf_value *flags = npdf_value_dict_get_const(dict, "F");
  if (flags && flags->kind == NPDF_VALUE_NUMBER) {
    out->flags = (uint32_t)npdf_value_as_integer(flags);
  }

  const npdf_value *action = npdf_value_dict_get_const(dict, "A");
  npdf_uri_out uri_out = {0};
  out->action_type =
      npdf_annotation_action_from_dict(doc, action, &uri_out);
  free(_Take(out->uri));
  out->uri = _Take(uri_out.uri);
}

/* Resolve a page's /Annots into `out` (owned). Returns 1 when an array was
 * found (direct or via an indirect reference). */
static int npdf_page_annots_array(npdf_document *doc,
                                  const npdf_value *page_dict,
                                  npdf_value *out) {
  npdf_value_init(out);
  if (!page_dict || page_dict->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  const npdf_value *annots = npdf_value_dict_get_const(page_dict, "Annots");
  if (!annots) {
    return 0;
  }
  if (annots->kind == NPDF_VALUE_ARRAY) {
    npdf_value_copy(out, annots);
    return 1;
  }
  if (annots->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(
        doc, annots->ref.object_number, annots->ref.generation, &ro);
    int ok = 0;
    if (ro.success && ro.value.kind == NPDF_VALUE_ARRAY) {
      npdf_value_move(out, &ro.value);
      ok = 1;
    }
    npdf_resolved_object_destroy(&ro);
    return ok;
  }
  return 0;
}

uint32_t npdf_page_annotation_count(npdf_document *doc,
                                    const npdf_value *page_dict) {
  npdf_value annots;
  npdf_value_init(&annots);
  if (!npdf_page_annots_array(doc, page_dict, &annots)) {
    npdf_value_destroy(&annots);
    return 0;
  }
  uint32_t n = (uint32_t)npdf_value_array_length(&annots);
  npdf_value_destroy(&annots);
  return n;
}

int npdf_page_get_annotation(npdf_document *doc, const npdf_value *page_dict,
                             uint32_t index, npdf_annotation *out) {
  if (!out) {
    return 0;
  }
  npdf_zero_annotation(out);
  npdf_value annots;
  npdf_value_init(&annots);
  if (!npdf_page_annots_array(doc, page_dict, &annots)) {
    npdf_value_destroy(&annots);
    return 0;
  }
  if (index >= npdf_value_array_length(&annots)) {
    npdf_value_destroy(&annots);
    return 0;
  }
  const npdf_value *item = npdf_value_array_get(&annots, index);
  if (!item) {
    npdf_value_destroy(&annots);
    return 0;
  }
  npdf_value ann;
  npdf_value_init(&ann);
  if (item->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro;
    npdf_document_load_object(
        doc, item->ref.object_number, item->ref.generation, &ro);
    if (!ro.success) {
      npdf_resolved_object_destroy(&ro);
      npdf_value_destroy(&ann);
      npdf_value_destroy(&annots);
      return 0;
    }
    npdf_value_move(&ann, &ro.value);
    npdf_resolved_object_destroy(&ro);
  } else {
    npdf_value_copy(&ann, item);
  }
  npdf_annotation_from_dict(doc, &ann, out);
  npdf_value_destroy(&ann);
  npdf_value_destroy(&annots);
  return 1;
}

void npdf_document_fingerprint(const npdf_document *doc, char *__counted_by(65) out) {
  uint8_t digest[32]; const char *hex="0123456789abcdef";
  npdf_doc_sha256(npdf_doc_data(doc), doc->data_size, digest);
  for (int i=0;i<32;i++){out[2*i]=hex[digest[i]>>4];out[2*i+1]=hex[digest[i]&15];} out[64]=0;
}
