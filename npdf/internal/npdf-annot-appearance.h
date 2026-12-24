/* SPDX-License-Identifier: Apache-2.0
 * npdf-annot-appearance.h — appearances for annotations that have none
 *
 * Annotations normally carry their drawing in /AP. Where it is missing, or a
 * form asks for text fields to be redrawn (/NeedAppearances), this module
 * writes an equivalent content stream from the annotation's properties.
 *
 * Covered: form fields (text, choice, check boxes, radio buttons, push button
 * captions), Square, Circle, Line, Ink, Polygon, PolyLine, Highlight,
 * Underline, StrikeOut, Squiggly, FreeText, Text, and Link borders. Signature
 * fields, Stamp, Caret and FileAttachment are only drawn from their /AP.
 */
#ifndef NPDF_ANNOT_APPEARANCE_H_
#define NPDF_ANNOT_APPEARANCE_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-safec.h"
#include "npdf-text-util.h"
#include "npdf-writer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Advance of one character code, in ems, of /Font entry `font`. `renderer` is
 * the pointer given to npdf_annot_appearance; the link-time type check of
 * Safe C does not allow naming its type here. */
typedef double npdf_measure_code_fn(void *renderer, const npdf_value *resources,
                                    const char *__null_terminated font,
                                    uint8_t code);

/* Copy the catalog's /AcroForm; `out` stays null if there is none. */
void npdf_annot_acroform(npdf_document *doc, npdf_value *out);

/* Field type of a widget ("Tx", "Btn", ...), inherited from its parents.
 * Returns 0 if it has none. */
int npdf_annot_field_type(npdf_document *doc, const npdf_value *annot,
                          char type[8]);

/* Read up to `max` numbers of dict[key]; returns how many there are. */
size_t npdf_annot_numbers(npdf_document *doc, const npdf_value *dict,
                          const char *__null_terminated key,
                          double *__counted_by(max) out, size_t max);

/* Write the content, in default user space, and its /Resources. Returns 0 if
 * there is nothing to draw. */
int npdf_annot_appearance(npdf_document *doc, const npdf_value *annot,
                          const npdf_value *acroform,
                          npdf_measure_code_fn *measure, void *renderer,
                          npdf_buffer *content, npdf_value *resources);

/* The same for a form field's widget, to be stored as its /AP by `w`, in which `doc` is
 * open. Characters that the field's font does not have are shown in Helvetica or in the
 * writer's form font, see npdf_writer_set_form_font. `missing` receives how many neither
 * has; without a form font they get a Japanese font that is not embedded. */
int npdf_annot_field_appearance(npdf_document *doc, npdf_writer *w, const npdf_value *annot,
                                const npdf_value *acroform, npdf_buffer *content,
                                npdf_value *resources, size_t *missing);

/* The same for an annotation that is not a form field. */
int npdf_annot_stored_appearance(npdf_document *doc, npdf_writer *w, const npdf_value *annot,
                                 const npdf_value *acroform, npdf_buffer *content,
                                 npdf_value *resources, size_t *missing);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_ANNOT_APPEARANCE_H_ */
