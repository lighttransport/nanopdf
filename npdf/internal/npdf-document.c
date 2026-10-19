/* SPDX-License-Identifier: Apache-2.0
 * npdf-document — Pure C11 PDF document container
 *
 * Faithful port of the C++ core's xref building, object resolution, object
 * stream handling and stream decoding (src/nanopdf.cc: build_object_offset_cache,
 * load_object, load_object_from_stream, decode_stream). Single-threaded.
 */
#include "npdf-document.h"
#include "ncrypto/nc_hash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-ccitt.h"
#include "npdf-dct.h"
#include "npdf-filter.h"
#include "npdf-imap.h"
#include "npdf-parser.h"
#include "npdf-safemath.h"
#include "npdf-security.h"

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

struct npdf_document {
  const uint8_t *data; /* borrowed from the caller */
  size_t data_size;

  /* Current object-resolution depth (cycle guard). */
  unsigned resolve_depth;

  int version_major;
  int version_minor;

  npdf_error_kind last_error_kind;
  char last_error[256];

  /* xref state */
  int xref_built;
  npdf_imap object_offsets;         /* (obj<<32|gen) -> (body_offset, 0) */
  npdf_imap object_stream_entries;  /* (obj<<32) -> (stream_obj_num, index) */
  npdf_value trailer;               /* owned DICT */
  uint32_t size;
  uint32_t root;
  uint32_t info;
  uint32_t encrypt;
  uint32_t prev;

  npdf_security security; /* encryption state (standard security handler) */
  npdf_flate_context *flate_context; /* reused across stream decodes */

  /* document outline (bookmarks), lazily built */
  npdf_outline_item *outline_items;
  uint32_t outline_count;
  uint32_t outline_cap;
  int outline_built;

  /* page object-number index (obj num -> 0-based page), lazily built */
  uint32_t *page_obj_numbers;
  uint32_t page_obj_count;
  uint32_t page_obj_cap;
  int page_obj_built;

  /* named destinations (catalog /Names/Dests name tree), lazily built */
  npdf_named_destination *named_dests;
  uint32_t named_dest_count;
  uint32_t named_dest_cap;
  int named_dest_built;

  /* page labels (catalog /PageLabels number tree), lazily built */
  npdf_page_label *page_labels;
  uint32_t page_label_count;
  uint32_t page_label_cap;
  int page_label_built;

  /* object cache */
  npdf_imap object_cache; /* (obj<<32|gen) -> cache index */
  npdf_value *cached_values;
  size_t cached_count;
  size_t cached_cap;

  /* object stream cache (LRU of decoded object streams) */
  npdf_imap object_stream_cache; /* stream_obj_num -> cache index */
  uint8_t **osc_data;            /* owned */
  size_t *osc_size;
  uint32_t *osc_stream_num;
  size_t *osc_order; /* cache indexes, LRU-first */
  size_t osc_order_count;
  size_t osc_count;
  size_t osc_capacity;
};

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
    strncpy(doc->last_error, msg, sizeof(doc->last_error) - 1);
    doc->last_error[sizeof(doc->last_error) - 1] = '\0';
  }
}

static int npdf_should_cache_resolved_object(const npdf_value *value) {
  if (value->kind != NPDF_VALUE_STREAM) {
    return 1;
  }
  return npdf_value_stream_size(value) <= NPDF_MAX_CACHED_OBJECT_STREAM_BYTES;
}

static uint8_t *npdf_copy_bytes(const uint8_t *data, size_t size) {
  uint8_t *out = (uint8_t *)malloc(size > 0 ? size : 1);
  if (!out) {
    return NULL;
  }
  if (size > 0) {
    memcpy(out, data, size);
  }
  return out;
}

/* FIFO queue of uint64 offsets. */
typedef struct {
  uint64_t *items;
  size_t head;
  size_t tail;
  size_t cap;
} npdf_q64;

static void npdf_q64_init(npdf_q64 *q) {
  memset(q, 0, sizeof(*q));
}

static int npdf_q64_push(npdf_q64 *q, uint64_t v) {
  if (q->tail >= q->cap) {
    size_t new_cap = q->cap ? q->cap * 2 : 16;
    uint64_t *tmp = (uint64_t *)realloc(q->items, new_cap * sizeof(uint64_t));
    if (!tmp) {
      return 0;
    }
    q->items = tmp;
    q->cap = new_cap;
  }
  q->items[q->tail++] = v;
  return 1;
}

static uint64_t npdf_q64_pop(npdf_q64 *q) {
  return q->items[q->head++];
}

static int npdf_q64_empty(const npdf_q64 *q) { return q->head >= q->tail; }

