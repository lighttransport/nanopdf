/* SPDX-License-Identifier: Apache-2.0
 * Damaged files: the objects are found without the xref sections.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-annot-write.h"
#include "npdf-document.h"
#include "npdf-forms.h"
#include "npdf-safec.h"
#include "npdf-shrink.h"
#include "npdf-writer.h"

static _Atomic int failures;
#define CHECK(c)                                          \
  do {                                                    \
    if (!(c)) {                                           \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
      ++failures;                                         \
    }                                                     \
  } while (0)

#define HEAD "%PDF-1.7\n"
#define CATALOG "1 0 obj\n<</Type/Catalog/Pages 2 0 R>>\nendobj\n"
#define PAGES "2 0 obj\n<</Type/Pages/Kids[3 0 R]/Count 1>>\nendobj\n"
#define PAGE(w) "3 0 obj\n<</Type/Page/Parent 2 0 R/MediaBox[0 0 " #w " 50]>>\nendobj\n"
#define TRAILER "trailer\n<</Size 9/Root 1 0 R>>\n"
#define NO_INDEX "startxref\n99999999\n%%EOF\n"

/* The width of page 1, 0 if there is no page, or -1 if the file does not open. */
static int width_of(const uint8_t *__counted_by(size) data, size_t size,
                    const char *__null_terminated password, int *repaired) {
  npdf_document_out d = {0};
  *repaired = 0;
  npdf_document_open_password(data, size, password, &d);
  npdf_document *doc = _Take(d.doc);
  if (!doc) return -1;
  *repaired = npdf_document_is_repaired(doc);
  int width = 0;
  npdf_value page;
  npdf_value_init(&page);
  if (npdf_document_get_page(doc, 0, &page)) {
    const npdf_value *box = npdf_value_dict_get_const(&page, "MediaBox");
    const npdf_value *right = box && box->kind == NPDF_VALUE_ARRAY && npdf_value_array_length(box) == 4
                                  ? npdf_value_array_get_const(box, 2)
                                  : NULL;
    if (right) width = (int)npdf_value_as_integer(right);
  }
  npdf_value_destroy(&page);
  npdf_document_close(doc);
  return width;
}

static int text_width(const char *__null_terminated text) {
  const size_t n = strlen(text);
  int repaired = 0;
  const int width =
      width_of(npdf_bytes_view(__null_terminated_to_indexable(text), n), n, "", &repaired);
  CHECK(width < 0 || repaired == 2);
  return width;
}

static void check_versions(void) {
  /* no trailer, no end */
  CHECK(text_width(HEAD CATALOG PAGES PAGE(70)) == 70);
  /* the wrong place, and no catalog in the trailer */
  CHECK(text_width(HEAD CATALOG PAGES PAGE(70) "trailer\n<</Root 0 0 R>>\nstartxref\n30\n%%EOF") == 70);
  /* a table with nonsense in it */
  CHECK(text_width("%PDF-1.7\nxref\n0 2\n00000?0000 65535 f \n" CATALOG PAGES PAGE(70) TRAILER
                   "startxref\n9\n%%EOF") == 70);
  /* the last version counts, unless it is cut off */
  CHECK(text_width(HEAD PAGE(60) CATALOG PAGES PAGE(70) TRAILER NO_INDEX) == 70);
  CHECK(text_width(HEAD CATALOG PAGES PAGE(70) "3 0 obj\n<</Type/Page/Media") == 70);
  /* what looks like objects in a stream is none, whatever its length says */
  CHECK(text_width(HEAD CATALOG PAGES PAGE(70) "4 0 obj\n<</Length 98>>\nstream\n" PAGE(60)
                       "\nendstream endobj" PAGE(61) "endstream\nendobj\n" TRAILER NO_INDEX) != 60);
  CHECK(text_width(HEAD CATALOG PAGES PAGE(70) "4 0 obj\n<</Length 5>>\nstream\n" PAGE(60)
                       "\nendstream\nendobj\n" TRAILER NO_INDEX) == 70);
  /* objects that do not end properly */
  CHECK(text_width(HEAD CATALOG PAGES "3 0 obj\n<</Type/Page/Parent 2 0 R/MediaBox[0 0 70 50]>>\n"
                       "4 0 obj\nnull\nendobj\n") == 70);
  /* nothing to find */
  CHECK(text_width(HEAD "just some words that go on for a while\n" NO_INDEX) == -1);
}

