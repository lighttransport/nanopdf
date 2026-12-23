/* SPDX-License-Identifier: Apache-2.0
 * npdf-layers.h — optional content (ISO 32000-1 8.11), known as layers
 *
 * Layers start out as the document's default configuration (/OCProperties /D)
 * has them: its base state and ON/OFF lists. Usage application (/AS) is not
 * evaluated. An application may switch them; rendering, export and text
 * extraction then go by the new state. It belongs to the open document and is
 * never written to a file.
 */
#ifndef NANOPDF_LAYERS_H_
#define NANOPDF_LAYERS_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  uint32_t object_number; /* 0 for a heading */
  int depth;              /* nesting in the document's list of layers */
  int heading;            /* only a title for the layers that follow, one deeper */
  int listed;             /* 0: the author does not want it shown to users */
  int visible;
  int initially_visible;
  int locked; /* users should not switch it; the functions below still do */
} npdf_layer_info;

/* Layers and headings, in the order to present them in. */
uint32_t npdf_document_layer_count(npdf_document *doc);
int npdf_document_layer_info(npdf_document *doc, uint32_t index, npdf_layer_info *out);
/* UTF-8, maybe empty; free() it. */
char *_Owned _Nullable __null_terminated npdf_document_layer_name(npdf_document *doc,
                                                                  uint32_t index);
/* Switch a layer. Switching one on switches off those it excludes (radio
 * button groups). Returns 0 for a heading or an index out of range. */
int npdf_document_set_layer_visible(npdf_document *doc, uint32_t index, int visible);
/* Back to how the document wants them. */
void npdf_document_reset_layers(npdf_document *doc);

/* Whether the document has optional content at all. */
int npdf_layers_present(npdf_document *doc);
/* Whether content that carries the /OC entry `oc` (a group or a membership
 * dictionary, usually by reference) is shown. */
int npdf_layers_visible(npdf_document *doc, const npdf_value *oc);
/* The same for marked content: `name` is looked up in /Properties. */
int npdf_layers_named_visible(npdf_document *doc, const npdf_value *_Nullable resources,
                              const char *__null_terminated name);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_LAYERS_H_ */
