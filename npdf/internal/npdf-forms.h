/* SPDX-License-Identifier: Apache-2.0
 * npdf-forms.h — AcroForm fields: read them, and fill them through an
 * incremental update (C11 port of the core of src/form-manipulation.cc).
 *
 * Filling sets the terminal field's /V and the form's /NeedAppearances true,
 * so viewers regenerate the widget appearances (npdf-render does, see
 * npdf-annot-appearance.h); it does not write /AP streams. Text (/Tx) and choice (/Ch) fields take a text value; button
 * (/Btn) fields take a state name ("Off" or an on-state) applied to /V and to
 * each widget's /AS.
 */
#ifndef NPDF_INTERNAL_FORMS_H_
#define NPDF_INTERNAL_FORMS_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-safec.h"
#include "npdf-text-util.h"
#include "npdf-writer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Serialize `v` as PDF syntax (strings as hex, names #-escaped). Streams are
 * not supported (returns 0). Returns 1 on success. */
int npdf_value_serialize(const npdf_value *v, npdf_buffer *out);

/* Set dict[key] to a PDF text string: ASCII as is, otherwise UTF-16BE with a
 * BOM (surrogate pairs above U+FFFF). Returns 1 on success. */
int npdf_dict_set_text(npdf_value *dict, const char *__null_terminated key,
                       const char *__null_terminated utf8);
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

#ifdef __cplusplus
}
#endif

#endif /* NPDF_INTERNAL_FORMS_H_ */