/* Object 3 is in object stream 5: its page is 80 wide. */
#define PACK                                                            \
  "5 0 obj\n<</Type/ObjStm/N 1/First 4/Length 59>>\nstream\n"           \
  "3 0 <</Type/Page/Parent 2 0 R/MediaBox[0 0 80 50]       >>\n"         \
  "endstream\nendobj\n"

static void check_packs(void) {
  CHECK(text_width(HEAD CATALOG PAGES PACK TRAILER NO_INDEX) == 80);
  CHECK(text_width(HEAD CATALOG PAGES PAGE(70) PACK TRAILER NO_INDEX) == 80);
  CHECK(text_width(HEAD CATALOG PAGES PACK PAGE(70) TRAILER NO_INDEX) == 70);
  /* a stream that was replaced says nothing any more */
  CHECK(text_width(HEAD CATALOG PAGES PAGE(70) PACK "5 0 obj\nnull\nendobj\n" TRAILER NO_INDEX) == 70);
}

/* One wrong entry: the rest of the index stays in use. */
static void check_partly(void) {
  const char *__null_terminated text =
      HEAD CATALOG PAGES PAGE(70)
      "xref\n0 4\n0000000000 65535 f \n0000000009 00000 n \n0000000054 00000 n \n"
      "0000000110 00000 n \n" TRAILER "startxref\n168\n%%EOF\n";
  const size_t n = strlen(text);
  int repaired = 1;
  CHECK(width_of(npdf_bytes_view(__null_terminated_to_indexable(text), n), n, "", &repaired) == 70);
  CHECK(repaired == 1);
  /* the offset may point to the line break before the table */
  text = HEAD CATALOG PAGES PAGE(70)
      "xref\n0 4\n0000000000 65535 f \n0000000009 00000 n \n0000000054 00000 n \n"
      "0000000105 00000 n \n" TRAILER "startxref\n167\n%%EOF\n";
  CHECK(width_of(npdf_bytes_view(__null_terminated_to_indexable(text), n), n, "", &repaired) == 70);
  CHECK(repaired == 0);
}

/* The widths of all pages, as digits. */
static void check_pages(int line, const char *__null_terminated text, uint64_t widths) {
  const size_t n = strlen(text);
  npdf_document_out d = {0};
  npdf_document_open(npdf_bytes_view(__null_terminated_to_indexable(text), n), n, &d);
  npdf_document *doc = _Take(d.doc);
  uint64_t found = 0;
  if (doc) {
    const uint32_t count = npdf_document_page_count(doc);
    npdf_value pages;
    npdf_value_init(&pages);
    const int tree = npdf_document_get_pages(doc, &pages);
    const npdf_value *said = tree ? npdf_value_dict_get_const(&pages, "Count") : NULL;
    if (count && !(said && npdf_value_as_integer(said) == (int64_t)count)) {
      printf("FAIL line %d: count\n", line);
      ++failures;
    }
    npdf_value_destroy(&pages);
    for (uint32_t i = 0; i < count; ++i) {
      npdf_value page;
      npdf_value_init(&page);
      npdf_document_get_page(doc, i, &page);
      const npdf_value *box = npdf_value_dict_get_const(&page, "MediaBox");
      const npdf_value *right = box && box->kind == NPDF_VALUE_ARRAY ? npdf_value_array_get_const(box, 2) : NULL;
      found = found * 10 + (right ? (uint64_t)npdf_value_as_integer(right) : 0);
      npdf_value_destroy(&page);
    }
    npdf_document_close(doc);
  }
  if (found != widths) {
    printf("FAIL line %d: pages %llu\n", line, (unsigned long long)found);
    ++failures;
  }
}

#define CHECK_PAGES(text, widths) check_pages(__LINE__, text, widths)
#define LEAF(n, parent, w) \
  #n " 0 obj\n<</Type/Page/Parent " #parent " 0 R/MediaBox[0 0 " #w " 9]>>\nendobj\n"
#define ORPHAN(n, w) #n " 0 obj\n<</Type /Page /MediaBox[0 0 " #w " 9]>>\nendobj\n"
#define NODE(n, kids, more) #n " 0 obj\n<</Type/Pages/Count 7/Kids[" kids "]" more ">>\nendobj\n"

