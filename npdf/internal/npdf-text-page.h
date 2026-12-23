/* SPDX-License-Identifier: Apache-2.0
 * npdf-text-page.h — the characters of a page as they are shown, to search and select
 *
 * Coordinates are in shown points from the top left corner of the page, as in
 * npdf_page_view. The characters are in the order in which the page shows them,
 * with the spaces and line ends added that a reader sees but the file leaves out.
 */
#ifndef NPDF_TEXT_PAGE_H_
#define NPDF_TEXT_PAGE_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  /* The corners, as the character stands: lower left, lower right, upper right,
   * upper left. */
  float quad[8];
  float size;
  uint32_t unicode; /* '\n' at the end of a line; no ligatures of Latin letters */
  uint32_t line;
  uint32_t font_id; /* object number of the font, 0 if it has none */
  uint8_t vertical;
  uint8_t added; /* a space or line end that is not in the file */
} npdf_text_char;

typedef struct {
  double width, height;
  size_t count, capacity;
  npdf_text_char *_Nullable _Owned __counted_by_or_null(capacity) chars;
} npdf_text_page;

/* Returns 0 if there is no such page or memory runs out. Destroy it in any case. */
int npdf_document_text_page(npdf_document *doc, uint32_t index, npdf_text_page *out);
void npdf_text_page_destroy(npdf_text_page *_Empties page);

/* The next match at or after character `from`: characters *first to *last. White space
 * matches any white space, and words divided at a line end are found whole. */
int npdf_text_page_find(const npdf_text_page *page, const char *__null_terminated query,
                        int case_sensitive, size_t from, size_t *first, size_t *last);

/* The character nearest to a point, preferring those on the same line, and how far it
 * is. Returns 0 if the page has no text. */
int npdf_text_page_nearest(const npdf_text_page *page, double x, double y, size_t *index,
                           double *distance);

/* The box around the characters from `first` that are on one line, up to `last`.
 * Returns the number of characters, with the line end; *visible is 0 if there is
 * nothing but the line end. */
size_t npdf_text_page_segment(const npdf_text_page *page, size_t first, size_t last,
                              double quad[8], int *visible);

/* The characters `first` to `last` as UTF-8. NULL if memory runs out. */
char *_Nullable _Owned __null_terminated npdf_text_page_copy(const npdf_text_page *page,
                                                             size_t first, size_t last);

#ifdef __cplusplus
}
#endif
#endif /* NPDF_TEXT_PAGE_H_ */
