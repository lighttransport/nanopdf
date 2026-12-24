/* SPDX-License-Identifier: Apache-2.0
 * npdf-pdfa.h — check files against PDF/A-1, -2, -3 and -4 (ISO 19005)
 */
#ifndef NPDF_PDFA_H_
#define NPDF_PDFA_H_

#include "npdf-document.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  NPDF_PDFA_FILE_HEADER = 1,
  NPDF_PDFA_FILE_TRAILER,
  NPDF_PDFA_XREF_STREAM,
  NPDF_PDFA_ENCRYPTED,
  NPDF_PDFA_FILTER,
  NPDF_PDFA_EXTERNAL_STREAM,
  NPDF_PDFA_LIMIT,
  NPDF_PDFA_METADATA,
  NPDF_PDFA_IDENTIFICATION,
  NPDF_PDFA_INFO_MISMATCH,
  NPDF_PDFA_XMP_PROPERTY,
  NPDF_PDFA_OUTPUT_INTENT,
  NPDF_PDFA_ICC_PROFILE,
  NPDF_PDFA_DEVICE_COLOR,
  NPDF_PDFA_FONT_NOT_EMBEDDED,
  NPDF_PDFA_FONT_DICTIONARY,
  NPDF_PDFA_NO_UNICODE,
  NPDF_PDFA_TRANSPARENCY,
  NPDF_PDFA_GRAPHICS_STATE,
  NPDF_PDFA_OPERATOR,
  NPDF_PDFA_IMAGE,
  NPDF_PDFA_XOBJECT,
  NPDF_PDFA_ANNOTATION,
  NPDF_PDFA_APPEARANCE,
  NPDF_PDFA_FORM,
  NPDF_PDFA_ACTION,
  NPDF_PDFA_EMBEDDED_FILE,
  NPDF_PDFA_LAYERS,
  NPDF_PDFA_STRUCTURE,
  NPDF_PDFA_LANGUAGE,
  NPDF_PDFA_PERMISSIONS,
} npdf_pdfa_rule;

typedef struct {
  npdf_pdfa_rule rule;
  uint32_t object; /* object number, 0 if none applies */
  uint32_t page;   /* 0-based, UINT32_MAX if none applies */
  char detail[96]; /* what was found, in English */
} npdf_pdfa_issue;

typedef struct {
  /* The level checked against, and the one the file claims (0, "" if none). */
  int part;
  char conformance; /* 'A', 'B' or 'U'; of part 4: 0, 'E' or 'F' */
  int claimed_part;
  char claimed_conformance;
  /* No issue was found. This is not a certificate: see npdf_pdfa_check. */
  int passed;
  /* The file needs a password, so all it says is that it is encrypted. */
  int locked;
  size_t issue_cap;
  npdf_pdfa_issue *_Nullable _Owned __counted_by_or_null(issue_cap) issues;
  size_t issue_count;
  size_t total; /* also counts issues beyond the first 1000 */
} npdf_pdfa_report;

/* Check a PDF against a level: part 1 to 3 and conformance 'A', 'B' or 'U', part 4 and
 * conformance 0, 'E' (engineering) or 'F' (with any embedded files), or 0 and 0 for the level the file claims (PDF/A-2b if it claims none). Returns 0
 * if the file cannot be opened or the level does not exist. `out` must be
 * zeroed; destroy it afterwards.
 *
 * Not checked: whether glyph widths and characters agree with the embedded fonts,
 * details of the file syntax such as spacing, value types in the XMP, the contents
 * of embedded files, and most of the requirements on the structure tree. */
int npdf_pdfa_check(const uint8_t *__counted_by(size) data, size_t size, int part,
                    char conformance, npdf_pdfa_report *out);
/* The same for a file that needs a password (UTF-8). PDF/A forbids encryption, so
 * it cannot pass, but the report shows what else is wrong. */
int npdf_pdfa_check_password(const uint8_t *__counted_by(size) data, size_t size,
                             const char *__null_terminated password, int part,
                             char conformance, npdf_pdfa_report *out);
void npdf_pdfa_report_destroy(npdf_pdfa_report *_Empties report);

/* One sentence on what a rule asks for. */
const char *__null_terminated npdf_pdfa_rule_text(npdf_pdfa_rule rule);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_PDFA_H_ */
