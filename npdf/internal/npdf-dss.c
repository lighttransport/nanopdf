/* SPDX-License-Identifier: Apache-2.0
 * npdf-dss.c — see npdf-dss.h
 */
#include "npdf-dss.h"

#include <stdio.h>
#include <stdlib.h>

#include "npdf-flate.h"
#include "npdf-forms.h"
#include "npdf-object.h"
#include "npdf-text-util.h"

#define NPDF_DSS_MAX_ITEMS 512
#define NPDF_DSS_MAX_SIZE ((size_t)16 << 20)

/* The size of the DER SEQUENCE that `d` starts with, or 0. */
static size_t npdf_dss_element(const uint8_t *__counted_by(size) d, size_t size) {
  if (size < 2 || d[0] != 0x30) return 0;
  size_t length = d[1], head = 2;
  if (length & 0x80u) {
    const size_t bytes = length & 0x7Fu;
    if (bytes < 1 || bytes > 4 || size < 2 + bytes) return 0;
    length = 0;
    for (size_t i = 0; i < bytes; i++) length = length << 8 | d[2 + i];
    head += bytes;
  }
  return length <= size - head ? head + length : 0;
}

static int npdf_dss_append(npdf_validation_data *out, const uint8_t *__counted_by(size) d,
                           size_t size) {
  if (size > NPDF_DSS_MAX_SIZE - out->size) return 0;
  const size_t need = out->size + size;
  if (need > out->capacity) {
    const size_t capacity = need * 2;
    uint8_t *_Owned _Nullable __bidi_indexable grown = (uint8_t *)malloc(capacity);
    if (!grown) return 0;
    if (out->data && out->size) npdf_memcpy_bytes(grown, out->data, out->size);
    free(_Take(out->data));
    out->data = _Take(grown);
    out->capacity = capacity;
  }
  if (!out->data) return 0;
  npdf_memcpy_bytes(out->data + out->size, d, size);
  out->size = need;
  return 1;
}

static size_t npdf_dss_list(npdf_document *doc, const npdf_value *list, size_t most,
                            npdf_validation_data *out) {
  size_t found = 0;
  const size_t n = npdf_value_array_length(list);
  for (size_t i = 0; i < n && i < most; i++) {
    const npdf_value *item = npdf_value_array_get_const(list, i);
    npdf_value stream;
    npdf_value_init(&stream);
    if (item && npdf_resolve_copy(doc, item, &stream) && stream.kind == NPDF_VALUE_STREAM) {
      npdf_decoded_stream bytes = {0};
      if (npdf_document_decode_stream(doc, &stream, stream.object_number, stream.generation,
                                      &bytes) &&
          bytes.data) {
        const size_t size = npdf_dss_element(bytes.data, bytes.size);
        if (size && npdf_dss_append(out, bytes.data, size)) found++;
      }
      npdf_decoded_stream_destroy(&bytes);
    }
    npdf_value_destroy(&stream);
  }
  return found;
}

static const npdf_value *_Nullable npdf_dss_entry(const npdf_value *dss, int which) {
  switch (which) {
    case 0: return npdf_value_dict_get_const(dss, "Certs");
    case 1: return npdf_value_dict_get_const(dss, "OCSPs");
    default: return npdf_value_dict_get_const(dss, "CRLs");
  }
}

size_t npdf_document_validation_data(npdf_document *doc, npdf_validation_data *out) {
  size_t found = 0;
  const uint32_t number = doc ? npdf_document_root_object(doc) : 0;
  if (number == 0) return 0;
  npdf_resolved_object root;
  npdf_value dss;
  npdf_value_init(&dss);
  npdf_document_load_object(doc, number, 0, &root);
  if (root.success && root.value.kind == NPDF_VALUE_DICT) {
    const npdf_value *entry = npdf_value_dict_get_const(&root.value, "DSS");
    if (entry && npdf_resolve_copy(doc, entry, &dss) && dss.kind == NPDF_VALUE_DICT) {
      for (int which = 0; which < 3; which++) {
        npdf_value list;
        npdf_value_init(&list);
        const npdf_value *v = npdf_dss_entry(&dss, which);
        if (v && npdf_resolve_copy(doc, v, &list) && list.kind == NPDF_VALUE_ARRAY)
          found += npdf_dss_list(doc, &list, NPDF_DSS_MAX_ITEMS, out);
        npdf_value_destroy(&list);
      }
    }
  }
  npdf_value_destroy(&dss);
  npdf_resolved_object_destroy(&root);
  return found;
}