/* Files that end too early: what is lost of the page tree is made again. */
static void check_cut(void) {
  /* neither catalog nor tree; the order is that of the file */
  CHECK_PAGES(HEAD LEAF(9, 2, 1) LEAF(4, 2, 2) LEAF(6, 2, 3), 123);
  CHECK_PAGES(HEAD ORPHAN(9, 1) ORPHAN(4, 2), 12);
  /* a version that came later doesn't move its page */
  CHECK_PAGES(HEAD LEAF(5, 2, 1) LEAF(6, 2, 2) LEAF(5, 2, 3), 32);
  /* only the catalog is lost: a page that the tree doesn't mention was deleted */
  CHECK_PAGES(HEAD LEAF(5, 2, 1) LEAF(6, 2, 2) LEAF(7, 2, 3) NODE(2, "7 0 R 5 0 R", ""), 31);
  /* only the root of the tree is lost */
  CHECK_PAGES(HEAD CATALOG LEAF(5, 3, 1) LEAF(6, 3, 2) NODE(3, "5 0 R 6 0 R", "/Parent 2 0 R")
                  LEAF(7, 4, 3) LEAF(8, 2, 4), 1234);
  /* nodes in the middle are lost: they are made where the tree has them */
  CHECK_PAGES(HEAD CATALOG LEAF(7, 4, 1) LEAF(8, 4, 2) LEAF(5, 3, 3) LEAF(6, 2, 4) LEAF(9, 2, 5)
                  NODE(2, "3 0 R 6 0 R 4 0 R 11 0 R", ""), 3412);
  /* or, if nothing says where, in place of one that nothing is known about */
  CHECK_PAGES(HEAD CATALOG LEAF(7, 4, 1) LEAF(6, 2, 4) NODE(2, "3 0 R 6 0 R", ""), 14);
  /* no page is made up */
  CHECK_PAGES(HEAD CATALOG NODE(2, "3 0 R 6 0 R", "") LEAF(6, 2, 4), 4);
  CHECK_PAGES(HEAD CATALOG "5 0 obj\n<</Type/Font>>\nendobj\n", 0);
  /* a tree that goes in circles */
  CHECK_PAGES(HEAD LEAF(7, 3, 1) NODE(3, "4 0 R 7 0 R", "/Parent 4 0 R") NODE(4, "3 0 R", "/Parent 3 0 R"), 0);
  /* the last object stream is cut off: the first of its objects are still there */
  CHECK_PAGES(HEAD "5 0 obj\n<</Type/ObjStm/N 3/First 16/Length 999>>\nstream\n"
                   "3 0 4 56 7 112  "
                   "<</Type/Page/Parent 2 0 R/MediaBox[0 0 1 9]>>           "
                   "<</Type/Page/Parent 2 0 R/MediaBox[0 0 2 9]>>           "
                   "<</Type/Page/Par", 12);
}

/* Shrinking makes a sound file even if there is nothing to gain. */
static void check_shrink(void) {
  const char *__null_terminated text =
      HEAD CATALOG LEAF(5, 3, 1) "6 0 obj\n<</Type/Page/Parent 3 0 R/Annots 7 0 R/MediaBox[0 0 2 9]>>\nendobj\n"
      "7 0 obj\n[<</Type/Annot/Rect[0 0";
  const size_t n = strlen(text);
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t size = 0;
  npdf_shrink_report report = {0};
  const int ok = npdf_shrink(npdf_bytes_view(__null_terminated_to_indexable(text), n), n, NULL, &out,
                             &size, &report);
  CHECK(ok && !report.unchanged);
  int repaired = 1;
  if (out) CHECK(width_of(npdf_bytes_view(out, size), size, "", &repaired) == 1);
  CHECK(!repaired);
  free(out);
}

