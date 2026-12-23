/* SPDX-License-Identifier: Apache-2.0
 * npdf-lost-font.h — text whose font is missing from a damaged file
 *
 * Without its font nothing says which characters the codes of a text stand for. Most
 * fonts for Latin text use ASCII, though, and text in ASCII can be told by its words.
 * What does not read like that (glyph numbers, symbols, codes made up for a subset)
 * is left alone: no text is better than wrong text.
 */
#ifndef NPDF_LOST_FONT_H_
#define NPDF_LOST_FONT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-font.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NPDF_LOST_FONTS_MAX 64

/* What a content stream shows with one font. */
typedef struct {
  char name[64];
  size_t shown;    /* codes */
  size_t ascii;    /* of these, printable */
  size_t neutral;  /* spaces, and what fills lines */
  size_t words;    /* letters in a row of three or more */
  size_t digits;
  size_t letters, vowels;
  uint32_t seen[8]; /* bit per code */
} npdf_lost_font;

typedef struct {
  size_t count;
  npdf_lost_font fonts[NPDF_LOST_FONTS_MAX];
} npdf_lost_fonts;

/* Look at the text of a content stream. */
void npdf_lost_fonts_scan(npdf_lost_fonts *f, const uint8_t *__counted_by(size) data, size_t size);

/* Whether the text shown with the font called `name` is ASCII. */
int npdf_lost_font_is_ascii(const npdf_lost_fonts *f, const char *__null_terminated name);

/* Make `font`, whose dictionary is missing, one for ASCII text, or one that knows no
 * character. The widths are those of Times. */
void npdf_lost_font_prepare(npdf_font *font, int ascii);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_LOST_FONT_H_ */