typedef enum { NPDF_DSS_CERT = 0, NPDF_DSS_OCSP, NPDF_DSS_CRL, NPDF_DSS_OTHER } npdf_dss_kind;

/* Read the head of a DER element at *pos and move to its value, or, with `skip`, behind
 * it. Returns its tag, 0 if it does not fit. */
static unsigned npdf_dss_next(const uint8_t *__counted_by(size) d, size_t size, size_t *pos,
                              int skip) {
  if (*pos >= size || size - *pos < 2) return 0;
  const unsigned tag = d[*pos];
  size_t length = d[*pos + 1], at = *pos + 2;
  if (length & 0x80u) {
    const size_t bytes = length & 0x7Fu;
    if (bytes < 1 || bytes > 4 || size - at < bytes) return 0;
    length = 0;
    for (size_t i = 0; i < bytes; i++) length = length << 8 | d[at + i];
    at += bytes;
  }
  if (length > size - at) return 0;
  *pos = skip ? at + length : at;
  return tag;
}

/* What an element that npdf_dss_element accepted is, by its first entries. */
static npdf_dss_kind npdf_dss_classify(const uint8_t *__counted_by(size) d, size_t size) {
  size_t pos = 0;
  if (npdf_dss_next(d, size, &pos, 0) != 0x30) return NPDF_DSS_OTHER;
  if (pos + 3 < size && d[pos] == 0x0A) /* OCSPResponse, successful */
    return d[pos + 1] == 1 && d[pos + 2] == 0 && d[pos + 3] == 0xA0 ? NPDF_DSS_OCSP
                                                                    : NPDF_DSS_OTHER;
  if (npdf_dss_next(d, size, &pos, 0) != 0x30) return NPDF_DSS_OTHER;
  size_t p = pos;
  unsigned tag = npdf_dss_next(d, size, &p, 1);
  if (tag == 0xA0) tag = npdf_dss_next(d, size, &p, 1); /* the version of a certificate */
  if (tag == 0x02) tag = npdf_dss_next(d, size, &p, 1); /* its number, or a list's version */
  if (tag != 0x30 || npdf_dss_next(d, size, &p, 1) != 0x30) return NPDF_DSS_OTHER;
  /* algorithm, issuer, and then two times or that of the list */
  tag = npdf_dss_next(d, size, &p, 1);
  if (tag == 0x17 || tag == 0x18) return NPDF_DSS_CRL;
  return tag == 0x30 ? NPDF_DSS_CERT : NPDF_DSS_OTHER;
}

/* An element whose length may be left open (BER), as in some bundles. */
typedef struct {
  unsigned tag;
  size_t start, end; /* of the value */
  size_t next;       /* behind the element */
} npdf_ber;

static int npdf_ber_read(const uint8_t *__counted_by(size) d, size_t size, size_t at,
                         npdf_ber *out) {
  size_t pos = at, open = 0;
  do {
    if (pos >= size || size - pos < 2) return 0;
    const size_t head = pos;
    if ((d[pos] & 0x20u) && d[pos + 1] == 0x80) {
      open++;
      pos += 2;
    } else if (d[pos] == 0 && d[pos + 1] == 0) {
      if (open == 0) return 0;
      open--;
      pos += 2;
    } else {
      if (!npdf_dss_next(d, size, &pos, 1)) return 0;
    }
    if (head == at) {
      out->tag = d[at];
      out->start = at;
      if (open) out->start += 2;
      else npdf_dss_next(d, size, &out->start, 0);
      out->end = pos; /* if the length was given */
    } else if (open == 0) {
      out->end = head;
    }
  } while (open);
  out->next = pos;
  return 1;
}

