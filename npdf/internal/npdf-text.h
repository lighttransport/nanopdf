/* SPDX-License-Identifier: Apache-2.0
 * npdf-text.h — Pure C11 PDF text extraction
 *
 * Extracts Unicode text from page content streams. Supports the common text
 * operators (BT/ET, Tf, Td/TD/Tm, Tj/TJ/'/"), the ToUnicode CMap path, the
 * WinAnsi / Standard encodings with /Differences, and an identity fallback.
 */
#ifndef NPDF_INTERNAL_TEXT_H_
#define NPDF_INTERNAL_TEXT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-object.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Extract the text of a page into a malloc'd UTF-8 string.
 * `page_dict` is the resolved /Type /Page dictionary. Returns 1 on success
 * (the string may be empty). On failure returns 0. */
int npdf_page_extract_text(npdf_document *doc, const npdf_value *page_dict,
                           char *_Owned _Nullable *out_text, size_t *out_len);

/* Convenience: extract the text of page `index` (0-based) of the document.
 * Walks the page tree internally. Returns 1 on success. */
int npdf_document_extract_page_text(npdf_document *doc, uint32_t index,
                                    char *_Owned _Nullable *out_text, size_t *out_len);

/* --- text runs (position-aware, foundation for layout) --- */

typedef enum {
  NPDF_TEXT_WRITING_HORIZONTAL = 0,
  NPDF_TEXT_WRITING_VERTICAL = 1
} npdf_text_writing_mode;

typedef struct {
  char *_Nullable _Owned __null_terminated text; /* UTF-8 (owned) */
  double x;   /* text-space x of the run's start */
  double y;   /* text-space baseline y */
  double size;
  npdf_text_writing_mode writing_mode;
} npdf_text_run;

void npdf_text_run_destroy(npdf_text_run *_Nullable run);
void npdf_text_runs_destroy(npdf_text_run *_Owned _Nullable runs,
                            uint32_t count);

/* Initialize *out to NULL and *count to zero. Reusing the same pair releases
 * its previous runs. On success return 1. Release with npdf_text_runs_destroy. */
int npdf_page_extract_text_runs(npdf_document *doc, const npdf_value *page_dict,
                                npdf_text_run *_Owned _Nullable *out, uint32_t *count);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_INTERNAL_TEXT_H_ */
