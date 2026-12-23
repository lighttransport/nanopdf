/* SPDX-License-Identifier: Apache-2.0
 * npdf-dss.c — see npdf-dss.h
 */
#include "npdf-dss.h"

#include <stdlib.h>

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