static int has_value(const uint8_t *__counted_by(size) data, size_t size,
                     const char *__null_terminated password, const char *__null_terminated value) {
  npdf_document_out opened = {0};
  int found = 0;
  npdf_document_open_password(data, size, password, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (!doc) return 0;
  const uint32_t n = npdf_document_form_field_count(doc);
  for (uint32_t i = 0; i < n; ++i) {
    npdf_form_field_info info;
    if (npdf_document_get_form_field(doc, i, &info) &&
        !strcmp(info.value, value))
      found = 1;
  }
  npdf_document_close(doc);
  return found;
}

/* An update would refer to the lost index, so the writer starts from a sound copy. */
static void check_edit(const uint8_t *__counted_by(size) data, size_t size,
                       const char *__null_terminated password, int width, int rewritten) {
  static const double rect[4] = {10, 10, 30, 30};
  npdf_writer *w = npdf_writer_create();
  CHECK(w != NULL);
  if (!w) return;
  CHECK(!npdf_writer_is_rewritten(w));
  CHECK(npdf_writer_load_existing_password(w, data, size, password));
  CHECK(npdf_writer_is_rewritten(w) == rewritten);
  CHECK(npdf_writer_add_annotation(w, 0, "Text", rect, NULL, "a note") != 0);
  CHECK(npdf_writer_set_field_value(w, "name", "Filled in"));
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t out_size = 0;
  CHECK(npdf_writer_write_incremental(w, &out, &out_size));
  npdf_writer_destroy(w);
  int repaired = 1;
  if (out) {
    CHECK(width_of(npdf_bytes_view(out, out_size), out_size, password, &repaired) == width);
    CHECK(!repaired);
    CHECK(has_value(npdf_bytes_view(out, out_size), out_size, password, "Filled in"));
    /* and once more, now as an ordinary update */
    npdf_writer *again = npdf_writer_create();
    if (again) {
      CHECK(npdf_writer_load_existing_password(again, npdf_bytes_view(out, out_size), out_size, password));
      CHECK(!npdf_writer_is_rewritten(again));
      npdf_writer_destroy(again);
    }
  }
  free(out);
}

/* What a signature covers would change, so damaged signed files are left alone. */
static void check_signed(void) {
  const char *__null_terminated text =
      HEAD CATALOG LEAF(5, 3, 1) "6 0 obj\n<</Type/Page/Parent 3 0 R/V 7 0 R/MediaBox[0 0 2 9]>>\nendobj\n"
      "7 0 obj\n<</Type/Sig/ByteRange[0 1 2 3]/Contents<00>>>\nendobj\n";
  const size_t n = strlen(text);
  npdf_writer *w = npdf_writer_create();
  CHECK(w != NULL);
  if (!w) return;
  CHECK(!npdf_writer_load_existing(w, npdf_bytes_view(__null_terminated_to_indexable(text), n), n));
  CHECK(!npdf_writer_is_rewritten(w));
  npdf_writer_destroy(w);
}

static void check_file(const char *__null_terminated path, const char *__null_terminated password) {
  enum { ROOM = 1 << 20 };
  FILE *f = fopen(path, "rb");
  uint8_t *data = (uint8_t *)malloc(ROOM);
  CHECK(f != NULL && data != NULL);
  if (!f || !data) {
    if (f) fclose(f);
    free(data);
    return;
  }
  const size_t size = fread(data, 1, ROOM, f);
  fclose(f);
  int repaired = 1;
  const int width = width_of(data, size, password, &repaired);
  CHECK(width > 0 && !repaired);
  size_t end = size;
  while (end > 9 && npdf_memcmp_bytes(npdf_bytes_view(data, size) + end - 9, "startxref", 9) != 0) --end;
  CHECK(end > 9);
  CHECK(width_of(data, end, password, &repaired) == width && repaired == 2);

  check_edit(data, size, password, width, 0);
  check_edit(data, end, password, width, 1);
  uint8_t *__single _Owned _Nullable out = NULL;
  size_t out_size = 0;
  npdf_shrink_report report = {0};
  const int ok = npdf_shrink_password(data, end, password, NULL, &out, &out_size, &report);
  int again = 0;
  if (out) again = width_of(npdf_bytes_view(out, out_size), out_size, password, &repaired);
  CHECK(ok && again == width && !repaired);
  free(out);
  free(data);
}

int main(void) {
  check_versions();
  check_packs();
  check_partly();
  check_cut();
  check_shrink();
  check_signed();
  check_file("tests/fixtures/forms/fields.pdf", "");
  check_file("tests/fixtures/encryption/form-rc4-40-r2.pdf", "usr");
  check_file("tests/fixtures/encryption/form-aes-256-r6.pdf", "usr");
  if (failures) return 1;
  printf("repair: OK\n");
  return 0;
}
