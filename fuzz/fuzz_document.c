/* SPDX-License-Identifier: Apache-2.0
 * fuzz_document.c — libFuzzer harness: open a PDF, resolve/decode objects
 * (every stream filter incl. JBIG2/CCITT/DCT), switch layers, extract page text and collect
 * page images, read embedded files, the structure tree and form fields,
 * fill the first form field, add/remove an annotation and prepare a
 * signature (placeholder + /ByteRange patch; visible, and in the form's own
 * empty field if it has one) through incremental updates, and send the form's
 * data through FDF and back. Built with clang -fsanitize=fuzzer (NANOPDF_BUILD_FUZZERS) and
 * replayed over the seed corpus by ctest in the normal and Safe-C builds.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-annot-write.h"
#include "npdf-attachments.h"
#include "npdf-document.h"
#include "npdf-forms.h"
#include "npdf-image.h"
#include "npdf-dss.h"
#include "npdf-layers.h"
#include "npdf-text-page.h"
#include "npdf-sign.h"
#include "npdf-structure.h"
#include "npdf-text.h"

#define FUZZ_MAX_OBJECTS 256u
#define FUZZ_MAX_PAGES 4u

__unsafe static void use_name(npdf_signature_options *o, const npdf_form_field_info *field) {
  o->field_name = __unsafe_forge_null_terminated(const char *, field->name);
}

__unsafe static void free_images(npdf_image *_Owned _Nullable imgs, uint32_t n) {
  if (!imgs) return;
  npdf_image *__bidi_indexable v = NPDF_VIEW(npdf_image *, imgs, n ? n : 1);
  for (uint32_t i = 0; i < n; i++) free(v[i].pixels);
  free(imgs);
}

/* Checking a password is slow by design, so an encrypted input goes through only
 * one of the edits. */
