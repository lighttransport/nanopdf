/* SPDX-License-Identifier: Apache-2.0
 * npdf-pages.h — make a PDF from pages of others: merge, split, reorder, turn, crop
 */
#ifndef NPDF_PAGES_H_
#define NPDF_PAGES_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  npdf_document *_Nullable _Unchecked doc; /* open and readable */
  uint32_t page;  /* 0-based */
  int turn;       /* clockwise, on top of how the page is turned already: a multiple of 90 */
  int cropped;    /* show only `crop`: left, bottom, right, top in the page's own coordinates.
                   * What is outside stays in the file. */
  double crop[4];
} npdf_page_pick;

typedef struct {
  /* Encrypt the output as this file is, which must be open: see npdf_shrink_options. */
  npdf_document *_Nullable _Unchecked encrypt_like;
  int trim_fonts; /* leave out characters that no page uses, which takes longer */
} npdf_copy_pages_options;

/* Things of the originals that the output does without */
typedef enum {
  NPDF_PAGES_NO_SIGNATURES = 1,  /* signature fields are there, but empty */
  NPDF_PAGES_NO_STRUCTURE = 2,   /* tags for screen readers */
  NPDF_PAGES_NO_ATTACHMENTS = 4, /* files attached to the document, not to a page */
  NPDF_PAGES_NO_SCRIPTS = 8,     /* of the document, not of fields */
  NPDF_PAGES_NO_XFA = 16         /* XFA forms: the ordinary fields stay */
} npdf_pages_loss;

typedef struct {
  size_t pages, fields, bookmarks; /* in the output; fields: at the top level */
  size_t renamed_fields; /* because another one had the name already */
  size_t dropped_links;  /* to pages that were not chosen */
  size_t unreadable;     /* objects of damaged files that were left out */
  unsigned losses;       /* npdf_pages_loss */
  const char *_Nullable _Unchecked __null_terminated error; /* static */
} npdf_copy_pages_report;

/* Write the pages `picks`, in that order, to a new file. They may come from several
 * documents, and a page may be there more than once. Pages keep their annotations,
 * links among them, form fields, layers and page labels; bookmarks stay if they
 * lead to one of the pages, along with the headings above them. Nothing else that
 * belongs only to other pages gets into the output. Fields of the same name from different files, or on repeated pages, get
 * names of their own ("name_2"), so that they can be filled in separately. Title,
 * author and so on are kept if all pages are from one document.
 *
 * Whether npdf_document_permissions() allows this is for the caller to check. `options`
 * and `report` may be NULL. Returns 1 on success; the caller frees *out. */
int npdf_copy_pages(const npdf_page_pick *__counted_by(count) picks, size_t count,
                    const npdf_copy_pages_options *_Nullable options,
                    uint8_t *_Owned _Nullable *out, size_t *out_size,
                    npdf_copy_pages_report *_Nullable report);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_PAGES_H_ */
