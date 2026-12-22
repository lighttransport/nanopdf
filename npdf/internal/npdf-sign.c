/* SPDX-License-Identifier: Apache-2.0
 * npdf-sign.c — signature placeholder + CMS embedding (see npdf-sign.h).
 */
#include "npdf-sign.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-annot-write.h"
#include "npdf-document.h"
#include "npdf-forms.h"
#include "npdf-object.h"
#include "npdf-text-util.h"

/* Fixed-width /ByteRange placeholder: patched in place after writing. */
static const char kByteRangeMark[] = "/ByteRange [0 0000000000 0000000000 0000000000]";

static int sign_set_name(npdf_value *dict, const char *__null_terminated key,
                         const char *__null_terminated _Noescape name) {
  npdf_value n;
  npdf_value_init(&n);
  if (!npdf_value_set_name(&n, name)) {
    npdf_value_destroy(&n);
    return 0;
  }
  int ok = npdf_value_dict_set(dict, key, &n);
  npdf_value_destroy(&n);
  return ok;
}

static int sign_set_ref(npdf_value *dict, const char *__null_terminated key, uint32_t num,
                        uint16_t gen) {
  npdf_value r;
  npdf_value_init(&r);
  npdf_value_set_reference(&r, num, gen);
  int ok = npdf_value_dict_set(dict, key, &r);
  npdf_value_destroy(&r);
  return ok;
}

static int sign_set_int(npdf_value *dict, const char *__null_terminated key, int64_t v) {
  npdf_value n;
  npdf_value_init(&n);
  npdf_value_set_integer(&n, v);
  int ok = npdf_value_dict_set(dict, key, &n);
  npdf_value_destroy(&n);
  return ok;
}

/* The /Sig dictionary body, written by hand so /ByteRange and /Contents have
 * fixed widths. Returns the new object number or 0. */
__unsafe static uint32_t sign_add_sig_dict(npdf_writer *w, size_t capacity,
                                           const char *_Nullable __null_terminated reason,
                                           const char *_Nullable __null_terminated location,
                                           const char *_Nullable __null_terminated signer_name,
                                           const char *_Nullable __null_terminated signing_time) {
  /* Optional text entries, serialized through a scratch dictionary. */
  npdf_value extra;
  npdf_value_init(&extra);
  npdf_value_set_dict(&extra);
  int ok = 1;
  if (reason && reason[0]) ok = ok && npdf_dict_set_text(&extra, "Reason", reason);
  if (location && location[0]) ok = ok && npdf_dict_set_text(&extra, "Location", location);
  if (signer_name && signer_name[0]) ok = ok && npdf_dict_set_text(&extra, "Name", signer_name);
  if (signing_time && signing_time[0]) ok = ok && npdf_dict_set_text(&extra, "M", signing_time);
  npdf_buffer ex = {0};
  if (ok) ok = npdf_value_serialize(&extra, &ex) && ex.data && ex.size >= 4;
  npdf_value_destroy(&extra);

  npdf_buffer b = {0};
  uint32_t num = 0;
  if (ok) {
    npdf_buffer_puts(&b, "<</Type /Sig /Filter /Adobe.PPKLite /SubFilter /adbe.pkcs7.detached ");
    npdf_buffer_puts(&b, kByteRangeMark);
    npdf_buffer_puts(&b, " /Contents <");
    for (size_t i = 0; i < capacity * 2; i++) npdf_buffer_append(&b, "0", 1);
    npdf_buffer_puts(&b, "> ");
    const char *__bidi_indexable exv = NPDF_VIEW(const char *, ex.data, ex.size);
    npdf_buffer_append(&b, &exv[2], ex.size - 4); /* entries without << >> */
    npdf_buffer_puts(&b, ">>");
    if (!b.failed && b.data)
      num = npdf_writer_add_object(w, NPDF_VIEW(const uint8_t *, b.data, b.size), b.size);
  }
  free(ex.data);
  free(b.data);
  return num;
}

/* 1 when a terminal form field named `name` exists. */
static int sign_field_exists(npdf_document *doc, const char *__null_terminated _Noescape name) {
  uint32_t n = npdf_document_form_field_count(doc);
  for (uint32_t i = 0; i < n; i++) {
    npdf_form_field_info f;
    if (npdf_document_get_form_field(doc, i, &f) && strcmp(f.name, name) == 0) return 1;
  }
  return 0;
}

/* Add `field_num` to /AcroForm /Fields and set /SigFlags 3, creating the
 * AcroForm when the catalog has none. */
