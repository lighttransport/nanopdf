/* SPDX-License-Identifier: Apache-2.0
 * npdf-forms.h — AcroForm fields: read them, and fill them through an
 * incremental update (C11 port of the core of src/form-manipulation.cc).
 *
 * Filling sets the terminal field's /V. Text (/Tx) and choice (/Ch) fields take a
 * text value, and each widget gets an /AP that shows it (see
 * npdf-annot-appearance.h, and npdf_writer_set_form_font for text beyond
 * Latin). Button (/Btn) fields take a state name ("Off" or an on-state) applied
 * to /V and to each widget's /AS, which gets a picture if it has none. Where that does not give a complete picture,
 * the form's /NeedAppearances is set to true, so that viewers draw their own.
 */
#ifndef NPDF_INTERNAL_FORMS_H_
#define NPDF_INTERNAL_FORMS_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-imap.h"
#include "npdf-safec.h"
#include "npdf-text-util.h"
#include "npdf-writer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Serialize `v` as PDF syntax (strings as hex, names #-escaped). Streams are
 * not supported (returns 0). Returns 1 on success. */
int npdf_value_serialize(const npdf_value *v, npdf_buffer *out);
/* The same with references replaced: `numbers` maps object number << 32 |
 * generation to new object numbers (generation 0). Others become null.
 * Meant for compact files: strings are written as bytes, null entries left out. */
int npdf_value_serialize_renumbered(const npdf_value *v, const npdf_imap *numbers,
                                    npdf_buffer *out);

/* Set dict[key] to a PDF text string: ASCII as is, otherwise UTF-16BE with a
 * BOM (surrogate pairs above U+FFFF). Returns 1 on success. */
int npdf_dict_set_text(npdf_value *dict, const char *__null_terminated _Noescape key,
                       const char *__null_terminated _Noescape utf8);
/* Serialize `v` into the writer's update as object `num` (replacing it), or as
 * a new object (returns its number, 0 on failure). */
int npdf_writer_replace_value(npdf_writer *w, uint32_t num, const npdf_value *v);
uint32_t npdf_writer_add_value(npdf_writer *w, const npdf_value *v);

typedef struct {
  char name[512];  /* fully qualified: parent.child */
  char type[8];    /* Tx, Btn, Ch, Sig or "" (inherited /FT) */
  char value[1024]; /* /V as UTF-8 text, or the name for names */
  uint32_t object_number;            /* 0 for a direct field dictionary */
  uint32_t flags;                    /* /Ff (inherited) */
} npdf_form_field_info;

/* Terminal fields of /AcroForm /Fields, depth first. */
uint32_t npdf_document_form_field_count(npdf_document *doc);
int npdf_document_get_form_field(npdf_document *doc, uint32_t index,
                                 npdf_form_field_info *out);

/* Set field `name` (fully qualified) in the writer's loaded document; the
 * change is written by npdf_writer_write_incremental. Returns 1 on success,
 * 0 when the field is missing, not an indirect object, or the value does not
 * fit its type. */
int npdf_writer_set_field_value(npdf_writer *w, const char *__null_terminated _Noescape name,
                                const char *__null_terminated _Noescape value);

/* Give each field on a page a stored picture (/AP) if it has none: text, choices, push
 * buttons, and every state of check boxes and radio buttons. If the form has
 * /NeedAppearances, text and choices are all drawn anew and it is taken away, unless a
 * character could not be drawn. Programs then show the form alike, also after its pages
 * were joined with those of others. `drawn` receives how many widgets were changed.
 * Returns 1 also if there was nothing to do. */
int npdf_writer_draw_fields(npdf_writer *w, uint32_t *_Nullable drawn);

/* --- FDF (ISO 32000-1 12.7.7): form data without the form --- */

/* The values of all fields as an FDF file, except signatures, push buttons and
 * fields marked NoExport. Fields are listed flat under their full names.
 * `pdf_name`, if given, is recorded as the form's file. Caller frees. */
char *_Nullable _Owned __null_terminated npdf_document_export_fdf(
    npdf_document *doc, const char *_Nullable __null_terminated _Noescape pdf_name);

/* The same as XFDF (ISO 19444-1), the form of FDF in XML, with nested fields. Only the values of
 * fields are supported in it, no comments. */
char *_Nullable _Owned __null_terminated npdf_document_export_xfdf(
    npdf_document *doc, const char *_Nullable __null_terminated _Noescape pdf_name);

/* Fill the fields of the writer's loaded document from an FDF or XFDF file, whose names
 * may be nested (/Kids) or full. `filled` and `skipped`, if given, receive how
 * many fields of the form were set and how many names in the file had no field
 * to go to or an unsuitable value. Returns 0 if the file cannot be read or
 * nothing could be written. */
int npdf_writer_import_fdf(npdf_writer *w, const uint8_t *__counted_by(size) fdf,
                           size_t size, uint32_t *_Nullable filled,
                           uint32_t *_Nullable skipped);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_INTERNAL_FORMS_H_ */
