/* SPDX-License-Identifier: Apache-2.0
 * npdf-lost-font.c — see npdf-lost-font.h
 */
#include "npdf-lost-font.h"

#include <stdio.h>
#include <string.h>

#include "npdf-content.h"

/* A gap in a TJ array, in thousandths of the font size, that is a space. */
#define LOST_FONT_GAP 180
#define LOST_FONT_STATES 64

static int is_letter(uint8_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_digit(uint8_t c) { return c >= '0' && c <= '9'; }
static int is_vowel(uint8_t c) {
  c |= 0x20;
  return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' || c == 'y';
}

/* Count the string; `run` letters came right before it. */
static void note(npdf_lost_font *f, const uint8_t *__counted_by(size) text, size_t size, size_t *run) {
  for (size_t i = 0; i < size; ++i) {
    const uint8_t c = text[i];
    ++f->shown;
    f->ascii += c >= 0x20 && c < 0x7f;
    f->seen[c >> 5] |= 1u << (c & 31);
    f->digits += (size_t)is_digit(c);
    f->neutral += c == ' ' || c == '.' || c == '-';
    if (!is_letter(c)) {
      *run = 0;
      continue;
    }
    ++*run;
    f->words += *run == 3 ? 3 : *run > 3;
    ++f->letters;
    f->vowels += (size_t)is_vowel(c);
  }
}

static int is_op(const npdf_content_token *t, const char *__null_terminated name) {
  const size_t n = strlen(name);
  if (t->kind != NPDF_CTOK_OPERATOR || t->op_len != n || !t->op) return 0;
  const char *__bidi_indexable op = __null_terminated_to_indexable(t->op);
  return npdf_memcmp_bytes(op, __null_terminated_to_indexable(name), n) == 0;
}

static size_t find(npdf_lost_fonts *f, const char *__null_terminated _Noescape name) {
  size_t i = 0;
  while (i < f->count && strcmp(f->fonts[i].name, name) != 0) ++i;
  if (i == f->count && i < NPDF_LOST_FONTS_MAX) {
    snprintf(f->fonts[i].name, sizeof(f->fonts[i].name), "%s", name);
    ++f->count;
  }
  return i;
}

static void note_token(npdf_lost_font *f, const npdf_content_token *t) {
  size_t run = 0;
  if (t->kind == NPDF_CTOK_STRING && t->str) note(f, t->str, t->str_len, &run);
  if (t->kind != NPDF_CTOK_ARRAY || !t->elements) return;
  for (size_t i = 0; i < t->elem_count && i < t->elem_cap; ++i) {
    const npdf_content_element *e = &t->elements[i];
    if (e->kind == NPDF_CTOK_NUMBER && (e->number < -LOST_FONT_GAP || e->number > LOST_FONT_GAP * 4)) run = 0;
    if (e->kind == NPDF_CTOK_STRING && e->str) note(f, e->str, e->str_len, &run);
  }
}

void npdf_lost_fonts_scan(npdf_lost_fonts *f, const uint8_t *__counted_by(size) data, size_t size) {
  npdf_memset_bytes(f, 0, sizeof(*f));
  size_t font = NPDF_LOST_FONTS_MAX, saved[LOST_FONT_STATES], states = 0;
  char name[64] = "";
  npdf_parser p;
  npdf_parser_init(&p, data, size);
  for (int more = 1; more;) {
    npdf_content_token t = {0};
    more = npdf_content_next(&p, &t) && t.kind != NPDF_CTOK_EOF;
    if (more && t.kind == NPDF_CTOK_NAME) {
      if (t.name) snprintf(name, sizeof(name), "%s", t.name);
    } else if (more && is_op(&t, "Tf")) {
      font = find(f, name);
    } else if (more && is_op(&t, "q")) {
      if (states < LOST_FONT_STATES) saved[states] = font;
      ++states;
    } else if (more && is_op(&t, "Q") && states) {
      --states;
      if (states < LOST_FONT_STATES) font = saved[states];
    } else if (more && is_op(&t, "BI")) {
      npdf_value image;
      npdf_value_init(&image);
      npdf_content_inline_image(&p, &image);
      npdf_value_destroy(&image);
    } else if (more && font < NPDF_LOST_FONTS_MAX) {
      note_token(&f->fonts[font], &t);
    }
    npdf_content_token_destroy(&t);
  }
}

int npdf_lost_font_is_ascii(const npdf_lost_fonts *f, const char *__null_terminated name) {
  size_t i = 0;
  while (i < f->count && strcmp(f->fonts[i].name, name) != 0) ++i;
  if (i == f->count) return 0;
  const npdf_lost_font *font = &f->fonts[i];
  int distinct = 0;
  for (int k = 0; k < 8; ++k)
    for (uint32_t bits = font->seen[k]; bits; bits &= bits - 1) ++distinct;
  if (font->shown < 8 || distinct < 5) return 0;
  if (font->ascii * 100 < font->shown * 95) return 0;
  const size_t signs = font->shown - font->neutral;
  if (font->words < 6 || font->words * 4 < signs || (font->words + font->digits) * 2 < signs) return 0;
  /* Words have vowels, codes given out at random too many or too few. */
  return font->letters < 20 ||
         (font->vowels * 100 >= font->letters * 15 && font->vowels * 100 <= font->letters * 65);
}

/* In files whose text is ASCII, 0x91 to 0x97 are these signs or not in use. Other codes
 * differ from font to font. */
static const uint16_t kSigns[7] = {0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014};

static const uint16_t kWidths[95] = {
    250, 333, 408, 500, 500, 833, 778, 180, 333, 333, 500, 564, 250, 333, 250, 278, 500, 500, 500,
    500, 500, 500, 500, 500, 500, 500, 278, 278, 564, 564, 564, 444, 921, 722, 667, 667, 722, 611,
    556, 722, 722, 333, 389, 722, 611, 889, 722, 722, 556, 722, 667, 556, 611, 722, 722, 944, 722,
    722, 611, 333, 278, 333, 469, 500, 333, 444, 500, 444, 500, 444, 333, 500, 500, 278, 278, 500,
    278, 778, 500, 500, 500, 500, 333, 389, 278, 500, 500, 722, 500, 500, 444, 480, 200, 480, 541};

void npdf_lost_font_prepare(npdf_font *font, int ascii) {
  for (uint32_t c = 0; c < 256; ++c) {
    font->encoding[c] = 0xfffd;
    font->encoding_known[c] = 1;
    if (ascii && c >= 0x20 && c < 0x7f) {
      font->encoding[c] = c;
      font->simple_widths[c] = kWidths[c - 0x20];
    }
    if (ascii && c >= 0x91 && c <= 0x97) font->encoding[c] = kSigns[c - 0x91];
  }
}