static int sign_register_field(npdf_writer *w, npdf_document *doc, uint32_t field_num) {
  uint32_t root_num = npdf_document_root_object(doc);
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  int ok = root.success && root.value.kind == NPDF_VALUE_DICT;
  npdf_value acro, fields, ref;
  npdf_value_init(&acro);
  npdf_value_init(&fields);
  npdf_value_init(&ref);
  uint32_t acro_num = 0;
  if (ok) {
    const npdf_value *af = npdf_value_dict_get_const(&root.value, "AcroForm");
    if (af && af->kind == NPDF_VALUE_REFERENCE) acro_num = af->ref.object_number;
    if (!af || !npdf_resolve_copy(doc, af, &acro) || acro.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&acro);
      npdf_value_init(&acro);
      npdf_value_set_dict(&acro);
      acro_num = 0;
    }
    const npdf_value *f = npdf_value_dict_get_const(&acro, "Fields");
    if (!f || !npdf_resolve_copy(doc, f, &fields) || fields.kind != NPDF_VALUE_ARRAY) {
      npdf_value_destroy(&fields);
      npdf_value_init(&fields);
      npdf_value_set_array(&fields);
    }
    npdf_value_set_reference(&ref, field_num, 0);
    ok = npdf_value_array_push(&fields, &ref) && npdf_value_dict_set(&acro, "Fields", &fields) &&
         sign_set_int(&acro, "SigFlags", 3);
  }
  if (ok) {
    if (acro_num) {
      ok = npdf_writer_replace_value(w, acro_num, &acro);
    } else {
      uint32_t created = npdf_writer_add_value(w, &acro);
      ok = created && sign_set_ref(&root.value, "AcroForm", created, 0) &&
           npdf_writer_replace_value(w, root_num, &root.value);
    }
  }
  npdf_value_destroy(&ref);
  npdf_value_destroy(&fields);
  npdf_value_destroy(&acro);
  npdf_resolved_object_destroy(&root);
  return ok;
}

static int sign_prepare_doc(npdf_writer *w, npdf_document *doc,
                            const char *__null_terminated _Noescape field_name,
                            uint32_t page_index,
                            const char *_Nullable __null_terminated _Noescape reason,
                            const char *_Nullable __null_terminated _Noescape location,
                            const char *_Nullable __null_terminated _Noescape signer_name,
                            const char *_Nullable __null_terminated _Noescape signing_time,
                            size_t capacity) {
  if (!field_name[0] || sign_field_exists(doc, field_name)) return 0;
  npdf_value page;
  npdf_value_init(&page);
  int ok = npdf_document_get_page(doc, page_index, &page) && page.object_number != 0;
  uint32_t page_num = page.object_number;
  uint16_t page_gen = page.generation;
  npdf_value_destroy(&page);
  if (!ok) return 0;

  uint32_t sig_num = 0;
  sig_num = sign_add_sig_dict(w, capacity, reason, location, signer_name, signing_time);
  if (!sig_num) return 0;

  /* Signature field merged with an invisible widget (/F 132: print + locked). */
  npdf_value field;
  npdf_value_init(&field);
  npdf_value_set_dict(&field);
  const double zero[4] = {0, 0, 0, 0};
  npdf_value rect;
  npdf_value_init(&rect);
  npdf_value_set_array(&rect);
  ok = 1;
  for (int i = 0; i < 4 && ok; i++) {
    npdf_value z;
    npdf_value_init(&z);
    npdf_value_set_integer(&z, (int64_t)zero[i]);
    ok = npdf_value_array_push(&rect, &z);
    npdf_value_destroy(&z);
  }
  ok = ok && sign_set_name(&field, "FT", "Sig") &&
       npdf_dict_set_text(&field, "T", field_name) && sign_set_ref(&field, "V", sig_num, 0) &&
       sign_set_name(&field, "Type", "Annot") && sign_set_name(&field, "Subtype", "Widget") &&
       npdf_value_dict_set(&field, "Rect", &rect) && sign_set_int(&field, "F", 132) &&
       sign_set_ref(&field, "P", page_num, page_gen);
  npdf_value_destroy(&rect);
  uint32_t field_num = ok ? npdf_writer_add_value(w, &field) : 0;
  npdf_value_destroy(&field);
  if (!field_num) return 0;

  return npdf_writer_append_page_annot(w, doc, page_index, field_num) &&
         sign_register_field(w, doc, field_num);
}

/* Find the last /ByteRange placeholder in `pdf` at or after `from`, patch it
 * with the real ranges and report them. */