/* Add the certificates and revocation lists of a SignedData. */
static int npdf_dss_add_bundle(npdf_validation_data *to, const uint8_t *__counted_by(size) d,
                               size_t size) {
  static const uint8_t kSignedData[] = {6, 9, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 1, 7, 2};
  const size_t before = to->size;
  npdf_ber e;
  if (!npdf_ber_read(d, size, 0, &e) || e.tag != 0x30 || e.end - e.start < sizeof(kSignedData) ||
      npdf_memcmp_bytes(d + e.start, kSignedData, sizeof(kSignedData)) != 0)
    return 0;
  if (!npdf_ber_read(d, e.end, e.start + sizeof(kSignedData), &e) || e.tag != 0xA0) return 0;
  if (!npdf_ber_read(d, e.end, e.start, &e) || e.tag != 0x30) return 0;
  const size_t end = e.end;
  for (size_t at = e.start; at < end; at = e.next) {
    if (!npdf_ber_read(d, end, at, &e)) break;
    if (e.tag != 0xA0 && e.tag != 0xA1) continue;
    for (size_t p = e.start; p < e.end;) {
      const size_t n = npdf_dss_element(d + p, e.end - p);
      if (n) {
        const npdf_dss_kind kind = npdf_dss_classify(d + p, n);
        if ((kind == NPDF_DSS_CERT || kind == NPDF_DSS_CRL) && !npdf_dss_append(to, d + p, n)) {
          to->size = before;
          return 0;
        }
        p += n;
      } else { /* something else, such as an attribute certificate */
        npdf_ber other;
        if (!npdf_ber_read(d, e.end, p, &other)) break;
        p = other.next;
      }
    }
  }
  return to->size > before;
}

int npdf_validation_data_add(npdf_validation_data *to, const uint8_t *__counted_by(size) der,
                             size_t size) {
  if (npdf_dss_add_bundle(to, der, size)) return 1;
  const size_t n = npdf_dss_element(der, size);
  if (!n || npdf_dss_classify(der, n) == NPDF_DSS_OTHER) return 0;
  return npdf_dss_append(to, der, n);
}

/* Is `item` one of the elements in `in`? */
static int npdf_dss_has(const uint8_t *__counted_by(in_size) in, size_t in_size,
                        const uint8_t *__counted_by(size) item, size_t size) {
  for (size_t at = 0; at < in_size;) {
    const size_t n = npdf_dss_element(in + at, in_size - at);
    if (!n) return 0;
    if (n == size && npdf_memcmp_bytes(in + at, item, size) == 0) return 1;
    at += n;
  }
  return 0;
}

/* Add a compressed stream. Returns its object number. */
static uint32_t npdf_dss_add_stream(npdf_writer *w, const uint8_t *__counted_by(size) d,
                                    size_t size) {
  npdf_flate_out packed = {0};
  uint32_t number = 0;
  if (npdf_flate_deflate(d, size, &packed) && packed.data) {
    static const char kEnd[] = "\nendstream";
    char head[80];
    const int n = snprintf(head, sizeof(head),
                           "<</Length %zu /Filter /FlateDecode>>\nstream\n", packed.size);
    const size_t head_size = n > 0 ? (size_t)n : 0, total = head_size + packed.size + 10;
    uint8_t *_Owned _Nullable __bidi_indexable body = (uint8_t *)malloc(total);
    if (body) {
      npdf_memcpy_bytes(body, head, head_size);
      npdf_memcpy_bytes(body + head_size, packed.data, packed.size);
      npdf_memcpy_bytes(body + head_size + packed.size, kEnd, 10);
      number = npdf_writer_add_object(w, body, total);
    }
    free(body);
  }
  free(_Take(packed.data));
  return number;
}

static int npdf_dss_set(npdf_value *dss, npdf_dss_kind kind, npdf_value *list) {
  switch (kind) {
    case NPDF_DSS_CERT: return npdf_value_dict_set(dss, "Certs", list);
    case NPDF_DSS_OCSP: return npdf_value_dict_set(dss, "OCSPs", list);
    default: return npdf_value_dict_set(dss, "CRLs", list);
  }
}

