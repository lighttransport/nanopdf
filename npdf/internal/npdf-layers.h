/* SPDX-License-Identifier: Apache-2.0
 * npdf-layers.h — optional content (ISO 32000-1 8.11): what is switched off
 *
 * Uses the document's default configuration (/OCProperties /D): its base
 * state and ON/OFF lists. Usage application (/AS) is not evaluated.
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
  int present;  /* the document has optional content */
  int base_off; /* groups are off unless listed */
  size_t cap;
  /* object numbers of the groups in the other state than the base */
  uint32_t *_Owned _Nullable __counted_by_or_null(cap) listed;
  size_t count;
} npdf_layers;

/* `out` must be zeroed. */
void npdf_layers_load(npdf_document *doc, npdf_layers *out);
void npdf_layers_destroy(npdf_layers *_Empties layers);

/* Whether content that carries the /OC entry `oc` (a group or a membership
 * dictionary, usually by reference) is shown. */
int npdf_layers_visible(npdf_document *doc, const npdf_layers *layers,
                        const npdf_value *oc);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_LAYERS_H_ */
