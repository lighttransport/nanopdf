/* SPDX-License-Identifier: Apache-2.0
 * Fonts embedded by the writer: only the characters in use are kept, they draw
 * like the whole font, and the text can be extracted again.
 * With an argument, also saves the PDFs there for a look in other viewers.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-writer.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      failures++;                                                     \
      fprintf(stderr, "FAIL %s:%d: " #cond "\n", __FILE__, __LINE__); \
    }                                                                 \
  } while (0)

static int read_file(const char *path, npdf_font_blob *out) {
  FILE *f = fopen(path, "rb");
  if (!f) return 0;
  fseek(f, 0, SEEK_END);
  long end = ftell(f);
  rewind(f);
  size_t size = end > 0 ? (size_t)end : 0;
  uint8_t *b = (uint8_t *)malloc(size ? size : 1);
  size_t got = b ? fread(b, 1, size, f) : 0;
  fclose(f);
  if (!b || got != size || !size) {
    free(b);
    return 0;
  }
  free(_Take(out->data));
  out->size = size;
  out->data = b;
  return 1;
}

static int add_text_page(npdf_writer *w, int font, const char *operand) {
  char content[4096];
  int n = snprintf(content, sizeof(content), "BT /F%d 24 Tf 20 40 Td %s Tj ET\n",
                   font, operand);
  if (n <= 0 || (size_t)n >= sizeof(content)) return 0;
  return npdf_writer_add_page(w, 420, 100, (const uint8_t *)content, (size_t)n);
}

/* Dark pixels of a page at double size, without substitute fonts. */
static size_t ink(npdf_document *doc, uint32_t page) {
  npdf_render_context *ctx = npdf_render_context_create(doc, 8u << 20);
  if (!ctx) return 0;
  uint8_t *__single _Owned _Nullable px = NULL;
  uint32_t w = 0, h = 0;
  size_t size = 0, dark = 0;
  npdf_render_context_page(ctx, page, 2.0, 0, NPDF_PIXEL_FORMAT_RGB, &px, &w, &h,
                           &size);
  if (px) {
    const uint8_t *__bidi_indexable v = npdf_bytes_view(px, size);
    for (size_t i = 0; i < size; i += 3) dark += v[i] < 128;
  }
  free(px);
  npdf_render_context_destroy(ctx);
  return dark;
}

/* Whether the page's extracted text contains `want`. */
__unsafe static int has_text(npdf_document *doc, uint32_t page, const char *want) {
  npdf_value value;
  npdf_value_init(&value);
  int found = 0;
  if (npdf_document_get_page(doc, page, &value)) {
    char *__single _Owned _Nullable text = NULL;
    size_t size = 0, n = strlen(want);
    npdf_page_extract_text(doc, &value, &text, &size);
    const uint8_t *__bidi_indexable t = npdf_bytes_view(text, size);
    for (size_t i = 0; text && !found && i + n <= size; ++i)
      found = npdf_memcmp_bytes(t + i, __null_terminated_to_indexable(want), n) == 0;
    if (!found && text) {
      fwrite(t, 1, size, stderr);
      fprintf(stderr, "<- does not contain \"%s\"\n", want);
    }
    free(text);
  }
  npdf_value_destroy(&value);
  return found;
}

static void save(const char *_Nullable out_dir, const char *name, const uint8_t *__counted_by(size) data,
                          size_t size) {
  if (!out_dir) return;
  char path[1024];
  snprintf(path, sizeof(path), "%s/%s.pdf", out_dir, name);
  FILE *f = fopen(path, "wb");
  if (!f) return;
  fwrite(data, 1, size, f);
  fclose(f);
}

/* Write a page in the font, reopen it and check it; then append a second page
 * as an update of that file. */
__unsafe static void check_font(const char *_Nullable out_dir, const char *name, const char *path, const char *text,
                                size_t max_size, size_t min_ink) {
  npdf_font_blob font = {0};
  if (!read_file(path, &font) || !font.data) {
    CHECK(!"font file");
    return;
  }
  uint8_t *__single _Owned _Nullable first = NULL;
  size_t first_size = 0;
  for (int update = 0; update < 2; ++update) {
    npdf_writer *_Owned _Nullable w = npdf_writer_create();
    if (!w) break;
    if (update) CHECK(npdf_writer_load_existing(w, npdf_bytes_view(first, first_size), first_size));
    int number = npdf_writer_add_unicode_font(w, name, font.data, font.size);
    CHECK(number == 1);
    size_t missing = 9;
    char *operand = npdf_writer_font_text(w, number, text, &missing);
    CHECK(operand && missing == 0);
    CHECK(npdf_writer_font_text_width(w, number, text) > 1);
    if (operand) CHECK(add_text_page(w, number, operand));
    free(operand);
    uint8_t *__single _Owned _Nullable pdf = NULL;
    size_t size = 0;
    if (update)
      CHECK(npdf_writer_write_incremental(w, &pdf, &size));
    else
      CHECK(npdf_writer_write(w, &pdf, &size));
    npdf_writer_destroy(w);
    printf("%s: %zu bytes from %zu\n", name, size, font.size);
    CHECK(size > 0 && size < max_size * (update ? 2 : 1));
    if (pdf) {
      if (!update) save(out_dir, name, npdf_bytes_view(pdf, size), size);
      npdf_document_out opened = {0};
      CHECK(npdf_document_open(npdf_bytes_view(pdf, size), size, &opened));
      npdf_document *_Owned _Nullable doc = _Take(opened.doc);
      if (doc) {
        CHECK(npdf_fallback_font_set_dir(doc, ""));
        CHECK(npdf_document_page_count(doc) == (update ? 2u : 1u));
        size_t dark = ink(doc, update ? 1 : 0);
        printf("  ink %zu\n", dark);
        CHECK(dark > min_ink);
        if (update) CHECK(ink(doc, 0) == dark);
        CHECK(has_text(doc, update ? 1 : 0, text));
        npdf_document_close(doc);
      }
    }
    if (update) {
      free(pdf);
    } else {
      first = pdf;
      first_size = size;
    }
  }
  free(first);
  free(_Take(font.data));
}