static int sign_patch(uint8_t *__counted_by(size) pdf, size_t size, size_t from,
                               size_t *__counted_by(4) br) {
  size_t mlen = strlen(kByteRangeMark);
  size_t mark = SIZE_MAX;
  for (size_t i = from; i + mlen <= size; i++)
    if (memcmp(pdf + i, kByteRangeMark, mlen) == 0) mark = i;
  if (mark == SIZE_MAX) return 0;
  static const char kContents[] = " /Contents <";
  size_t clen = strlen(kContents);
  size_t c = mark + mlen;
  if (c + clen > size || memcmp(pdf + c, kContents, clen) != 0) return 0;
  size_t lt = c + clen - 1; /* the '<' */
  size_t gt = lt + 1;
  while (gt < size && pdf[gt] == '0') gt++;
  if (gt >= size || pdf[gt] != '>') return 0;
  br[0] = 0;
  br[1] = lt;
  br[2] = gt + 1;
  br[3] = size - (gt + 1);
  char nums[64];
  int n = snprintf(nums, sizeof(nums), "/ByteRange [0 %010zu %010zu %010zu]", br[1], br[2], br[3]);
  if (n != (int)mlen) return 0; /* a range wider than 10 digits */
  memcpy(pdf + mark, nums, mlen);
  return 1;
}

/* sign_patch over an owned single pointer and its known size. */
__unsafe static int sign_patch_owned(uint8_t *pdf, size_t size, size_t *__counted_by(4) br) {
  return sign_patch(NPDF_VIEW(uint8_t *, pdf, size), size, 0, br);
}

int npdf_writer_prepare_signature(
    npdf_writer *w, const char *__null_terminated _Noescape field_name, uint32_t page_index,
    const char *_Nullable __null_terminated _Noescape reason,
    const char *_Nullable __null_terminated _Noescape location,
    const char *_Nullable __null_terminated _Noescape signer_name,
    const char *_Nullable __null_terminated _Noescape signing_time, size_t contents_capacity,
    uint8_t *_Owned _Nullable *out, size_t *out_size, size_t byte_range[4]) {
  if (*out) free(_Take(*out));
  *out_size = 0;
  if (!w || contents_capacity == 0 || contents_capacity > NPDF_SIGN_MAX_CONTENTS) return 0;

  uint8_t *__single _Owned _Nullable bytes = NULL;
  size_t size = 0;
  int ok = npdf_writer_current_bytes(w, &bytes, &size);
  if (!bytes) return 0;
  npdf_document_out opened = {0};
  if (ok) ok = npdf_document_open(npdf_bytes_view(bytes, size), size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (doc) {
    if (ok)
      ok = sign_prepare_doc(w, doc, field_name, page_index, reason, location, signer_name,
                            signing_time, contents_capacity);
    npdf_document_close(doc);
  } else {
    ok = 0;
  }
  free(_Take(bytes));
  if (!ok) return 0;

  uint8_t *__single _Owned _Nullable pdf = NULL;
  size_t pdf_size = 0;
  if (!npdf_writer_write_incremental(w, &pdf, &pdf_size) || !pdf) {
    if (pdf) free(_Take(pdf));
    return 0;
  }
  if (!pdf) return 0;
  /* Ours is the last placeholder: the update is appended after the original. */
  size_t br[4] = {0, 0, 0, 0};
  int patched = sign_patch_owned(pdf, pdf_size, br);
  if (!patched) {
    free(_Take(pdf));
    return 0;
  }
  for (int i = 0; i < 4; i++) byte_range[i] = br[i];
  *out = _Take(pdf);
  *out_size = pdf_size;
  return 1;
}

int npdf_signature_embed(uint8_t *__counted_by(size) pdf, size_t size,
                         const size_t byte_range[4], const uint8_t *__counted_by(cms_len) cms,
                         size_t cms_len) {
  static const char hex[] = "0123456789abcdef";
  if (!pdf || !byte_range) return 0;
  size_t r0 = byte_range[0], r1 = byte_range[1], r2 = byte_range[2], r3 = byte_range[3];
  if (r0 != 0 || r1 >= r2 || r2 > size || r3 != size - r2 || r2 - r1 < 2) return 0;
  if (pdf[r1] != '<' || pdf[r2 - 1] != '>') return 0;
  size_t capacity = (r2 - r1 - 2) / 2;
  if (cms_len > capacity) return 0;
  for (size_t i = 0; i < cms_len; i++) {
    pdf[r1 + 1 + 2 * i] = (uint8_t)hex[cms[i] >> 4];
    pdf[r1 + 2 + 2 * i] = (uint8_t)hex[cms[i] & 15];
  }
  return 1;
}