static void npdf_q64_destroy(npdf_q64 *q) {
  free(q->items);
  memset(q, 0, sizeof(*q));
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
  npdf_parser_init(&p, doc->data, doc->data_size);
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
  const uint8_t *data = doc->data;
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

  const npdf_dict_entry *entries = npdf_value_dict_entries(dict);
  size_t count = npdf_value_dict_length(dict);
  for (size_t i = 0; i < count; ++i) {
    if (npdf_value_dict_get(&doc->trailer, entries[i].key) == NULL) {
      npdf_value copy;
      npdf_value_init(&copy);
      if (npdf_value_copy(&copy, &entries[i].value)) {
        npdf_value_dict_set(&doc->trailer, entries[i].key, &copy);
      } else {
        npdf_value_destroy(&copy);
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
    doc->root = root_v->as.ref.object_number;
  }
  const npdf_value *info_v = npdf_value_dict_get_const(dict, "Info");
  if (doc->info == 0 && info_v && info_v->kind == NPDF_VALUE_REFERENCE) {
    doc->info = info_v->as.ref.object_number;
  }
  const npdf_value *enc_v = npdf_value_dict_get_const(dict, "Encrypt");
  if (doc->encrypt == 0 && enc_v && enc_v->kind == NPDF_VALUE_REFERENCE) {
    doc->encrypt = enc_v->as.ref.object_number;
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
  const npdf_value *prev_v = npdf_value_dict_get_const(dict, "Prev");
  if (prev_v && prev_v->kind == NPDF_VALUE_NUMBER) {
    uint64_t off = (uint64_t)npdf_value_as_integer(prev_v);
    if (off < doc->data_size) {
      npdf_q64_push(worklist, off);
    }
  }
  const npdf_value *xstm_v = npdf_value_dict_get_const(dict, "XRefStm");
  if (xstm_v && xstm_v->kind == NPDF_VALUE_NUMBER) {
    uint64_t off = (uint64_t)npdf_value_as_integer(xstm_v);
    if (off < doc->data_size) {
      npdf_q64_push(worklist, off);
    }
  }
}

/* ------------------------------------------------------------------ */
/* pointer-based digit parsing (bounded, unlike strtoull on a non-NUL
 * terminated buffer)                                                   */
/* ------------------------------------------------------------------ */

static const uint8_t *npdf_skip_ws_ptr(const uint8_t *p, const uint8_t *end) {
  while (p < end && npdf_is_ws(*p)) {
    p++;
  }
  return p;
}

static int npdf_parse_u64_digits(const uint8_t **p, const uint8_t *end,
                                 uint64_t *out) {
  const uint8_t *cur = *p;
  uint64_t value = 0;
  int has = 0;
  while (cur < end && cur[0] >= '0' && cur[0] <= '9') {
    value = value * 10 + (uint64_t)(cur[0] - '0');
    cur++;
    has = 1;
  }
  if (!has) {
    return 0;
  }
  *p = cur;
  *out = value;
  return 1;
}

static int npdf_parse_uint_ptr(const uint8_t **p, const uint8_t *end,
                               uint64_t *out) {
  *p = npdf_skip_ws_ptr(*p, end);
  return npdf_parse_u64_digits(p, end, out);
}

/* ------------------------------------------------------------------ */
/* object offset cache build (port of Pdf::build_object_offset_cache)  */
/* ------------------------------------------------------------------ */

static void npdf_store_entry(npdf_document *doc, uint32_t object_number,
                             uint16_t generation, uint64_t header_offset) {
  if (header_offset >= doc->data_size) {
    return;
  }
  size_t body_offset = 0;
  if (npdf_compute_object_body_offset(doc, (size_t)header_offset,
                                      object_number, generation,
                                      &body_offset)) {
    uint64_t key = ((uint64_t)object_number << 32) |
                   (uint64_t)generation;
    /* xref chain walked newest-first; first offset seen for an object wins. */
    if (!npdf_imap_contains(&doc->object_offsets, key)) {
      npdf_imap_set(&doc->object_offsets, key, body_offset, 0);
    }
  }
}

static int npdf_build_object_offset_cache(npdf_document *doc) {
  const uint8_t *begin = doc->data;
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
    if (memcmp(begin + pos, keyword, keyword_len) == 0) {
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
      if (memcmp(begin + i, "/Linearized", 11) == 0) {
        is_linearized = 1;
        break;
      }
    }
    if (is_linearized) {
      size_t xref_scan_limit = data_size < 65536 ? data_size : 65536;
      for (size_t i = 0; i + 10 < xref_scan_limit; ++i) {
        if (memcmp(begin + i, "/Type", 5) != 0) {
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
        if (memcmp(begin + j, "/XRef", 5) != 0) {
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

  npdf_q64 worklist;
  npdf_q64_init(&worklist);
  npdf_imap visited_offsets;
  npdf_imap_init(&visited_offsets);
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

    const uint8_t *ptr = begin + current_offset;

    /* --- traditional xref table --- */
    if (current_offset + 4 <= data_size && memcmp(ptr, "xref", 4) == 0) {
      const uint8_t *p = ptr + 4;
      p = npdf_skip_ws_ptr(p, end);

      while (p < end) {
        if (p[0] == '%') {
          while (p < end && *p != '\n' && *p != '\r') {
            p++;
          }
          p = npdf_skip_ws_ptr(p, end);
          continue;
        }

        if (p + 7 <= end && memcmp(p, "trailer", 7) == 0) {
          p += 7;
          p = npdf_skip_ws_ptr(p, end);
          size_t dict_offset = (size_t)(p - begin);
          npdf_parser pp;
          npdf_parser_init(&pp, doc->data, doc->data_size);
          pp.pos = dict_offset;
          uint8_t ch1, ch2;
          if (!npdf_parser_read(&pp, &ch1) || !npdf_parser_read(&pp, &ch2) ||
              ch1 != '<' || ch2 != '<') {
            npdf_q64_destroy(&worklist);
            npdf_imap_destroy(&visited_offsets);
            return 0;
          }
          npdf_value trailer_val;
          npdf_value_init(&trailer_val);
          npdf_value_set_dict(&trailer_val);
          if (!npdf_parse_dictionary(&pp, &trailer_val)) {
            npdf_value_destroy(&trailer_val);
            npdf_q64_destroy(&worklist);
            npdf_imap_destroy(&visited_offsets);
            return 0;
          }
          npdf_handle_trailer_offsets(doc, &trailer_val, &worklist);
          npdf_value_destroy(&trailer_val);
          /* Continue the outer worklist loop: Prev/XRefStm offsets were
           * pushed onto the worklist. */
          break;
        }

        uint64_t first_obj = 0;
        if (!npdf_parse_uint_ptr(&p, end, &first_obj)) {
          break;
        }
        uint64_t count = 0;
        if (!npdf_parse_uint_ptr(&p, end, &count) || count > 10000000ULL) {
          npdf_q64_destroy(&worklist);
          npdf_imap_destroy(&visited_offsets);
          return 0;
        }
        p = npdf_skip_ws_ptr(p, end);

        for (uint64_t i = 0; i < count; ++i) {
          if (p >= end) {
            npdf_q64_destroy(&worklist);
            npdf_imap_destroy(&visited_offsets);
            return 0;
          }
          uint64_t entry_offset = 0;
          if (!npdf_parse_u64_digits(&p, end, &entry_offset) ||
              entry_offset >= data_size) {
            npdf_q64_destroy(&worklist);
            npdf_imap_destroy(&visited_offsets);
            return 0;
          }
          if (p >= end || *p != ' ') {
            npdf_q64_destroy(&worklist);
            npdf_imap_destroy(&visited_offsets);
            return 0;
          }
          p++;
          uint64_t entry_gen = 0;
          if (!npdf_parse_u64_digits(&p, end, &entry_gen)) {
            npdf_q64_destroy(&worklist);
            npdf_imap_destroy(&visited_offsets);
            return 0;
          }
          if (p >= end || *p != ' ') {
            npdf_q64_destroy(&worklist);
            npdf_imap_destroy(&visited_offsets);
            return 0;
          }
          p++;
          if (p >= end) {
            npdf_q64_destroy(&worklist);
            npdf_imap_destroy(&visited_offsets);
            return 0;
          }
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

          if (entry_type == 'n') {
            npdf_store_entry(doc, (uint32_t)(first_obj + i),
                             (uint16_t)entry_gen, entry_offset);
            any_entries = 1;
          }
        }
        p = npdf_skip_ws_ptr(p, end);
      }
    } else {
      /* --- xref stream --- */
      npdf_parser pp;
      npdf_parser_init(&pp, doc->data, doc->data_size);
      pp.pos = (size_t)current_offset;

      npdf_value xref_obj;
      npdf_value_init(&xref_obj);
      if (!npdf_parse_indirect_object(&pp, &xref_obj)) {
        npdf_value_destroy(&xref_obj);
        continue;
      }

      if (xref_obj.kind != NPDF_VALUE_STREAM) {
        npdf_value_destroy(&xref_obj);
        continue;
      }

      npdf_value *dict = npdf_value_stream_dict(&xref_obj);
      const npdf_value *type_v = npdf_value_dict_get_const(dict, "Type");
      if (type_v && (type_v->kind != NPDF_VALUE_NAME ||
                     strcmp(npdf_value_name(type_v), "XRef") != 0)) {
        npdf_value_destroy(&xref_obj);
        continue;
      }

      const npdf_value *w_v = npdf_value_dict_get_const(dict, "W");
      if (!w_v || w_v->kind != NPDF_VALUE_ARRAY ||
          npdf_value_array_length(w_v) != 3) {
        npdf_value_destroy(&xref_obj);
        continue;
      }
      int w[3] = {0, 0, 0};
      int w_ok = 1;
      for (size_t i = 0; i < 3; ++i) {
        const npdf_value *item = npdf_value_array_get((npdf_value *)w_v, i);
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
        continue;
      }

      const npdf_value *size_v = npdf_value_dict_get_const(dict, "Size");
      if (!size_v || size_v->kind != NPDF_VALUE_NUMBER) {
        npdf_value_destroy(&xref_obj);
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
          continue;
        }
        for (size_t i = 0; i < arr_len; ++i) {
          const npdf_value *item = npdf_value_array_get((npdf_value *)index_v, i);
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

      npdf_decoded_stream decoded =
          npdf_document_decode_stream(doc, &xref_obj, 0, 0);
      if (!decoded.success) {
        npdf_decoded_stream_destroy(&decoded);
        npdf_value_destroy(&xref_obj);
        continue;
      }

      size_t pos = 0;
      const uint8_t *bytes = decoded.data;
      size_t bytes_len = decoded.size;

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

          if (type_field == 1) {
            npdf_store_entry(doc, (uint32_t)obj, (uint16_t)field3, field2);
            any_entries = 1;
          } else if (type_field == 2) {
            uint32_t stream_object = (uint32_t)field2;
            uint32_t index = (uint32_t)field3;
            uint64_t key = (uint64_t)obj << 32;
            npdf_imap_set(&doc->object_stream_entries, key, stream_object,
                          index);
            any_entries = 1;
          }
        }
      }

      npdf_decoded_stream_destroy(&decoded);
      npdf_handle_trailer_offsets(doc, dict, &worklist);
      npdf_value_destroy(&xref_obj);
    }
  }

  npdf_q64_destroy(&worklist);
  npdf_imap_destroy(&visited_offsets);

  int need_fallback = 0;
  if (!any_entries && npdf_imap_count(&doc->object_offsets) == 0 &&
      npdf_imap_count(&doc->object_stream_entries) == 0) {
    need_fallback = 1;
  }

  if (need_fallback) {
    /* Scan for the trailer dictionary backwards. */
    const char trailer_kw[] = "trailer";
    const size_t trailer_len = sizeof(trailer_kw) - 1;
    if (data_size >= trailer_len) {
      for (size_t pos = data_size - trailer_len;; --pos) {
        if (memcmp(begin + pos, trailer_kw, trailer_len) == 0) {
          size_t dict_offset = pos + trailer_len;
          while (dict_offset < data_size &&
                 npdf_is_ws(begin[dict_offset])) {
            dict_offset++;
          }
          npdf_parser pp;
          npdf_parser_init(&pp, doc->data, doc->data_size);
          pp.pos = dict_offset;
          uint8_t ch1, ch2;
          if (npdf_parser_read(&pp, &ch1) && npdf_parser_read(&pp, &ch2) &&
              ch1 == '<' && ch2 == '<') {
            npdf_value trailer_val;
            npdf_value_init(&trailer_val);
            npdf_value_set_dict(&trailer_val);
            if (npdf_parse_dictionary(&pp, &trailer_val)) {
              npdf_update_trailer(doc, &trailer_val);
            }
            npdf_value_destroy(&trailer_val);
          }
          break;
        }
        if (pos == 0) {
          break;
        }
      }
    }

    /* Scan the whole file for "N G obj" patterns. */
    const uint8_t *ptr = begin;
    while (ptr < end) {
      const uint8_t *start = ptr;
      if (!(ptr[0] >= '0' && ptr[0] <= '9')) {
        ++ptr;
        continue;
      }
      uint32_t obj = 0;
      while (ptr < end && ptr[0] >= '0' && ptr[0] <= '9') {
        obj = obj * 10 + (uint32_t)(ptr[0] - '0');
        ++ptr;
      }
      if (ptr >= end || !npdf_is_ws(*ptr)) {
        ptr = start + 1;
        continue;
      }
      ++ptr;
      if (ptr >= end || !(ptr[0] >= '0' && ptr[0] <= '9')) {
        ptr = start + 1;
        continue;
      }
      uint32_t gen = 0;
      while (ptr < end && ptr[0] >= '0' && ptr[0] <= '9') {
        gen = gen * 10 + (uint32_t)(ptr[0] - '0');
        ++ptr;
      }
      if (ptr >= end || !npdf_is_ws(*ptr)) {
        ptr = start + 1;
        continue;
      }
      const uint8_t *keyword_ptr = ptr;
      ++ptr;
      if (keyword_ptr + 3 >= end) {
        ptr = start + 1;
        continue;
      }
      if (memcmp(keyword_ptr, " obj", 4) != 0) {
        ptr = start + 1;
        continue;
      }
      const uint8_t *body_ptr = keyword_ptr + 4;
      while (body_ptr < end && npdf_is_ws(*body_ptr)) {
        ++body_ptr;
      }
      if (body_ptr >= end) {
        ptr = start + 1;
        continue;
      }
      uint64_t key = ((uint64_t)obj << 32) | (uint64_t)gen;
      npdf_imap_set(&doc->object_offsets, key, (uint64_t)(body_ptr - begin), 0);
      any_entries = 1;
      ptr = body_ptr;
    }

    if (doc->root == 0) {
      uint32_t catalog_obj = 0;
      size_t slot = 0;
      while (npdf_imap_first(&doc->object_offsets, &slot) ||
             slot != 0) {
        const npdf_imap_entry *e = npdf_imap_entry_at(&doc->object_offsets, slot);
        if (!npdf_imap_next(&doc->object_offsets, &slot)) {
          break;
        }
        uint32_t obj_num = (uint32_t)(e->key >> 32);
        uint64_t body_offset = e->v0;
        if (body_offset >= data_size) {
          continue;
        }
        size_t remaining = (size_t)(data_size - body_offset);
        size_t sample_len = remaining < 256 ? remaining : 256;
        /* Look for /Type /Catalog within the first 256 bytes. */
        for (size_t i = 0; i + 13 < sample_len; ++i) {
          if (memcmp(begin + body_offset + i, "/Type /Catalog", 14) == 0) {
            catalog_obj = obj_num;
            break;
          }
        }
        if (catalog_obj != 0) {
          break;
        }
      }
      if (catalog_obj != 0) {
        doc->root = catalog_obj;
      } else if (npdf_imap_count(&doc->object_offsets) > 0) {
        size_t s0 = 0;
        if (npdf_imap_first(&doc->object_offsets, &s0)) {
          doc->root = (uint32_t)(npdf_imap_entry_at(&doc->object_offsets, s0)->key >> 32);
        }
      }
    }

    if (doc->size == 0) {
      uint32_t max_obj = 0;
      size_t slot = 0;
      while (npdf_imap_first(&doc->object_offsets, &slot)) {
        if (!npdf_imap_next(&doc->object_offsets, &slot)) break;
        uint32_t obj_num = (uint32_t)(npdf_imap_entry_at(&doc->object_offsets, slot)->key >> 32);
        if (obj_num > max_obj) {
          max_obj = obj_num;
        }
      }
      if (max_obj > 0) {
        doc->size = max_obj + 1;
      }
    }
  }

  return any_entries &&
         (npdf_imap_count(&doc->object_offsets) > 0 ||
          npdf_imap_count(&doc->object_stream_entries) > 0);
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

static npdf_decode_params npdf_parse_decode_params(const npdf_value *params) {
  npdf_decode_params result;
  memset(&result, 0, sizeof(result));
  result.predictor = 1;
  result.colors = 1;
  result.bits_per_component = 8;
  result.columns = 1;
  result.early_change = 1;
  result.end_of_block = 1;

  if (!params || params->kind != NPDF_VALUE_DICT) {
    return result;
  }

  const npdf_value *v;
  v = npdf_value_dict_get_const(params, "Predictor");
  if (v && v->kind == NPDF_VALUE_NUMBER)
    result.predictor = npdf_decode_param_int(npdf_value_as_integer(v), 0, 15);
  v = npdf_value_dict_get_const(params, "Colors");
  if (v && v->kind == NPDF_VALUE_NUMBER)
    result.colors = npdf_decode_param_int(npdf_value_as_integer(v), 1, 32);
  v = npdf_value_dict_get_const(params, "BitsPerComponent");
  if (v && v->kind == NPDF_VALUE_NUMBER)
    result.bits_per_component = npdf_decode_param_int(npdf_value_as_integer(v), 1, 32);
  v = npdf_value_dict_get_const(params, "Columns");
  if (v && v->kind == NPDF_VALUE_NUMBER)
    result.columns = npdf_decode_param_int(npdf_value_as_integer(v), 1, 65535);
  v = npdf_value_dict_get_const(params, "EarlyChange");
  if (v && v->kind == NPDF_VALUE_NUMBER) result.early_change = npdf_value_as_integer(v) != 0;
  v = npdf_value_dict_get_const(params, "K");
  if (v && v->kind == NPDF_VALUE_NUMBER) result.k = (int)npdf_value_as_integer(v);
  v = npdf_value_dict_get_const(params, "EndOfLine");
  if (v && v->kind == NPDF_VALUE_BOOL) result.end_of_line = v->as.boolean;
  v = npdf_value_dict_get_const(params, "EncodedByteAlign");
  if (v && v->kind == NPDF_VALUE_BOOL) result.encoded_byte_align = v->as.boolean;
  v = npdf_value_dict_get_const(params, "EndOfBlock");
  if (v && v->kind == NPDF_VALUE_BOOL) result.end_of_block = v->as.boolean;
  v = npdf_value_dict_get_const(params, "BlackIs1");
  if (v && v->kind == NPDF_VALUE_BOOL) result.black_is_1 = v->as.boolean;
  v = npdf_value_dict_get_const(params, "Rows");
  if (v && v->kind == NPDF_VALUE_NUMBER) result.rows = (int)npdf_value_as_integer(v);
  v = npdf_value_dict_get_const(params, "DamagedRowsBeforeError");
  if (v && v->kind == NPDF_VALUE_NUMBER) result.damaged_rows_before_error = (int)npdf_value_as_integer(v);
  return result;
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
        strcmp(npdf_value_name(subtype_v), "Image") != 0) {
      return 0;
    }
    const npdf_value *width_v = npdf_value_dict_get_const(dict, "Width");
    if (!width_v || width_v->kind != NPDF_VALUE_NUMBER) return 0;
    int64_t width_i = npdf_value_as_integer(width_v);
    if (width_i <= 0 || (uint64_t)width_i > (uint64_t)SIZE_MAX) return 0;
    columns = (size_t)width_i;

    const npdf_value *mask_v = npdf_value_dict_get_const(dict, "ImageMask");
    int image_mask = mask_v && mask_v->kind == NPDF_VALUE_BOOL &&
                     mask_v->as.boolean;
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
        const npdf_value *kind = npdf_value_array_get((npdf_value *)cs_v, 0);
        if (kind && kind->kind == NPDF_VALUE_NAME &&
            strcmp(npdf_value_name(kind), "Indexed") == 0) {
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

static npdf_decoded_stream npdf_apply_single_filter(
    const char *filter_name, const uint8_t *data, size_t size,
    const npdf_decode_params *params, int dct_reduction,
    int *decoded_width, int *decoded_height, int *decoded_channels) {
  npdf_decoded_stream result;
  memset(&result, 0, sizeof(result));

  npdf_decode_result step = {0};
#ifdef NPDF_NO_IMAGES
  (void)dct_reduction; (void)decoded_width; (void)decoded_height; (void)decoded_channels;
#endif
  if (strcmp(filter_name, "FlateDecode") == 0 || strcmp(filter_name, "Fl") == 0) {
    step = npdf_decode_flate(data, size, params);
  } else if (strcmp(filter_name, "ASCII85Decode") == 0 || strcmp(filter_name, "A85") == 0) {
    step = npdf_decode_ascii85(data, size, params);
  } else if (strcmp(filter_name, "ASCIIHexDecode") == 0 || strcmp(filter_name, "AHx") == 0) {
    step = npdf_decode_asciihex(data, size, params);
  } else if (strcmp(filter_name, "LZWDecode") == 0 || strcmp(filter_name, "LZW") == 0) {
    step = npdf_decode_lzw(data, size, params);
  } else if (strcmp(filter_name, "RunLengthDecode") == 0 || strcmp(filter_name, "RL") == 0) {
    step = npdf_decode_runlength(data, size, params);
  }
#ifndef NPDF_NO_IMAGES
  else if (strcmp(filter_name, "CCITTFaxDecode") == 0 ||
             strcmp(filter_name, "CCF") == 0) {
    /* CCITT needs the image dimensions from the caller (DecodeParms). For
     * CCITTFaxDecode the Width/Height come from the image XObject dict, which
     * the filter layer does not see; without dimensions we cannot decode. */
    uint8_t *out_data = NULL;
    size_t out_len = 0;
    int rows = params ? params->rows : 0;
    int k = params ? params->k : 0;
    if (rows > 0 &&
        npdf_ccitt_decode(data, size, params->columns, rows, k,
                          params->end_of_line, params->encoded_byte_align,
                          params->black_is_1, &out_data, &out_len)) {
      result.data = out_data;
      result.size = out_len;
      result.success = 1;
      return result;
    }
    result.error = "CCITTFaxDecode: decode failed";
    return result;
  } else if (strcmp(filter_name, "DCTDecode") == 0 || strcmp(filter_name, "DCT") == 0) {
    /* Decode the JPEG to raw pixels. */
    uint8_t *pixels = NULL;
    size_t pixel_size = 0;
    if (npdf_dct_decode_reduced(data, size, dct_reduction, &pixels,
                                &pixel_size, decoded_width, decoded_height,
                                decoded_channels)) {
      result.data = pixels;
      result.size = pixel_size;
      result.success = 1;
      return result;
    }
    result.error = "DCTDecode: failed to decode JPEG data";
    return result;

  }
#endif
  else if (strcmp(filter_name, "JPXDecode") == 0 || strcmp(filter_name, "Crypt") == 0) {
    /* Pass-through codecs (JPX / identity crypt handled at the higher layer). */
    uint8_t *copy = npdf_copy_bytes(data, size);
    if (!copy) {
      result.error = "out of memory";
      return result;
    }
    result.data = copy;
    result.size = size;
    result.success = 1;
    return result;
  } else {
    result.error = "Unsupported filter type";
    return result;
  }

  result.data = step.data;
  result.size = step.length;
  result.success = step.success;
  result.error = step.success ? NULL : step.error;
  if (!step.success && step.data) {
    free(step.data);
  }
  return result;
}

/* ------------------------------------------------------------------ */
/* stream decode (port of decode_stream)                               */
/* ------------------------------------------------------------------ */

static npdf_decoded_stream npdf_document_decode_stream_impl(
    npdf_document *doc, const npdf_value *stream_obj, uint32_t obj_num,
    uint16_t gen, int dct_reduction, int *decoded_width, int *decoded_height,
    int *decoded_channels) {
  npdf_decoded_stream result;
  memset(&result, 0, sizeof(result));
  if (decoded_width) *decoded_width = 0;
  if (decoded_height) *decoded_height = 0;
  if (decoded_channels) *decoded_channels = 0;

  if (!stream_obj || stream_obj->kind != NPDF_VALUE_STREAM) {
    result.error = "decode_stream: not a stream object";
    return result;
  }

  /* Resolved streams retain the identity used by object-key encryption. */
  if (!obj_num && stream_obj->object_number) {
    obj_num = stream_obj->object_number;
    gen = stream_obj->generation;
  }
  const npdf_value *dict = npdf_value_stream_dict((npdf_value *)stream_obj);
  const uint8_t *current_data = npdf_value_stream_data(stream_obj);
  size_t current_size = npdf_value_stream_size(stream_obj);
  uint8_t *decrypted = NULL; /* owned when decryption happened */

  /* Detect a Crypt filter and its /Name parameter (used both for decryption
   * and for the filter chain). */
  int has_crypt_filter = 0;
  const char *crypt_filter_name = "Identity";
  {
    const npdf_value *flt_v = npdf_value_dict_get_const(dict, "Filter");
    if (flt_v && flt_v->kind == NPDF_VALUE_NAME) {
      if (strcmp(npdf_value_name(flt_v), "Crypt") == 0) {
        has_crypt_filter = 1;
      }
    } else if (flt_v && flt_v->kind == NPDF_VALUE_ARRAY) {
      size_t arr_len = npdf_value_array_length(flt_v);
      for (size_t i = 0; i < arr_len; ++i) {
        const npdf_value *item = npdf_value_array_get((npdf_value *)flt_v, i);
        if (item && item->kind == NPDF_VALUE_NAME &&
            strcmp(npdf_value_name(item), "Crypt") == 0) {
          has_crypt_filter = 1;
          const npdf_value *dp_v = npdf_value_dict_get_const(dict, "DecodeParms");
          const npdf_value *dp_val = NULL;
          if (dp_v && dp_v->kind == NPDF_VALUE_DICT) {
            dp_val = dp_v;
          } else if (dp_v && dp_v->kind == NPDF_VALUE_ARRAY &&
                     i < npdf_value_array_length(dp_v)) {
            dp_val = npdf_value_array_get((npdf_value *)dp_v, i);
          }
          if (dp_val && dp_val->kind == NPDF_VALUE_DICT) {
            const npdf_value *name_v =
                npdf_value_dict_get_const(dp_val, "Name");
            if (name_v && name_v->kind == NPDF_VALUE_NAME) {
              crypt_filter_name = npdf_value_name(name_v);
            }
          }
        }
      }
    }
  }

  /* Decrypt the stream bytes before decompression (skip xref streams and
   * Identity crypt filters). */
  if (doc->security.authenticated && doc->security.file_key_len > 0) {
    const npdf_value *type_v = npdf_value_dict_get_const(dict, "Type");
    int is_xref = type_v && type_v->kind == NPDF_VALUE_NAME &&
                  strcmp(npdf_value_name(type_v), "XRef") == 0;
    int identity =
        has_crypt_filter && npdf_security_filter_is_identity(&doc->security,
                                                             crypt_filter_name);
    if (!is_xref && !identity) {
      const char *effective_filter = has_crypt_filter ? crypt_filter_name : "";
      uint8_t *dec = NULL;
      size_t dec_len = 0;
      if (npdf_security_decrypt_stream(&doc->security, current_data,
                                       current_size, obj_num, gen,
                                       effective_filter, &dec, &dec_len)) {
        decrypted = dec;
        current_data = dec;
        current_size = dec_len;
      }
    }
  }

  const npdf_value *filter_v = npdf_value_dict_get_const(dict, "Filter");
  if (!filter_v) {
    /* Decryption already produced caller-owned storage. Transfer it directly
     * for an identity filter instead of allocating and copying it again. */
    result.data = decrypted ? decrypted
                            : npdf_copy_bytes(current_data, current_size);
    decrypted = NULL;
    if (!result.data) {
      result.error = "out of memory";
      return result;
    }
    result.size = current_size;
    result.success = 1;
    return result;
  }

  /* Build the list of filter names. */
  const char *filter_names[16];
  size_t filter_count = 0;
  if (filter_v->kind == NPDF_VALUE_NAME) {
    filter_names[filter_count++] = npdf_value_name(filter_v);
  } else if (filter_v->kind == NPDF_VALUE_ARRAY) {
    size_t arr_len = npdf_value_array_length(filter_v);
    for (size_t i = 0; i < arr_len; ++i) {
      const npdf_value *item = npdf_value_array_get((npdf_value *)filter_v, i);
      if (!item || item->kind != NPDF_VALUE_NAME) {
        free(decrypted);
        result.error = "decode_stream: Filter array contains non-name element";
        return result;
      }
      if (filter_count >= 16) {
        free(decrypted);
        result.error = "decode_stream: too many filters";
        return result;
      }
      filter_names[filter_count++] = npdf_value_name(item);
    }
  } else {
    free(decrypted);
    result.error = "decode_stream: Filter must be a name or array";
    return result;
  }

  /* An empty Filter array is the identity transform. It is unusual but valid
   * enough to handle consistently with a missing Filter entry. */
  if (filter_count == 0) {
    result.data = decrypted ? decrypted
                            : npdf_copy_bytes(current_data, current_size);
    decrypted = NULL;
    if (!result.data) {
      result.error = "out of memory";
      return result;
    }
    result.size = current_size;
    result.success = 1;
    return result;
  }

  /* Build per-filter decode parameters from DecodeParms. */
  npdf_decode_params params_list[16];
  size_t params_count = 0;
  const npdf_value *params_v = npdf_value_dict_get_const(dict, "DecodeParms");
  if (params_v && params_v->kind == NPDF_VALUE_DICT) {
    if (params_count < 16) {
      params_list[params_count++] = npdf_parse_decode_params(params_v);
    }
  } else if (params_v && params_v->kind == NPDF_VALUE_ARRAY) {
    size_t arr_len = npdf_value_array_length(params_v);
    for (size_t i = 0; i < arr_len; ++i) {
      const npdf_value *item = npdf_value_array_get((npdf_value *)params_v, i);
      if (params_count >= 16) {
        break;
      }
      if (item->kind == NPDF_VALUE_DICT) {
        params_list[params_count++] = npdf_parse_decode_params(item);
      } else if (item->kind == NPDF_VALUE_NULL) {
        npdf_decode_params def;
        memset(&def, 0, sizeof(def));
        def.predictor = 1;
        def.colors = 1;
        def.bits_per_component = 8;
        def.columns = 1;
        def.early_change = 1;
        def.end_of_block = 1;
        params_list[params_count++] = def;
      } else {
        free(decrypted);
        result.error = "decode_stream: DecodeParms array contains invalid element";
        return result;
      }
    }
  }
  while (params_count < filter_count) {
    npdf_decode_params def;
    memset(&def, 0, sizeof(def));
    def.predictor = 1;
    def.colors = 1;
    def.bits_per_component = 8;
    def.columns = 1;
    def.early_change = 1;
    def.end_of_block = 1;
    params_list[params_count++] = def;
  }
  for (size_t i = 0; i < params_count; ++i) {
    params_list[i].flate_context = doc->flate_context;
    if (strcmp(filter_names[i], "FlateDecode") == 0 ||
        strcmp(filter_names[i], "Fl") == 0) {
      params_list[i].expected_output_size =
          npdf_flate_output_hint(dict, &params_list[i]);
    }
  }

  /* Apply filters in sequence. */
  const uint8_t *cur = current_data;
  size_t cur_size = current_size;
  uint8_t *owned = NULL;

  for (size_t i = 0; i < filter_count; ++i) {
    npdf_decoded_stream step =
        npdf_apply_single_filter(filter_names[i], cur, cur_size,
                                 &params_list[i], dct_reduction,
                                 decoded_width, decoded_height,
                                 decoded_channels);
    if (!step.success) {
      free(owned);
      free(decrypted);
      result.error = step.error;
      return result;
    }
    free(owned);
    owned = step.data;
    cur = step.data;
    cur_size = step.size;
  }

  free(decrypted);
  result.data = owned;
  result.size = cur_size;
  result.success = 1;
  return result;
}

npdf_decoded_stream npdf_document_decode_stream(npdf_document *doc,
                                                const npdf_value *stream_obj,
                                                uint32_t obj_num,
                                                uint16_t gen) {
  return npdf_document_decode_stream_impl(doc, stream_obj, obj_num, gen, 1,
                                          NULL, NULL, NULL);
}

npdf_decoded_stream npdf_document_decode_stream_reduced_dct(
    npdf_document *doc, const npdf_value *stream_obj, uint32_t obj_num,
    uint16_t gen, int reduction, int *decoded_width, int *decoded_height,
    int *decoded_channels) {
  return npdf_document_decode_stream_impl(
      doc, stream_obj, obj_num, gen, reduction, decoded_width, decoded_height,
      decoded_channels);
}

void npdf_decoded_stream_destroy(npdf_decoded_stream *stream) {
  if (!stream) {
    return;
  }
  free(stream->data);
  memset(stream, 0, sizeof(*stream));
}

/* ------------------------------------------------------------------ */
/* object cache                                                        */
/* ------------------------------------------------------------------ */

#define NPDF_OBJECT_CACHE_MAX 1024
static int npdf_cache_object(npdf_document *doc, uint64_t key,
                             const npdf_value *value) {
  if (doc->cached_count >= NPDF_OBJECT_CACHE_MAX) {
    return 0;
  }
  if (doc->cached_count >= doc->cached_cap) {
    size_t new_cap = doc->cached_cap ? doc->cached_cap * 2 : 16;
    npdf_value *tmp =
        (npdf_value *)realloc(doc->cached_values, new_cap * sizeof(npdf_value));
    if (!tmp) {
      return 0;
    }
    doc->cached_values = tmp;
    doc->cached_cap = new_cap;
  }
  size_t index = doc->cached_count;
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

/* ------------------------------------------------------------------ */
/* object stream cache (LRU of decoded object streams)                 */
/* ------------------------------------------------------------------ */

static void npdf_osc_touch(npdf_document *doc, size_t idx) {
  size_t at = doc->osc_order_count;
  for (size_t i = 0; i < doc->osc_order_count; ++i) {
    if (doc->osc_order[i] == idx) {
      at = i;
      break;
    }
  }
  if (at == doc->osc_order_count) {
    if (doc->osc_order_count < doc->osc_capacity) {
      doc->osc_order[doc->osc_order_count++] = idx;
    }
    return;
  }
  /* Capacity is deliberately tiny (currently four). Calling the general
   * memmove runtime for a 0--24 byte LRU rotation costs more than the copies,
   * especially in WASM and for PDFs containing thousands of compressed
   * objects. */
  for (size_t i = at; i + 1 < doc->osc_order_count; ++i) {
    doc->osc_order[i] = doc->osc_order[i + 1];
  }
  doc->osc_order[doc->osc_order_count - 1] = idx;
}

static size_t npdf_osc_insert(npdf_document *doc, uint32_t stream_num,
                              uint8_t *data, size_t size) {
  size_t slot;
  if (doc->osc_count < doc->osc_capacity) {
    slot = doc->osc_count++;
  } else {
    slot = doc->osc_order[0];
    free(doc->osc_data[slot]);
  }
  doc->osc_data[slot] = data;
  doc->osc_size[slot] = size;
  doc->osc_stream_num[slot] = stream_num;
  npdf_imap_set(&doc->object_stream_cache, stream_num, slot, 0);
  npdf_osc_touch(doc, slot);
  return slot;
}

static int npdf_osc_get(npdf_document *doc, uint32_t stream_num,
                        const npdf_value *stream_value, uint8_t **out_data,
                        size_t *out_size) {
  const npdf_imap_entry *e =
      npdf_imap_get(&doc->object_stream_cache, (uint64_t)stream_num);
  if (e && e->v0 < doc->osc_capacity &&
      doc->osc_stream_num[e->v0] == stream_num) {
    npdf_osc_touch(doc, e->v0);
    *out_data = doc->osc_data[e->v0];
    *out_size = doc->osc_size[e->v0];
    return 1;
  }
  npdf_decoded_stream decoded =
      npdf_document_decode_stream(doc, stream_value, stream_num, 0);
  if (!decoded.success) {
    npdf_decoded_stream_destroy(&decoded);
    return 0;
  }
  size_t slot = npdf_osc_insert(doc, stream_num, decoded.data, decoded.size);
  *out_data = doc->osc_data[slot];
  *out_size = doc->osc_size[slot];
  return 1;
}

/* ------------------------------------------------------------------ */
/* object resolution                                                   */
/* ------------------------------------------------------------------ */

static int npdf_load_object_from_stream(npdf_document *doc,
                                        uint32_t object_number,
                                        uint16_t generation,
                                        uint32_t stream_object_number,
                                        uint32_t index, npdf_value *out) {
  if (!out) {
    return 0;
  }
  /* Compressed objects are always generation 0 per PDF spec. */
  if (generation != 0) {
    return npdf_load_object_from_stream(doc, object_number, 0,
                                        stream_object_number, index, out);
  }

  npdf_resolved_object stream_obj =
      npdf_document_load_object(doc, stream_object_number, 0);
  if (!stream_obj.success || stream_obj.value.kind != NPDF_VALUE_STREAM) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }

  npdf_value *dict = npdf_value_stream_dict(&stream_obj.value);
  npdf_value *n_v = npdf_value_dict_get(dict, "N");
  npdf_value *first_v = npdf_value_dict_get(dict, "First");
  if (!n_v || !first_v || n_v->kind != NPDF_VALUE_NUMBER ||
      first_v->kind != NPDF_VALUE_NUMBER) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }
  uint32_t object_count = (uint32_t)npdf_value_as_integer(n_v);
  uint32_t first_offset = (uint32_t)npdf_value_as_integer(first_v);
  if (object_count == 0 || index >= object_count) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }

  uint8_t *data = NULL;
  size_t size = 0;
  if (!npdf_osc_get(doc, stream_object_number, &stream_obj.value, &data, &size)) {
    npdf_resolved_object_destroy(&stream_obj);
    return 0;
  }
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

npdf_resolved_object npdf_document_load_object(npdf_document *doc,
                                               uint32_t obj_num, uint16_t gen) {
  npdf_resolved_object result;
  memset(&result, 0, sizeof(result));
  npdf_value_init(&result.value);

  uint64_t key = ((uint64_t)obj_num << 32) | (uint64_t)gen;

  /* Object cache. */
  const npdf_imap_entry *ce = npdf_imap_get(&doc->object_cache, key);
  if (ce) {
    result.success =
        npdf_value_copy(&result.value, &doc->cached_values[ce->v0]);
    if (!result.success) {
      result.error = "out of memory";
    }
    return result;
  }

  if (!doc->xref_built) {
    if (!npdf_build_object_offset_cache(doc)) {
      result.error = "failed to build xref offset cache";
      return result;
    }
    doc->xref_built = 1;
  }

  size_t body_offset = 0;
  int have_offset = 0;

  const npdf_imap_entry *oe = npdf_imap_get(&doc->object_offsets, key);
  if (!oe && gen != 0) {
    oe = npdf_imap_get(&doc->object_offsets, (uint64_t)obj_num << 32);
  }
  if (oe) {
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
        result.error = "Object stream resolution exceeded depth limit";
        return result;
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
        npdf_value_move(&result.value, &from_stream);
        result.success = 1;
        return result;
      }
      npdf_value_destroy(&from_stream);
      result.error = "Failed to load object from object stream";
      return result;
    }

    if (!npdf_find_indirect_object_body_offset(doc, obj_num, gen,
                                               &body_offset)) {
      result.error = "Failed to locate object";
      return result;
    }
  }

  npdf_parser p;
  npdf_parser_init(&p, doc->data, doc->data_size);
  p.borrow_stream_data = 1;
  p.pos = body_offset;

  if (!npdf_parser_skip_whitespace(&p)) {
    result.error = "Failed to prepare object stream";
    return result;
  }
  if (!npdf_parse_object(&p, &result.value)) {
    npdf_value_destroy(&result.value);
    npdf_value_init(&result.value);
    result.error = "Failed to parse object";
    return result;
  }
  if (!npdf_parser_skip_whitespace(&p)) {
    npdf_value_destroy(&result.value);
    npdf_value_init(&result.value);
    result.error = "Failed to parse object";
    return result;
  }
  if (!npdf_parser_consume_keyword(&p, "endobj")) {
    npdf_value_destroy(&result.value);
    npdf_value_init(&result.value);
    result.error = "Missing endobj for object";
    return result;
  }

  result.value.object_number = obj_num;
  result.value.generation = gen;
  result.success = 1;
  if (npdf_should_cache_resolved_object(&result.value)) {
    npdf_cache_object(doc, key, &result.value);
  }
  return result;
}

void npdf_resolved_object_destroy(npdf_resolved_object *result) {
  if (!result) {
    return;
  }
  npdf_value_destroy(&result->value);
  memset(result, 0, sizeof(*result));
}

/* ------------------------------------------------------------------ */
/* open / close / accessors                                            */
/* ------------------------------------------------------------------ */

static int npdf_open_parse_header(const uint8_t *addr, size_t size,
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

  doc->data = addr + pdf_offset;
  doc->data_size = size - pdf_offset;
  doc->version_major = (int)(doc->data[5] - '0');
  doc->version_minor = (int)(doc->data[7] - '0');
  return 1;
}

int npdf_document_open(const uint8_t *data, size_t size, npdf_document **out) {
  if (!out) {
    return 0;
  }
  *out = NULL;

  npdf_document *doc = (npdf_document *)calloc(1, sizeof(npdf_document));
  if (!doc) {
    return 0;
  }
  doc->last_error_kind = NPDF_ERROR_NONE;
  doc->flate_context = npdf_flate_context_create();
  doc->osc_capacity = NPDF_OBJECT_STREAM_CACHE_CAPACITY;
  npdf_imap_init(&doc->object_offsets);
  npdf_imap_init(&doc->object_stream_entries);
  npdf_imap_init(&doc->object_cache);
  npdf_imap_init(&doc->object_stream_cache);
  npdf_value_init(&doc->trailer);

  doc->osc_data = (uint8_t **)calloc(doc->osc_capacity, sizeof(uint8_t *));
  doc->osc_size = (size_t *)calloc(doc->osc_capacity, sizeof(size_t));
  doc->osc_stream_num = (uint32_t *)calloc(doc->osc_capacity, sizeof(uint32_t));
  doc->osc_order = (size_t *)calloc(doc->osc_capacity, sizeof(size_t));
  if (!doc->osc_data || !doc->osc_size || !doc->osc_stream_num ||
      !doc->osc_order) {
    npdf_document_close(doc);
    return 0;
  }

  if (!npdf_open_parse_header(data, size, doc)) {
    npdf_document_close(doc);
    return 0;
  }

  if (!npdf_build_object_offset_cache(doc)) {
    npdf_document_close(doc);
    return 0;
  }
  doc->xref_built = 1;

  npdf_security_init(&doc->security, doc);

  *out = doc;
  return 1;
}

void npdf_document_close(npdf_document *doc) {
  if (!doc) {
    return;
  }
  for (size_t i = 0; i < doc->cached_count; ++i) {
    npdf_value_destroy(&doc->cached_values[i]);
  }
  free(doc->cached_values);
  for (size_t i = 0; i < doc->osc_count; ++i) {
    free(doc->osc_data[i]);
  }
  free(doc->osc_data);
  free(doc->osc_size);
  free(doc->osc_stream_num);
  free(doc->osc_order);
  npdf_value_destroy(&doc->trailer);
  for (uint32_t i = 0; i < doc->outline_count; ++i) {
    npdf_outline_item_destroy(&doc->outline_items[i]);
  }
  free(doc->outline_items);
  free(doc->page_obj_numbers);
  for (uint32_t i = 0; i < doc->named_dest_count; ++i) {
    npdf_named_destination_destroy(&doc->named_dests[i]);
  }
  free(doc->named_dests);
  for (uint32_t i = 0; i < doc->page_label_count; ++i) {
    npdf_page_label_destroy(&doc->page_labels[i]);
  }
  free(doc->page_labels);
  npdf_imap_destroy(&doc->object_offsets);
  npdf_imap_destroy(&doc->object_stream_entries);
  npdf_imap_destroy(&doc->object_cache);
  npdf_imap_destroy(&doc->object_stream_cache);
  npdf_flate_context_destroy(doc->flate_context);
  free(doc);
}

int npdf_document_version_major(const npdf_document *doc) {
  return doc->version_major;
}

int npdf_document_version_minor(const npdf_document *doc) {
  return doc->version_minor;
}

int npdf_document_is_encrypted(const npdf_document *doc) {
  /* A document is "encrypted" from the consumer's viewpoint when it requires
   * decryption that we cannot perform (no authenticated security handler). */
  if (doc->encrypt == 0) {
    return 0;
  }
  return !(doc->security.authenticated && doc->security.file_key_len > 0);
}

size_t npdf_document_size(const npdf_document *doc) { return doc->size; }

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

const npdf_value *npdf_document_trailer(const npdf_document *doc) {
  if (doc->trailer.kind != NPDF_VALUE_DICT) {
    return NULL;
  }
  return &doc->trailer;
}

npdf_error_kind npdf_document_last_error_kind(const npdf_document *doc) {
  return doc->last_error_kind;
}

const char *npdf_document_last_error(const npdf_document *doc) {
  return doc->last_error[0] ? doc->last_error : NULL;
}

/* ------------------------------------------------------------------ */
/* page tree                                                           */
/* ------------------------------------------------------------------ */

static int npdf_pages_walk(npdf_document *doc, npdf_value *node,
                           uint32_t want, uint32_t *cur, npdf_value *out,
                           uint32_t *count, int depth, npdf_imap *visited) {
  if (depth > 32) {
    return 0;
  }
  const npdf_value *type_v = npdf_value_dict_get_const(node, "Type");
  if (type_v && type_v->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(type_v), "Page") == 0) {
    if (count) {
      (*count)++;
    }
    if (out && *cur == want) {
      npdf_value_copy(out, node);
      return 1;
    }
    (*cur)++;
    return 0;
  }
  const npdf_value *kids_v = npdf_value_dict_get_const(node, "Kids");
  if (!kids_v || kids_v->kind != NPDF_VALUE_ARRAY) {
    return 0;
  }
  size_t n = npdf_value_array_length(kids_v);
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *kid = npdf_value_array_get((npdf_value *)kids_v, i);
    if (!kid || kid->kind != NPDF_VALUE_REFERENCE) {
      continue;
    }
    /* Skip kids we already visited (DAG amplification / cycle defense). */
    if (npdf_imap_contains(visited, (uint64_t)kid->as.ref.object_number)) {
      continue;
    }
    npdf_imap_set(visited, (uint64_t)kid->as.ref.object_number, 0, 0);
    npdf_resolved_object ro = npdf_document_load_object(
        doc, kid->as.ref.object_number, kid->as.ref.generation);
    if (!ro.success) {
      npdf_resolved_object_destroy(&ro);
      continue;
    }
    if (ro.value.kind == NPDF_VALUE_DICT) {
      const char *inherited[] = {"Resources", "MediaBox", "CropBox", "Rotate"};
      for (size_t k = 0; k < 4; ++k) {
        const npdf_value *v = npdf_value_dict_get_const(node, inherited[k]);
        if (v && !npdf_value_dict_get_const(&ro.value, inherited[k])) {
          npdf_value copy; npdf_value_init(&copy);
          if (npdf_value_copy(&copy, v)) npdf_value_dict_set(&ro.value, inherited[k], &copy);
          npdf_value_destroy(&copy);
        }
      }
      if (npdf_pages_walk(doc, &ro.value, want, cur, out, count, depth + 1,
                          visited)) {
        npdf_resolved_object_destroy(&ro);
        return 1;
      }
    }
    npdf_resolved_object_destroy(&ro);
  }
  return 0;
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
  npdf_resolved_object root = npdf_document_load_object(doc, root_num, 0);
  if (!root.success || root.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  const npdf_value *pv = npdf_value_dict_get_const(&root.value, "Pages");
  if (!pv || pv->kind != NPDF_VALUE_REFERENCE) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  npdf_resolved_object pages = npdf_document_load_object(
      doc, pv->as.ref.object_number, pv->as.ref.generation);
  int ok = 0;
  if (pages.success && pages.value.kind == NPDF_VALUE_DICT) {
    npdf_value_move(out_pages, &pages.value);
    ok = 1;
  }
  npdf_resolved_object_destroy(&pages);
  npdf_resolved_object_destroy(&root);
  return ok;
}

uint32_t npdf_document_page_count(npdf_document *doc) {
  npdf_value pages;
  if (!npdf_document_get_pages(doc, &pages)) {
    return 0;
  }
  npdf_imap visited;
  npdf_imap_init(&visited);
  uint32_t count = 0;
  uint32_t cur = 0;
  npdf_pages_walk(doc, &pages, 0, &cur, NULL, &count, 0, &visited);
  npdf_imap_destroy(&visited);
  npdf_value_destroy(&pages);
  return count;
}

int npdf_document_get_page(npdf_document *doc, uint32_t index,
                           npdf_value *out_page) {
  if (!doc || !out_page) {
    return 0;
  }
  npdf_value_init(out_page);
  npdf_value pages;
  if (!npdf_document_get_pages(doc, &pages)) {
    return 0;
  }
  npdf_imap visited;
  npdf_imap_init(&visited);
  uint32_t cur = 0;
  int ok = npdf_pages_walk(doc, &pages, index, &cur, out_page, NULL, 0,
                           &visited);
  npdf_imap_destroy(&visited);
  npdf_value_destroy(&pages);
  if (!ok) {
    npdf_value_destroy(out_page);
    npdf_value_init(out_page);
  }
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
  npdf_resolved_object info = npdf_document_load_object(doc, info_num, 0);
  if (!info.success || info.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&info);
    return 0;
  }
  npdf_value_move(out_info, &info.value);
  return 1;
}

/* ------------------------------------------------------------------ */
/* document outline (bookmarks)                                        */
/* ------------------------------------------------------------------ */

void npdf_outline_item_destroy(npdf_outline_item *item) {
  if (!item) {
    return;
  }
  free(item->title);
  memset(item, 0, sizeof(*item));
  item->dest_page = 0xFFFFFFFF;
}

/* Collect page object numbers in document order (lazily cached). */
static void npdf_collect_page_objects(npdf_document *doc, npdf_value *node,
                                      int depth) {
  if (depth > 32) {
    return;
  }
  const npdf_value *type_v = npdf_value_dict_get_const(node, "Type");
  if (type_v && type_v->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(type_v), "Page") == 0) {
    if (doc->page_obj_count >= doc->page_obj_cap) {
      size_t nc = doc->page_obj_cap ? doc->page_obj_cap * 2 : 16;
      uint32_t *tmp = (uint32_t *)realloc(doc->page_obj_numbers,
                                          nc * sizeof(uint32_t));
      if (!tmp) {
        return;
      }
      doc->page_obj_numbers = tmp;
      doc->page_obj_cap = (uint32_t)nc;
    }
    doc->page_obj_numbers[doc->page_obj_count++] = node->object_number;
    return;
  }
  const npdf_value *kids_v = npdf_value_dict_get_const(node, "Kids");
  if (!kids_v || kids_v->kind != NPDF_VALUE_ARRAY) {
    return;
  }
  size_t n = npdf_value_array_length(kids_v);
  for (size_t i = 0; i < n; ++i) {
    const npdf_value *kid = npdf_value_array_get((npdf_value *)kids_v, i);
    if (!kid || kid->kind != NPDF_VALUE_REFERENCE) {
      continue;
    }
    npdf_resolved_object ro = npdf_document_load_object(
        doc, kid->as.ref.object_number, kid->as.ref.generation);
    if (!ro.success) {
      npdf_resolved_object_destroy(&ro);
      continue;
    }
    if (ro.value.kind == NPDF_VALUE_DICT) {
      npdf_collect_page_objects(doc, &ro.value, depth + 1);
    }
    npdf_resolved_object_destroy(&ro);
  }
}

/* 0-based page index for a page object number, or 0xFFFFFFFF. */
uint32_t npdf_document_page_index_of_object(npdf_document *doc,
                                            uint32_t object_number) {
  if (!doc->page_obj_built) {
    doc->page_obj_built = 1;
    npdf_value pages;
    if (npdf_document_get_pages(doc, &pages)) {
      npdf_collect_page_objects(doc, &pages, 0);
      npdf_value_destroy(&pages);
    }
  }
  for (uint32_t i = 0; i < doc->page_obj_count; ++i) {
    if (doc->page_obj_numbers[i] == object_number) {
      return i;
    }
  }
  return 0xFFFFFFFF;
}

/* Read an outline item's /Title, resolving an indirect reference. */
static int npdf_outline_read_title(npdf_document *doc, const npdf_value *dict,
                                   npdf_outline_item *item) {
  const npdf_value *title = npdf_value_dict_get_const(dict, "Title");
  if (!title) {
    return 1;
  }
  if (title->kind == NPDF_VALUE_STRING) {
    item->title = (uint8_t *)malloc(npdf_value_string_size(title) + 1);
    if (!item->title) {
      return 0;
    }
    if (npdf_value_string_size(title) > 0) {
      memcpy(item->title, npdf_value_string_data(title),
             npdf_value_string_size(title));
    }
    item->title_len = npdf_value_string_size(title);
    item->title[item->title_len] = '\0';
    return 1;
  }
  if (title->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro = npdf_document_load_object(
        doc, title->as.ref.object_number, title->as.ref.generation);
    if (ro.success && ro.value.kind == NPDF_VALUE_STRING) {
      item->title = (uint8_t *)malloc(npdf_value_string_size(&ro.value) + 1);
      if (!item->title) {
        npdf_resolved_object_destroy(&ro);
        return 0;
      }
      if (npdf_value_string_size(&ro.value) > 0) {
        memcpy(item->title, npdf_value_string_data(&ro.value),
               npdf_value_string_size(&ro.value));
      }
      item->title_len = npdf_value_string_size(&ro.value);
      item->title[item->title_len] = '\0';
    }
    npdf_resolved_object_destroy(&ro);
  }
  return 1;
}

/* Resolve a destination to a 0-based page index (via /Dest or /A /D). */
static uint32_t npdf_outline_dest_page(npdf_document *doc,
                                       const npdf_value *dict) {  const npdf_value *dest = npdf_value_dict_get_const(dict, "Dest");
  if (dest && dest->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(dest) > 0) {
    const npdf_value *first = npdf_value_array_get((npdf_value *)dest, 0);
    if (first && first->kind == NPDF_VALUE_REFERENCE) {
      return npdf_document_page_index_of_object(doc, first->as.ref.object_number);
    }
  }
  const npdf_value *action = npdf_value_dict_get_const(dict, "A");
  if (action && action->kind == NPDF_VALUE_DICT) {
    const npdf_value *s = npdf_value_dict_get_const(action, "S");
    const npdf_value *d = npdf_value_dict_get_const(action, "D");
    if (s && s->kind == NPDF_VALUE_NAME && strcmp(npdf_value_name(s), "GoTo") == 0 &&
        d && d->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(d) > 0) {
      const npdf_value *first = npdf_value_array_get((npdf_value *)d, 0);
      if (first && first->kind == NPDF_VALUE_REFERENCE) {
        return npdf_document_page_index_of_object(doc, first->as.ref.object_number);
      }
    }
  }
  return 0xFFFFFFFF;
}

static int npdf_outline_walk(npdf_document *doc, const npdf_value *item_dict,
                             uint32_t depth);

/* Walk a chain of /Next siblings starting at `first_ref`. */
static void npdf_outline_walk_siblings(npdf_document *doc, const npdf_value *first_ref,
                                       uint32_t depth) {
  if (!first_ref || first_ref->kind != NPDF_VALUE_REFERENCE) {
    return;
  }
  uint32_t num = first_ref->as.ref.object_number;
  uint16_t gen = first_ref->as.ref.generation;
  int guard = 0;
  while (guard++ < 100000) {
    npdf_resolved_object ro = npdf_document_load_object(doc, num, gen);
    if (!ro.success || ro.value.kind != NPDF_VALUE_DICT) {
      npdf_resolved_object_destroy(&ro);
      break;
    }
    const npdf_value *next = npdf_value_dict_get_const(&ro.value, "Next");
    uint32_t next_num = 0;
    uint16_t next_gen = 0;
    int has_next = 0;
    if (next && next->kind == NPDF_VALUE_REFERENCE) {
      next_num = next->as.ref.object_number;
      next_gen = next->as.ref.generation;
      has_next = 1;
    }
    npdf_outline_walk(doc, &ro.value, depth);
    npdf_resolved_object_destroy(&ro);
    if (!has_next) {
      break;
    }
    num = next_num;
    gen = next_gen;
  }
}

static int npdf_outline_walk(npdf_document *doc, const npdf_value *item_dict,
                             uint32_t depth) {
  if (depth > 64 || doc->outline_count >= 100000) {
    return 0;
  }
  /* append this item */
  if (doc->outline_count >= doc->outline_cap) {
    size_t nc = doc->outline_cap ? doc->outline_cap * 2 : 32;
    npdf_outline_item *tmp =
        (npdf_outline_item *)realloc(doc->outline_items, nc * sizeof(npdf_outline_item));
    if (!tmp) {
      return 0;
    }
    doc->outline_items = tmp;
    doc->outline_cap = (uint32_t)nc;
  }
  npdf_outline_item *item = &doc->outline_items[doc->outline_count];
  memset(item, 0, sizeof(*item));
  item->dest_page = 0xFFFFFFFF;
  item->depth = depth;
  npdf_outline_read_title(doc, item_dict, item);
  item->dest_page = npdf_outline_dest_page(doc, item_dict);
  doc->outline_count++;

  /* children via /First (a chain of siblings) */
  const npdf_value *first = npdf_value_dict_get_const(item_dict, "First");
  if (first && first->kind == NPDF_VALUE_REFERENCE) {
    npdf_outline_walk_siblings(doc, first, depth + 1);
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
  npdf_resolved_object root = npdf_document_load_object(doc, root_num, 0);
  if (!root.success || root.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  const npdf_value *ov = npdf_value_dict_get_const(&root.value, "Outlines");
  if (!ov || ov->kind != NPDF_VALUE_REFERENCE) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  npdf_resolved_object outlines =
      npdf_document_load_object(doc, ov->as.ref.object_number, 0);
  if (!outlines.success || outlines.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&outlines);
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  const npdf_value *type_v = npdf_value_dict_get_const(&outlines.value, "Type");
  if (type_v && type_v->kind == NPDF_VALUE_NAME &&
      strcmp(npdf_value_name(type_v), "Outlines") != 0) {
    npdf_resolved_object_destroy(&outlines);
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  const npdf_value *first = npdf_value_dict_get_const(&outlines.value, "First");
  if (first && first->kind == NPDF_VALUE_REFERENCE) {
    npdf_outline_walk_siblings(doc, first, 0);
  }
  npdf_resolved_object_destroy(&outlines);
  npdf_resolved_object_destroy(&root);
  return doc->outline_count;
}

int npdf_document_get_outline(npdf_document *doc, uint32_t index,
                              npdf_outline_item *out) {
  if (!doc || !out) {
    return 0;
  }
  memset(out, 0, sizeof(*out));
  out->dest_page = 0xFFFFFFFF;
  npdf_document_outline_count(doc);
  if (index >= doc->outline_count) {
    return 0;
  }
  const npdf_outline_item *src = &doc->outline_items[index];
  if (src->title) {
    out->title = (uint8_t *)malloc(src->title_len + 1);
    if (!out->title) {
      return 0;
    }
    memcpy(out->title, src->title, src->title_len);
    out->title[src->title_len] = '\0';
    out->title_len = src->title_len;
  }
  out->depth = src->depth;
  out->dest_page = src->dest_page;
  return 1;
}

/* ------------------------------------------------------------------ */
/* named destinations                                                  */
/* ------------------------------------------------------------------ */

void npdf_named_destination_destroy(npdf_named_destination *d) {
  if (!d) {
    return;
  }
  free(d->name);
  memset(d, 0, sizeof(*d));
  d->page_index = 0xFFFFFFFF;
}

static int npdf_named_dest_append(npdf_document *doc, const char *name,
                                  const npdf_value *dest) {
  uint32_t page = 0xFFFFFFFF;
  if (dest && dest->kind == NPDF_VALUE_ARRAY &&
      npdf_value_array_length(dest) > 0) {
    const npdf_value *first = npdf_value_array_get((npdf_value *)dest, 0);
    if (first && first->kind == NPDF_VALUE_REFERENCE) {
      page = npdf_document_page_index_of_object(doc, first->as.ref.object_number);
    }
  }
  if (doc->named_dest_count >= doc->named_dest_cap) {
    size_t nc = doc->named_dest_cap ? doc->named_dest_cap * 2 : 16;
    npdf_named_destination *tmp =
        (npdf_named_destination *)realloc(doc->named_dests,
                                          nc * sizeof(npdf_named_destination));
    if (!tmp) {
      return 0;
    }
    doc->named_dests = tmp;
    doc->named_dest_cap = (uint32_t)nc;
  }
  npdf_named_destination *nd = &doc->named_dests[doc->named_dest_count];
  memset(nd, 0, sizeof(*nd));
  nd->page_index = 0xFFFFFFFF;
  nd->name = (char *)malloc(strlen(name) + 1);
  if (!nd->name) {
    return 0;
  }
  strcpy(nd->name, name);
  nd->page_index = page;
  doc->named_dest_count++;
  return 1;
}

/* Collect all [name, dest] pairs from a name-tree node (recursively). */
static void npdf_name_tree_collect(npdf_document *doc, const npdf_value *node,
                                   int depth, npdf_imap *visited) {
  if (!node || node->kind != NPDF_VALUE_DICT || depth > 64) {
    return;
  }
  const npdf_value *kids = npdf_value_dict_get_const(node, "Kids");
  if (kids && kids->kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(kids);
    for (size_t i = 0; i < n; ++i) {
      const npdf_value *kid = npdf_value_array_get((npdf_value *)kids, i);
      if (!kid || kid->kind != NPDF_VALUE_REFERENCE) {
        continue;
      }
      /* Cycle / DAG-amplification defense. */
      if (npdf_imap_contains(visited, (uint64_t)kid->as.ref.object_number)) {
        continue;
      }
      npdf_imap_set(visited, (uint64_t)kid->as.ref.object_number, 0, 0);
      npdf_resolved_object ro = npdf_document_load_object(
          doc, kid->as.ref.object_number, kid->as.ref.generation);
      if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
        npdf_name_tree_collect(doc, &ro.value, depth + 1, visited);
      }
      npdf_resolved_object_destroy(&ro);
    }
    return;
  }
  const npdf_value *names = npdf_value_dict_get_const(node, "Names");
  if (!names || names->kind != NPDF_VALUE_ARRAY) {
    return;
  }
  size_t n = npdf_value_array_length(names);
  for (size_t i = 0; i + 1 < n; i += 2) {
    const npdf_value *name = npdf_value_array_get((npdf_value *)names, i);
    const npdf_value *dest = npdf_value_array_get((npdf_value *)names, i + 1);
    if (!name || name->kind != NPDF_VALUE_STRING) {
      continue;
    }
    /* name is a byte string; treat as C string */
    char buf[512];
    size_t nl = npdf_value_string_size(name);
    if (nl >= sizeof(buf)) {
      nl = sizeof(buf) - 1;
    }
    memcpy(buf, npdf_value_string_data(name), nl);
    buf[nl] = '\0';
    npdf_named_dest_append(doc, buf, dest);
  }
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
  npdf_resolved_object root = npdf_document_load_object(doc, root_num, 0);
  if (!root.success || root.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  npdf_imap visited;
  npdf_imap_init(&visited);
  const npdf_value *names = npdf_value_dict_get_const(&root.value, "Names");
  if (names && names->kind == NPDF_VALUE_DICT) {
    const npdf_value *dests = npdf_value_dict_get_const(names, "Dests");
    if (dests && dests->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object dt = npdf_document_load_object(
          doc, dests->as.ref.object_number, dests->as.ref.generation);
      if (dt.success && dt.value.kind == NPDF_VALUE_DICT) {
        npdf_imap_set(&visited, (uint64_t)dests->as.ref.object_number, 0, 0);
        npdf_name_tree_collect(doc, &dt.value, 0, &visited);
      }
      npdf_resolved_object_destroy(&dt);
    } else if (dests && dests->kind == NPDF_VALUE_DICT) {
      npdf_name_tree_collect(doc, dests, 0, &visited);
    }
  }
  npdf_imap_destroy(&visited);
  npdf_resolved_object_destroy(&root);
  return doc->named_dest_count;
}

int npdf_document_get_named_destination(npdf_document *doc, uint32_t index,
                                        npdf_named_destination *out) {
  if (!doc || !out) {
    return 0;
  }
  memset(out, 0, sizeof(*out));
  out->page_index = 0xFFFFFFFF;
  npdf_document_named_destination_count(doc);
  if (index >= doc->named_dest_count) {
    return 0;
  }
  const npdf_named_destination *src = &doc->named_dests[index];
  out->name = (char *)malloc(strlen(src->name) + 1);
  if (!out->name) {
    return 0;
  }
  strcpy(out->name, src->name);
  out->page_index = src->page_index;
  return 1;
}

/* ------------------------------------------------------------------ */
/* page labels                                                         */
/* ------------------------------------------------------------------ */

void npdf_page_label_destroy(npdf_page_label *label) {
  if (!label) {
    return;
  }
  free(label->prefix);
  memset(label, 0, sizeof(*label));
}

static npdf_page_label_style npdf_label_style(const char *name) {
  if (strcmp(name, "D") == 0) return NPDF_PAGE_LABEL_DECIMAL;
  if (strcmp(name, "R") == 0) return NPDF_PAGE_LABEL_UPPERCASE_ROMAN;
  if (strcmp(name, "r") == 0) return NPDF_PAGE_LABEL_LOWERCASE_ROMAN;
  if (strcmp(name, "A") == 0) return NPDF_PAGE_LABEL_UPPERCASE_LETTERS;
  if (strcmp(name, "a") == 0) return NPDF_PAGE_LABEL_LOWERCASE_LETTERS;
  return NPDF_PAGE_LABEL_NONE;
}

static int npdf_page_label_append(npdf_document *doc, uint32_t page_index,
                                  const npdf_value *dict) {
  if (doc->page_label_count >= doc->page_label_cap) {
    size_t nc = doc->page_label_cap ? doc->page_label_cap * 2 : 8;
    npdf_page_label *tmp =
        (npdf_page_label *)realloc(doc->page_labels, nc * sizeof(npdf_page_label));
    if (!tmp) {
      return 0;
    }
    doc->page_labels = tmp;
    doc->page_label_cap = (uint32_t)nc;
  }
  npdf_page_label *pl = &doc->page_labels[doc->page_label_count];
  memset(pl, 0, sizeof(*pl));
  pl->style = NPDF_PAGE_LABEL_NONE;
  pl->start_value = 1;
  pl->page_index = page_index;
  if (dict && dict->kind == NPDF_VALUE_DICT) {
    const npdf_value *s = npdf_value_dict_get_const(dict, "S");
    if (s && s->kind == NPDF_VALUE_NAME) {
      pl->style = npdf_label_style(npdf_value_name(s));
    }
    const npdf_value *p = npdf_value_dict_get_const(dict, "P");
    if (p && p->kind == NPDF_VALUE_STRING) {
      size_t len = npdf_value_string_size(p);
      pl->prefix = (char *)malloc(len + 1);
      if (pl->prefix) {
        memcpy(pl->prefix, npdf_value_string_data(p), len);
        pl->prefix[len] = '\0';
      }
    }
    const npdf_value *st = npdf_value_dict_get_const(dict, "St");
    if (st && st->kind == NPDF_VALUE_NUMBER) {
      pl->start_value = (uint32_t)npdf_value_as_integer(st);
    }
  }
  doc->page_label_count++;
  return 1;
}

static void npdf_number_tree_collect(npdf_document *doc, const npdf_value *node,
                                     int depth, npdf_imap *visited) {
  if (!node || node->kind != NPDF_VALUE_DICT || depth > 64) {
    return;
  }
  const npdf_value *kids = npdf_value_dict_get_const(node, "Kids");
  if (kids && kids->kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(kids);
    for (size_t i = 0; i < n; ++i) {
      const npdf_value *kid = npdf_value_array_get((npdf_value *)kids, i);
      if (!kid || kid->kind != NPDF_VALUE_REFERENCE) {
        continue;
      }
      /* Cycle / DAG-amplification defense. */
      if (npdf_imap_contains(visited, (uint64_t)kid->as.ref.object_number)) {
        continue;
      }
      npdf_imap_set(visited, (uint64_t)kid->as.ref.object_number, 0, 0);
      npdf_resolved_object ro = npdf_document_load_object(
          doc, kid->as.ref.object_number, kid->as.ref.generation);
      if (ro.success && ro.value.kind == NPDF_VALUE_DICT) {
        npdf_number_tree_collect(doc, &ro.value, depth + 1, visited);
      }
      npdf_resolved_object_destroy(&ro);
    }
    return;
  }
  const npdf_value *nums = npdf_value_dict_get_const(node, "Nums");
  if (!nums || nums->kind != NPDF_VALUE_ARRAY) {
    return;
  }
  size_t n = npdf_value_array_length(nums);
  for (size_t i = 0; i + 1 < n; i += 2) {
    const npdf_value *idx = npdf_value_array_get((npdf_value *)nums, i);
    const npdf_value *dict = npdf_value_array_get((npdf_value *)nums, i + 1);
    if (!idx || idx->kind != NPDF_VALUE_NUMBER) {
      continue;
    }
    int64_t page_index = npdf_value_as_integer(idx);
    if (page_index < 0 || (uint64_t)page_index > UINT32_MAX) {
      continue;
    }
    npdf_page_label_append(doc, (uint32_t)page_index, dict);
  }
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
  npdf_resolved_object root = npdf_document_load_object(doc, root_num, 0);
  if (!root.success || root.value.kind != NPDF_VALUE_DICT) {
    npdf_resolved_object_destroy(&root);
    return 0;
  }
  npdf_imap visited;
  npdf_imap_init(&visited);
  const npdf_value *pl = npdf_value_dict_get_const(&root.value, "PageLabels");
  if (pl && pl->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object plo = npdf_document_load_object(
        doc, pl->as.ref.object_number, pl->as.ref.generation);
    if (plo.success && plo.value.kind == NPDF_VALUE_DICT) {
      npdf_imap_set(&visited, (uint64_t)pl->as.ref.object_number, 0, 0);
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
  memset(out, 0, sizeof(*out));
  npdf_document_page_label_count(doc);
  if (index >= doc->page_label_count) {
    return 0;
  }
  const npdf_page_label *src = &doc->page_labels[index];
  out->style = src->style;
  out->start_value = src->start_value;
  out->page_index = src->page_index;
  if (src->prefix) {
    out->prefix = (char *)malloc(strlen(src->prefix) + 1);
    if (!out->prefix) {
      return 0;
    }
    strcpy(out->prefix, src->prefix);
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* page annotations                                                    */
/* ------------------------------------------------------------------ */

void npdf_annotation_destroy(npdf_annotation *a) {
  if (!a) {
    return;
  }
  free(a->contents);
  free(a->uri);
  memset(a, 0, sizeof(*a));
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

static npdf_annotation_action_type npdf_annotation_action_from_dict(
    npdf_document *doc, const npdf_value *dict, char **out_uri) {
  *out_uri = NULL;
  if (!dict || dict->kind != NPDF_VALUE_DICT) {
    return NPDF_ANNOTATION_ACTION_NONE;
  }
  const npdf_value *s = npdf_value_dict_get_const(dict, "S");
  if (!s || s->kind != NPDF_VALUE_NAME) {
    return NPDF_ANNOTATION_ACTION_NONE;
  }
  const char *sn = npdf_value_name(s);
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
      size_t len = npdf_value_string_size(uri);
      *out_uri = (char *)malloc(len + 1);
      if (*out_uri) {
        memcpy(*out_uri, npdf_value_string_data(uri), len);
        (*out_uri)[len] = '\0';
      }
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
  memset(out, 0, sizeof(*out));
  if (!dict || dict->kind != NPDF_VALUE_DICT) {
    out->type = NPDF_ANNOTATION_UNKNOWN;
    return;
  }
  const npdf_value *sub = npdf_value_dict_get_const(dict, "Subtype");
  out->type = (sub && sub->kind == NPDF_VALUE_NAME)
                  ? npdf_annotation_type_from_name(npdf_value_name(sub))
                  : NPDF_ANNOTATION_UNKNOWN;

  const npdf_value *rect = npdf_value_dict_get_const(dict, "Rect");
  if (rect && rect->kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(rect);
    for (size_t i = 0; i < n && i < 4; ++i) {
      const npdf_value *v = npdf_value_array_get((npdf_value *)rect, i);
      if (v && v->kind == NPDF_VALUE_NUMBER) {
        out->rect[i] = npdf_value_as_real(v);
      }
    }
  }

  const npdf_value *contents = npdf_value_dict_get_const(dict, "Contents");
  if (contents && contents->kind == NPDF_VALUE_STRING) {
    size_t len = npdf_value_string_size(contents);
    out->contents = (char *)malloc(len + 1);
    if (out->contents) {
      memcpy(out->contents, npdf_value_string_data(contents), len);
      out->contents[len] = '\0';
    }
  }

  const npdf_value *flags = npdf_value_dict_get_const(dict, "F");
  if (flags && flags->kind == NPDF_VALUE_NUMBER) {
    out->flags = (uint32_t)npdf_value_as_integer(flags);
  }

  const npdf_value *action = npdf_value_dict_get_const(dict, "A");
  out->action_type =
      npdf_annotation_action_from_dict(doc, action, &out->uri);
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
    npdf_resolved_object ro = npdf_document_load_object(
        doc, annots->as.ref.object_number, annots->as.ref.generation);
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
  if (!npdf_page_annots_array(doc, page_dict, &annots)) {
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
  memset(out, 0, sizeof(*out));
  npdf_value annots;
  if (!npdf_page_annots_array(doc, page_dict, &annots)) {
    return 0;
  }
  if (index >= npdf_value_array_length(&annots)) {
    npdf_value_destroy(&annots);
    return 0;
  }
  const npdf_value *item = npdf_value_array_get(&annots, index);
  if (!item) {
    return 0;
  }
  npdf_value ann;
  npdf_value_init(&ann);
  if (item->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro = npdf_document_load_object(
        doc, item->as.ref.object_number, item->as.ref.generation);
    if (!ro.success) {
      npdf_resolved_object_destroy(&ro);
      return 0;
    }
    npdf_value_move(&ann, &ro.value);
  } else {
    npdf_value_copy(&ann, item);
  }
  npdf_annotation_from_dict(doc, &ann, out);
  npdf_value_destroy(&ann);
  npdf_value_destroy(&annots);
  return 1;
}

void npdf_document_fingerprint(const npdf_document *doc, char out[65]) {
  uint8_t digest[32]; const char *hex="0123456789abcdef";
  nc_sha256(doc->data, doc->data_size, digest);
  for (int i=0;i<32;i++){out[2*i]=hex[digest[i]>>4];out[2*i+1]=hex[digest[i]&15];} out[64]=0;
}