/* One-byte WinAnsi text, in a cut-down TrueType and a whole CFF font. */
__unsafe static void check_simple(const char *_Nullable out_dir, const char *name,
                                  const char *path, size_t max_size) {
  npdf_font_blob font = {0};
  if (!read_file(path, &font) || !font.data) {
    CHECK(!"font file");
    return;
  }
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (w) {
    int number = npdf_writer_add_font(w, name, font.data, font.size);
    CHECK(number == 1);
    CHECK(npdf_writer_font_text(w, number, "a", NULL) == NULL);
    CHECK(add_text_page(w, number, "(Caf\\351 \\200 \\223q\\224 \\226 fi)"));
    uint8_t *__single _Owned _Nullable pdf = NULL;
    size_t size = 0;
    CHECK(npdf_writer_write(w, &pdf, &size));
    printf("%s: %zu bytes from %zu\n", name, size, font.size);
    CHECK(size > 0 && size < max_size);
    if (pdf) {
      save(out_dir, name, npdf_bytes_view(pdf, size), size);
      npdf_document_out opened = {0};
      CHECK(npdf_document_open(npdf_bytes_view(pdf, size), size, &opened));
      npdf_document *_Owned _Nullable doc = _Take(opened.doc);
      if (doc) {
        CHECK(npdf_fallback_font_set_dir(doc, ""));
        CHECK(ink(doc, 0) > 500);
        CHECK(has_text(doc, 0, "Caf\xc3\xa9 \xe2\x82\xac"));
        npdf_document_close(doc);
      }
    }
    free(pdf);
    npdf_writer_destroy(w);
  }
  free(_Take(font.data));
}

__unsafe static void check_misuse(void) {
  npdf_font_blob font = {0};
  if (!read_file("fonts/tinos/Tinos-Regular.ttf", &font) || !font.data) return;
  npdf_writer *_Owned _Nullable w = npdf_writer_create();
  if (w) {
    CHECK(npdf_writer_add_font(w, "Bad", (const uint8_t *)"not a font", 10) == 0);
    CHECK(npdf_writer_add_unicode_font(w, "Cut", font.data, font.size / 4) == 0);
    int number = npdf_writer_add_unicode_font(w, "A (b)/c", font.data, font.size);
    CHECK(number == 1);
    size_t missing = 0;
    /* a character Tinos lacks, a malformed byte, and a repeated letter */
    char *operand = npdf_writer_font_text(w, number, "a\xe6\xbc\xa2\xff" "ba", &missing);
    CHECK(operand && (!strcmp(operand, "<00010000000000020001>") ||
                      !strcmp(operand, "<00010000000200030001>")));
    CHECK(missing == 1 || missing == 2); /* some fonts draw U+FFFD */
    free(operand);
    CHECK(npdf_writer_font_text(w, 2, "a", NULL) == NULL);
    double a = npdf_writer_font_text_width(w, number, "a");
    CHECK(fabs(a - 0.444) < 0.001);
    CHECK(fabs(npdf_writer_font_text_width(w, number, "aaa") - 3 * a) < 1e-9);
    npdf_writer_destroy(w);
  }
  free(_Take(font.data));
}

int main(int argc, char **argv) {
  const char *_Nullable out_dir = argc > 1 ? argv[1] : NULL;
  check_font(out_dir, "Tinos", "fonts/tinos/Tinos-Regular.ttf",
             "H\xc3\xa9llo \xce\xa9\xce\xbc\xce\xad\xce\xb3\xce\xb1 "
             "\xd0\x9f\xd1\x80\xd0\xb8 \xc7\xba", 20000, 1500);
  check_font(out_dir, "NotoSansJP", "fonts/noto-sans-jp/NotoSansJP-Regular.otf",
             "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae" "PDF 2026"
             "\xe5\xb9\xb4", 20000, 3000);
  check_font(out_dir, "STIX", "fonts/stix/STIXTwoMath-Regular.otf",
             "\xe2\x88\x91 \xe2\x88\x9a \xf0\x9d\x91\x93(x)", 20000, 500);
  check_simple(out_dir, "TinosSimple", "fonts/tinos/Tinos-Regular.ttf", 120000);
  check_simple(out_dir, "STIXSimple", "fonts/stix/STIXTwoMath-Regular.otf", 900000);
  check_misuse();
  if (failures) fprintf(stderr, "%d failure(s)\n", failures);
  return failures ? 1 : 0;
}