/* Add the new elements of one kind to their list in `dss`. */
static int npdf_dss_add_kind(npdf_writer *w, npdf_document *doc, npdf_value *dss,
                             npdf_dss_kind kind, const uint8_t *__counted_by(size) data,
                             size_t size, npdf_validation_data *known, size_t *added) {
  npdf_value list;
  npdf_value_init(&list);
  const npdf_value *old = npdf_dss_entry(dss, (int)kind);
  if (!old || !npdf_resolve_copy(doc, old, &list) || list.kind != NPDF_VALUE_ARRAY) {
    npdf_value_destroy(&list);
    npdf_value_init(&list);
    npdf_value_set_array(&list);
  }
  const size_t before = *added;
  int ok = 1;
  for (size_t at = 0; ok && at < size;) {
    const size_t n = npdf_dss_element(data + at, size - at);
    if (!n) break; /* checked by the caller */
    if (npdf_dss_classify(data + at, n) == kind &&
        !(known->data && npdf_dss_has(known->data, known->size, data + at, n))) {
      const uint32_t number = npdf_dss_add_stream(w, data + at, n);
      npdf_value ref;
      npdf_value_init(&ref);
      npdf_value_set_reference(&ref, number, 0);
      ok = number && npdf_value_array_push(&list, &ref) && npdf_dss_append(known, data + at, n);
      npdf_value_destroy(&ref);
      ++*added;
    }
    at += n;
  }
  if (ok && *added > before) ok = npdf_dss_set(dss, kind, &list);
  npdf_value_destroy(&list);
  return ok;
}

static int npdf_dss_store(npdf_writer *w, npdf_document *doc,
                          const uint8_t *__counted_by(size) data, size_t size, size_t *added) {
  const uint32_t number = npdf_document_root_object(doc);
  if (number == 0) return 0;
  npdf_validation_data known = {0};
  npdf_document_validation_data(doc, &known);
  npdf_resolved_object root;
  npdf_value dss;
  npdf_value_init(&dss);
  npdf_document_load_object(doc, number, 0, &root);
  int ok = root.success && root.value.kind == NPDF_VALUE_DICT;
  uint32_t dss_number = 0;
  if (ok) {
    const npdf_value *old = npdf_value_dict_get_const(&root.value, "DSS");
    if (old && old->kind == NPDF_VALUE_REFERENCE) dss_number = old->ref.object_number;
    if (!old || !npdf_resolve_copy(doc, old, &dss) || dss.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&dss);
      npdf_value_init(&dss);
      npdf_value_set_dict(&dss);
      dss_number = 0;
    }
    ok = npdf_dss_add_kind(w, doc, &dss, NPDF_DSS_CERT, data, size, &known, added) &&
         npdf_dss_add_kind(w, doc, &dss, NPDF_DSS_OCSP, data, size, &known, added) &&
         npdf_dss_add_kind(w, doc, &dss, NPDF_DSS_CRL, data, size, &known, added);
  }
  if (ok && *added) {
    if (dss_number) {
      ok = npdf_writer_replace_value(w, dss_number, &dss);
    } else {
      npdf_value ref;
      npdf_value_init(&ref);
      npdf_value_set_reference(&ref, npdf_writer_add_value(w, &dss), 0);
      ok = ref.ref.object_number && npdf_value_dict_set(&root.value, "DSS", &ref) &&
           npdf_writer_replace_value(w, number, &root.value);
      npdf_value_destroy(&ref);
    }
  }
  npdf_value_destroy(&dss);
  npdf_resolved_object_destroy(&root);
  free(_Take(known.data));
  return ok;
}

int npdf_writer_add_validation_data(npdf_writer *w, const uint8_t *__counted_by(size) data,
                                    size_t size, size_t *_Nullable added) {
  size_t count = 0;
  if (added) *added = 0;
  if (!w) return 0;
  for (size_t at = 0; at < size;) {
    const size_t n = npdf_dss_element(data + at, size - at);
    if (!n || npdf_dss_classify(data + at, n) == NPDF_DSS_OTHER) return 0;
    at += n;
  }
  uint8_t *__single _Owned _Nullable bytes = NULL;
  size_t bytes_size = 0;
  int ok = npdf_writer_current_bytes(w, &bytes, &bytes_size);
  if (!bytes) return 0;
  npdf_document_out opened = {0};
  if (ok)
    ok = npdf_writer_open_revision(w, npdf_bytes_view(bytes, bytes_size), bytes_size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (doc) {
    if (ok) ok = npdf_dss_store(w, doc, data, size, &count);
    npdf_document_close(doc);
  } else {
    ok = 0;
  }
  free(_Take(bytes));
  if (ok && added) *added = count;
  return ok;
}