static int load_for(unsigned edit, npdf_writer *w, const uint8_t *__counted_by(size) data,
                    size_t size) {
  if (npdf_writer_load_existing(w, data, size)) return 1;
  return size % 4u == edit && npdf_writer_load_existing_password(w, data, size, "usr");
}

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  npdf_document_out opened = {0};
  int ok = npdf_document_open_password(data, size, "usr", &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (!doc) return 0;
  if (!ok) {
    npdf_document_close(doc);
    return 0;
  }

  uint32_t layers = npdf_document_layer_count(doc);
  if (layers > 16u) layers = 16u;
  for (uint32_t i = 0; i < layers; i++) {
    npdf_layer_info info;
    free(npdf_document_layer_name(doc, i));
    if (npdf_document_layer_info(doc, i, &info))
      npdf_document_set_layer_visible(doc, i, !info.visible);
  }

  size_t nobj = npdf_document_size(doc);
  if (nobj > FUZZ_MAX_OBJECTS) nobj = FUZZ_MAX_OBJECTS;
  for (uint32_t i = 1; i < nobj; i++) {
    npdf_resolved_object ro;
    npdf_document_load_object(doc, i, 0, &ro);
    if (ro.success && ro.value.kind == NPDF_VALUE_STREAM) {
      npdf_decoded_stream ds = {0};
      npdf_document_decode_stream(doc, &ro.value, i, 0, &ds);
      npdf_decoded_stream_destroy(&ds);
    }
    npdf_resolved_object_destroy(&ro);
  }

  npdf_validation_data validation = {0};
  npdf_document_validation_data(doc, &validation);
  free(_Take(validation.data));

  /* Store the head of a revocation list next to that. */
  static const uint8_t kList[] = {0x30, 8, 0x30, 6, 0x30, 0, 0x30, 0, 0x17, 0};
  npdf_writer *_Owned _Nullable store = npdf_writer_create();
  if (store) {
    if (load_for(3u, store, data, size) &&
        npdf_writer_add_validation_data(store, kList, sizeof(kList), NULL)) {
      uint8_t *__single _Owned _Nullable stored = NULL;
      size_t stored_size = 0;
      npdf_writer_write_incremental(store, &stored, &stored_size);
      free(_Take(stored));
    }
    npdf_writer_destroy(store);
  }

  for (uint32_t i = 0; i < 4u; i++) {
    npdf_text_page page = {0};
    if (npdf_document_text_page(doc, i, &page) && page.count) {
      size_t first = 0, last = 0, from = 0;
      for (int k = 0; k < 8 && npdf_text_page_find(&page, "e a", k & 1, from, &first, &last); k++) {
        double quad[8];
        int visible = 0;
        npdf_text_page_segment(&page, first, page.count, quad, &visible);
        from = last + 1;
      }
      double distance = 0;
      npdf_text_page_nearest(&page, 100, 100, &first, &distance);
      free(npdf_text_page_copy(&page, first / 2, page.count));
    }
    npdf_text_page_destroy(&page);
  }

  uint32_t attachments = npdf_document_attachment_count(doc);
  if (attachments > 8u) attachments = 8u;
  for (uint32_t i = 0; i < attachments; i++) {
    npdf_attachment_info info;
    if (npdf_document_get_attachment_info(doc, i, &info)) {
      uint32_t index = 0;
      char key[256];
      memcpy(key, info.key, sizeof(key));
      key[sizeof(key) - 1] = '\0';
      npdf_document_find_attachment(doc, key, &index);
    }
    npdf_decoded_stream ds = {0};
    npdf_document_get_attachment_data(doc, i, &ds);
    npdf_decoded_stream_destroy(&ds);
  }

  uint32_t fields = npdf_document_form_field_count(doc);
  if (fields > 0) {
    npdf_form_field_info f;
    if (npdf_document_get_form_field(doc, 0, &f)) {
      char name[sizeof(f.name)];
      size_t k = 0;
      for (; k + 1 < sizeof(name) && f.name[k]; k++) name[k] = f.name[k];
      name[k] = '\0';
      npdf_writer *_Owned _Nullable w = npdf_writer_create();
      if (w) {
        if (load_for(0u, w, data, size) &&
            npdf_writer_set_field_value(w, name, "Yes")) {
          uint8_t *__single _Owned _Nullable upd = NULL;
          size_t upd_size = 0;
          npdf_writer_write_incremental(w, &upd, &upd_size);
          free(_Take(upd));
        }
        npdf_writer_destroy(w);
      }
    }
  }

  char *_Owned _Nullable __null_terminated fdf = npdf_document_export_fdf(doc, NULL);
  if (fdf) {
    npdf_writer *_Owned _Nullable w = npdf_writer_create();
    if (w) {
      size_t n = strlen(fdf);
      if (load_for(1u, w, data, size))
        npdf_writer_import_fdf(w, npdf_bytes_view(__null_terminated_to_indexable(fdf), n), n,
                               NULL, NULL);
      npdf_writer_destroy(w);
    }
    free(fdf);
  }

  /* Sign the first signature field, or a new one. */
  if (npdf_document_page_count(doc) > 0) {
    npdf_form_field_info field = {0};
    int found = 0;
    for (uint32_t i = 0; i < 16 && !found; ++i)
      found = npdf_document_get_form_field(doc, i, &field) && strcmp(field.type, "Sig") == 0;
    npdf_writer *_Owned _Nullable w = npdf_writer_create();
    if (w) {
      npdf_signature_options o = {0};
      o.field_name = "FuzzVisible";
      if (found) use_name(&o, &field);
      o.rect[2] = 100;
      o.rect[3] = 40;
      o.contents_capacity = 64;
      uint8_t *__single _Owned _Nullable out = NULL;
      size_t out_size = 0, br[4] = {0, 0, 0, 0};
      if (load_for(2u, w, data, size))
        npdf_writer_prepare_signature_ex(w, &o, &out, &out_size, br);
      free(out);
      npdf_writer_destroy(w);
    }
  }

  if (npdf_document_page_count(doc) > 0) {
    npdf_writer *_Owned _Nullable aw = npdf_writer_create();
    if (aw) {
      const double rect[4] = {10, 10, 60, 40};
      const double rgb[3] = {1, 0, 0};
      if (load_for(3u, aw, data, size) &&
          npdf_writer_add_annotation(aw, 0, "Highlight", rect, rgb, "fuzz")) {
        npdf_writer_remove_annotation(aw, 0, 0);
        uint8_t *__single _Owned _Nullable signed_pdf = NULL;
        size_t signed_size = 0;
        size_t br[4] = {0, 0, 0, 0};
        int prepared = npdf_writer_prepare_signature(aw, "FuzzSig", 0, "r", NULL, NULL, NULL,
                                                     64, &signed_pdf, &signed_size, br);
        if (signed_pdf) {
          if (prepared) {
            static const uint8_t cms[4] = {0x30, 0x02, 0x05, 0x00};
            npdf_signature_embed(npdf_mut_bytes_view(signed_pdf, signed_size), signed_size, br,
                                 cms, sizeof(cms));
          }
          free(_Take(signed_pdf));
        }
        uint8_t *__single _Owned _Nullable upd = NULL;
        size_t upd_size = 0;
        npdf_writer_write_incremental(aw, &upd, &upd_size);
        free(_Take(upd));
      }
      npdf_writer_destroy(aw);
    }
  }

  uint32_t bookmarks = npdf_document_outline_count(doc);
  for (uint32_t i = 0; i < bookmarks && i < 64; ++i) {
    npdf_outline_item item = {0};
    npdf_document_get_outline(doc, i, &item);
    npdf_outline_item_destroy(&item);
  }
  uint32_t destinations = npdf_document_named_destination_count(doc);
  for (uint32_t i = 0; i < destinations && i < 8u; i++) {
    npdf_named_destination d = {0};
    npdf_document_get_named_destination(doc, i, &d);
    npdf_named_destination_destroy(&d);
  }
  uint32_t labels = npdf_document_page_label_count(doc);
  for (uint32_t i = 0; i < labels && i < 8u; i++) {
    npdf_page_label l = {0};
    npdf_document_get_page_label(doc, i, &l);
    npdf_page_label_destroy(&l);
  }
  for (uint32_t i = 0; i < npdf_document_page_count(doc) && i < FUZZ_MAX_PAGES; i++) {
    npdf_value page;
    npdf_value_init(&page);
    if (npdf_document_get_page(doc, i, &page)) {
      uint32_t count = npdf_page_annotation_count(doc, &page);
      for (uint32_t k = 0; k < count && k < 16u; k++) {
        npdf_annotation a = {0};
        npdf_page_get_annotation(doc, &page, k, &a);
        npdf_annotation_destroy(&a);
        npdf_attachment_info info;
        if (npdf_document_get_annotation_attachment_info(doc, i, k, &info)) {
          npdf_decoded_stream file = {0};
          npdf_document_get_annotation_attachment_data(doc, i, k, &file);
          npdf_decoded_stream_destroy(&file);
        }
      }
    }
    npdf_value_destroy(&page);
  }

  (void)npdf_document_is_tagged(doc);
  npdf_struct_tree *_Owned _Nullable tree = npdf_document_load_struct_tree(doc);
  if (tree) {
    size_t n = npdf_struct_tree_count(tree);
    for (size_t i = 0; i < n; i++) {
      npdf_struct_element e;
      if (npdf_struct_tree_get(tree, i, &e))
        (void)npdf_struct_tree_text(tree, e.alt_text);
    }
    npdf_struct_tree_destroy(tree);
  }

  uint32_t pages = npdf_document_page_count(doc);
  if (pages > FUZZ_MAX_PAGES) pages = FUZZ_MAX_PAGES;
  for (uint32_t p = 0; p < pages; p++) {
    char *__single _Owned _Nullable text = NULL;
    size_t len = 0;
    npdf_document_extract_page_text(doc, p, &text, &len);
    free(_Take(text));

    npdf_value page;
    npdf_value_init(&page);
    if (npdf_document_get_page(doc, p, &page)) {
      uint32_t n = 0;
      npdf_image *__single _Owned _Nullable imgs = npdf_page_collect_images(doc, &page, &n);
      if (imgs) free_images(_Take(imgs), n);
    }
    npdf_value_destroy(&page);
  }
  npdf_document_close(doc);
  return 0;
}
