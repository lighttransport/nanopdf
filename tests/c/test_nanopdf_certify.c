/* SPDX-License-Identifier: Apache-2.0
 * Certifying signatures and what may be changed afterwards (npdf-changes.h), and signing
 * with the kinds of certificate files there are. Fixtures: tests/fixtures/forms/form.pdf and
 * signer*.p12, throwaway keys with the password "test" (made with openssl pkcs12):
 * p256 and p384 have elliptic-curve keys, rc2 and des3 are encrypted as old programs do.
 * With an argument, saves the PDFs there.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf.h"
#include "npdf-sign-pkcs12.h"
#include "npdf-sign-verify.h"

static _Atomic int failures = 0;
#define CHECK(x)                                      \
  do {                                                \
    if (!(x)) {                                       \
      fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
      ++failures;                                     \
    }                                                 \
  } while (0)

typedef struct {
  uint8_t *_Nullable _Unchecked data;
  size_t size;
} blob;

__unsafe static void read_file(const char *path, blob *b) {
  FILE *in = fopen(path, "rb");
  if (!in) return;
  fseek(in, 0, SEEK_END);
  const long n = ftell(in);
  rewind(in);
  b->data = n > 0 ? (uint8_t *)malloc((size_t)n) : NULL;
  if (b->data && fread(NPDF_VIEW(uint8_t *, b->data, n), 1, (size_t)n, in) == (size_t)n) b->size = (size_t)n;
  fclose(in);
}

__unsafe static const uint8_t *__bidi_indexable view(const blob *b) {
  return NPDF_VIEW(const uint8_t *, b->data, b->size);
}

__unsafe static void drop(blob *b) {
  free(b->data);
  b->data = NULL;
  b->size = 0;
}

static _Thread_local char save_to[768] = "";

static void save(const char *__null_terminated _Noescape name, const blob *b) {
  if (!save_to[0] || !b->data) return;
  char path[1024];
  snprintf(path, sizeof(path), "%s/%s.pdf", save_to, name);
  FILE *f = fopen(path, "wb");
  if (!f) return;
  fwrite(view(b), 1, b->size, f);
  fclose(f);
}

/* Sign in the field `field`. */
__unsafe static npdf_sign_status sign(const blob *pdf, const char *signer, const char *field,
                                      npdf_certification certify, blob *out) {
  char path[256];
  snprintf(path, sizeof(path), "tests/fixtures/forms/%s.p12", signer);
  blob p12 = {0};
  read_file(path, &p12);
  npdf_writer *w = npdf_writer_create();
  npdf_signature_options o = {0};
  o.field_name = field;
  o.certify = certify;
  o.signing_time = "D:20261224120000Z";
  npdf_sign_status status = NPDF_SIGN_BAD_OPTIONS;
  if (w && npdf_writer_load_existing(w, view(pdf), pdf->size))
    status = npdf_writer_sign_pkcs12(w, &o, view(&p12), p12.size, "test", &out->data, &out->size);
  npdf_writer_destroy(w);
  drop(&p12);
  return status;
}

typedef enum { FILL, COMMENT, SIGN, STAMP, MEDIA_BOX, CATALOG, INFO, REWRITE } change;

/* `pdf` with a change appended to it. */
__unsafe static void edit(const blob *pdf, change what, blob *out) {
  npdf_writer *w = npdf_writer_create();
  npdf_document_out in = {0};
  CHECK(w && npdf_writer_load_existing(w, view(pdf), pdf->size));
  CHECK(npdf_document_open(view(pdf), pdf->size, &in));
  if (what == FILL) {
    CHECK(npdf_writer_set_field_value(w, "name", "New"));
  } else if (what == COMMENT) {
    npdf_mark m = {0};
    m.kind = NPDF_MARK_SQUARE;
    m.rect[0] = m.rect[1] = 20;
    m.rect[2] = m.rect[3] = 60;
    CHECK(npdf_writer_add_marks(w, &m, 1, NULL));
  } else if (what == STAMP) {
    size_t range[4];
    CHECK(npdf_writer_prepare_timestamp(w, 0, &out->data, &out->size, range));
  } else {
    npdf_value page, box, n;
    npdf_value_init(&page);
    npdf_value_init(&box);
    npdf_value_init(&n);
    npdf_resolved_object root = {0};
    const uint32_t root_number = npdf_document_root_object(in.doc);
    npdf_document_load_object(in.doc, root_number, 0, &root);
    if (what == MEDIA_BOX || what == REWRITE) {
      const uint32_t number = npdf_document_object_of_page(in.doc, 0);
      npdf_resolved_object p = {0};
      npdf_document_load_object(in.doc, number, 0, &p);
      if (what == MEDIA_BOX) {
        npdf_value_set_array(&box);
        for (int i = 0; i < 4; ++i) {
          npdf_value_set_integer(&n, i < 2 ? 0 : 500);
          npdf_value_array_push(&box, &n);
        }
        npdf_value_dict_set(&p.value, "MediaBox", &box);
      }
      CHECK(npdf_writer_replace_value(w, number, &p.value));
      npdf_resolved_object_destroy(&p);
    } else if (what == CATALOG) {
      npdf_value_set_name(&n, "FullScreen");
      npdf_value_dict_set(&root.value, "PageMode", &n);
      CHECK(npdf_writer_replace_value(w, root_number, &root.value));
    } else {
      npdf_value_set_name(&n, "1.7");
      npdf_value_dict_set(&root.value, "Version", &n);
      CHECK(npdf_writer_replace_value(w, root_number, &root.value));
    }
    npdf_resolved_object_destroy(&root);
    npdf_value_destroy(&n);
    npdf_value_destroy(&box);
    npdf_value_destroy(&page);
  }
  if (!out->data) CHECK(npdf_writer_write_incremental(w, &out->data, &out->size));
  if (in.doc) npdf_document_close(in.doc);
  npdf_writer_destroy(w);
}

/* What was changed after the signature with `range`. */
static npdf_signature_changes changes(const blob *pdf, const size_t range[4]) {
  npdf_signature_changes r = {0};
  CHECK(npdf_signature_check_changes(view(pdf), pdf->size, NULL, range, &r));
  CHECK(r.checked);
  return r;
}

static void test_levels(void) {
  static const struct {
    change what;
    unsigned kinds;
    int from; /* the first level that allows it, 4 for none */
  } cases[] = {
      {FILL, NPDF_CHANGED_FIELDS, 2},
      {COMMENT, NPDF_CHANGED_COMMENTS, 3},
      {STAMP, NPDF_CHANGED_VALIDATION, 1},
      {MEDIA_BOX, NPDF_CHANGED_CONTENT, 4},
      {CATALOG, NPDF_CHANGED_CONTENT, 4},
      {INFO, NPDF_CHANGED_METADATA, 1},
      {REWRITE, 0, 1},
  };
  blob form = {0};
  read_file("tests/fixtures/forms/form.pdf", &form);
  CHECK(form.data);
  for (int level = 0; form.data && level <= 3; ++level) {
    blob one = {0}, two = {0};
    CHECK(sign(&form, "signer-p256", "First", (npdf_certification)level, &one) == NPDF_SIGN_OK);
    char name[64];
    snprintf(name, sizeof(name), "certified-%d", level);
    save(name, &one);
    size_t range[4] = {0};
    CHECK(npdf_signature_last_range(view(&one), one.size, range));
    npdf_signature_check *check = malloc(sizeof(*check));
    CHECK(check && npdf_signature_verify(view(&one), one.size, range, check) ==
                       NPDF_SIGNATURE_VALID);
    free(check);
    npdf_signature_changes r = changes(&one, range);
    CHECK(r.changes == 0 && r.allowed && (int)r.certification == level &&
          r.certifies == (level != 0));

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
      blob later = {0};
      edit(&one, cases[i].what, &later);
      r = changes(&later, range);
      if (r.changes != cases[i].kinds || (level && r.allowed != (level >= cases[i].from)) ||
          (!level && !r.allowed)) {
        fprintf(stderr, "level %d, case %d: changes %x of object %u, allowed %d\n", level, (int)i,
                r.changes, r.object, r.allowed);
        ++failures;
      }
      snprintf(name, sizeof(name), "certified-%d-case-%d", level, (int)i);
      save(name, &later);
      drop(&later);
    }

    /* A second signature. */
    const npdf_sign_status status = sign(&one, "signer", "Second", NPDF_CERTIFY_NOT, &two);
    CHECK(status == (level == 1 ? NPDF_SIGN_BAD_OPTIONS : NPDF_SIGN_OK));
    if (two.data) {
      r = changes(&two, range);
      CHECK(r.changes == NPDF_CHANGED_SIGNATURES && r.allowed);
      /* It is bound by the first. */
      size_t second[4] = {0};
      CHECK(npdf_signature_last_range(view(&two), two.size, second));
      blob later = {0};
      edit(&two, COMMENT, &later);
      r = changes(&later, second);
      CHECK((int)r.certification == level && !r.certifies && r.allowed == (level != 2));
      drop(&later);
    }
    drop(&two);
    CHECK(sign(&one, "signer", "Second", NPDF_CERTIFY_FORMS, &two) == NPDF_SIGN_BAD_OPTIONS);
    drop(&two);
    drop(&one);
  }
  drop(&form);
}

/* Deep nested values must survive the iterative structural comparison. */
__unsafe static void test_deep_compare(void) {
  blob form = {0}, base = {0}, signed_ = {0};
  read_file("tests/fixtures/forms/form.pdf", &form);
  CHECK(form.data);
  if (!form.data) return;
  npdf_writer *w = npdf_writer_create();
  npdf_document_out in = {0};
  CHECK(w && npdf_writer_load_existing(w, view(&form), form.size));
  CHECK(npdf_document_open(view(&form), form.size, &in));
  npdf_resolved_object root = {0};
  const uint32_t root_number = npdf_document_root_object(in.doc);
  npdf_document_load_object(in.doc, root_number, 0, &root);
  npdf_value deep;
  npdf_value_init(&deep);
  npdf_value_set_integer(&deep, 1);
  int built = 1;
  for (int i = 0; i < 60 && built; ++i) {
    npdf_value outer;
    npdf_value_init(&outer);
    npdf_value_set_array(&outer);
    int pushed = npdf_value_array_push(&outer, &deep);
    npdf_value_destroy(&deep);
    if (!pushed) {
      npdf_value_destroy(&outer);
      built = 0;
      break;
    }
    npdf_value_move(&deep, &outer);
    npdf_value_destroy(&outer);
  }
  CHECK(built);
  if (built) {
    int ok = npdf_value_dict_set(&root.value, "Deep", &deep);
    npdf_value_destroy(&deep);
    CHECK(ok && npdf_writer_replace_value(w, root_number, &root.value));
  } else {
    npdf_value_destroy(&deep);
  }
  npdf_resolved_object_destroy(&root);
  CHECK(npdf_writer_write_incremental(w, &base.data, &base.size));
  npdf_document_close(in.doc);
  npdf_writer_destroy(w);
  CHECK(sign(&base, "signer", "First", NPDF_CERTIFY_NOT, &signed_) == NPDF_SIGN_OK);
  size_t range[4] = {0};
  CHECK(signed_.data && npdf_signature_last_range(view(&signed_), signed_.size, range));
  if (signed_.data && built) {
    const npdf_signature_changes r = changes(&signed_, range);
    CHECK(r.changes == 0 && r.allowed);
  }
  drop(&signed_);
  drop(&base);
  drop(&form);
}

/* A signature that locks a field; only its /ByteRange is real. */
__unsafe static void test_locked(const char *action, const char *fields, int locked) {
  blob form = {0}, signed_ = {0};
  read_file("tests/fixtures/forms/form.pdf", &form);
  npdf_writer *w = npdf_writer_create();
  npdf_document_out in = {0};
  CHECK(w && npdf_writer_load_existing(w, view(&form), form.size));
  CHECK(npdf_document_open(view(&form), form.size, &in));
  char text[1024];
  static const char mark[] = "/ByteRange [0 0000000001 0000000002 0000000000]";
  int n = snprintf(text, sizeof(text),
                   "<</Type /Sig %s /Reference [<</TransformMethod /FieldMDP /TransformParams "
                   "<</Action /%s /Fields [%s]>>>>]>>",
                   mark, action, fields);
  const uint32_t signature = npdf_writer_add_object(w, (const uint8_t *)text, (size_t)n);
  n = snprintf(text, sizeof(text), "<</FT /Sig /T (Lock) /V %u 0 R>>", signature);
  const uint32_t field = npdf_writer_add_object(w, (const uint8_t *)text, (size_t)n);
  npdf_value root, form_value, list, ref;
  npdf_value_init(&root);
  npdf_value_init(&form_value);
  npdf_value_init(&list);
  npdf_value_init(&ref);
  npdf_resolved_object at = {0};
  const uint32_t root_number = npdf_document_root_object(in.doc);
  npdf_document_load_object(in.doc, root_number, 0, &at);
  CHECK(npdf_resolve_copy(in.doc, npdf_value_dict_get_const(&at.value, "AcroForm"), &form_value));
  CHECK(npdf_resolve_copy(in.doc, npdf_value_dict_get_const(&form_value, "Fields"), &list));
  npdf_value_set_reference(&ref, field, 0);
  npdf_value_array_push(&list, &ref);
  npdf_value_dict_set(&form_value, "Fields", &list);
  npdf_value_dict_set(&at.value, "AcroForm", &form_value);
  CHECK(npdf_writer_replace_value(w, root_number, &at.value));
  npdf_resolved_object_destroy(&at);
  npdf_value_destroy(&ref);
  npdf_value_destroy(&list);
  npdf_value_destroy(&form_value);
  npdf_value_destroy(&root);
  CHECK(npdf_writer_write_incremental(w, &signed_.data, &signed_.size));
  npdf_document_close(in.doc);
  npdf_writer_destroy(w);
  size_t range[4] = {0, 1, 2, signed_.size - 2};
  uint8_t *__bidi_indexable bytes = NPDF_VIEW(uint8_t *, signed_.data, signed_.size);
  for (size_t i = 0; i + sizeof(mark) <= signed_.size; ++i)
    if (memcmp(bytes + i, mark, sizeof(mark) - 1) == 0) {
      snprintf(text, sizeof(text), "%010zu]", range[3]);
      memcpy(bytes + i + sizeof(mark) - 12, text, 11);
    }
  blob later = {0};
  edit(&signed_, FILL, &later);
  const npdf_signature_changes r = changes(&later, range);
  if (r.changes != (unsigned)(locked ? NPDF_CHANGED_LOCKED : NPDF_CHANGED_FIELDS) ||
      r.allowed == locked) {
    fprintf(stderr, "%s %s: changes %x, allowed %d\n", action, fields, r.changes, r.allowed);
    ++failures;
  }
  drop(&later);
  drop(&signed_);
  drop(&form);
}

static void test_certificate_files(void) {
  static const char *const signers[] = {"signer", "signer-p256", "signer-p384", "signer-rc2",
                                        "signer-des3"};
  static const char *const keys[] = {"RSA", "ECDSA", "ECDSA", "RSA", "ECDSA"};
  blob form = {0};
  read_file("tests/fixtures/forms/form.pdf", &form);
  npdf_signature_check *check = malloc(sizeof(*check));
  for (size_t i = 0; check && i < 5; ++i) {
    blob out = {0};
    size_t range[4] = {0};
    CHECK(sign(&form, signers[i], "Signature", NPDF_CERTIFY_NOT, &out) == NPDF_SIGN_OK);
    if (!out.data) continue;
    CHECK(npdf_signature_last_range(view(&out), out.size, range));
    CHECK(npdf_signature_verify(view(&out), out.size, range, check) == NPDF_SIGNATURE_VALID);
    CHECK(strcmp(check->key, keys[i]) == 0);
    CHECK(strcmp(check->digest, i == 2 ? "SHA-384" : "SHA-256") == 0);
    save(signers[i], &out);
    drop(&out);
  }
  free(check);
  drop(&form);
}

/* The versions in a file, and what each of them adds. */
static int open(const blob *b, size_t size, npdf_document_out *out) {
  return npdf_document_open(view(b), size, out) && out->doc &&
         !npdf_document_is_repaired(out->doc);
}

__unsafe static void test_revisions(void) {
  blob first = {0}, inside = {0}, second = {0}, third = {0};
  read_file("tests/fixtures/forms/form.pdf", &first);
  npdf_revision all[4] = {0};
  CHECK(npdf_revisions(view(&first), first.size, all, 4) == 1);
  CHECK(all[0].start == 0 && all[0].end == first.size);
  CHECK(npdf_revisions(view(&first), first.size - 20, all, 4) == 0);
  edit(&first, COMMENT, &second);
  /* A file in the file has an end of its own, but is not a version. */
  npdf_writer *w = npdf_writer_create();
  CHECK(w && npdf_writer_load_existing(w, view(&second), second.size));
  npdf_buffer body = {0};
  npdf_buffer_printf(&body, "<</Length %zu>>\nstream\n", first.size);
  npdf_buffer_append(&body, view(&first), first.size);
  npdf_buffer_puts(&body, "\nendstream");
  const uint32_t number = npdf_writer_add_object(w, npdf_bytes_view(body.data, body.size), body.size);
  CHECK(number && npdf_writer_write_incremental(w, &inside.data, &inside.size));
  free(body.data);
  npdf_writer_destroy(w);
  edit(&inside, FILL, &third);
  CHECK(npdf_revisions(view(&third), third.size, all, 4) == 4);
  CHECK(all[0].end == first.size && all[1].end == second.size && all[2].end == inside.size);
  CHECK(all[3].start == inside.size && all[3].end == third.size && all[3].xref > inside.size);
  CHECK(npdf_revisions(view(&third), third.size, NULL, 0) == 4);
  npdf_document_out d[4] = {0};
  for (int i = 0; i < 4; ++i) CHECK(open(&third, all[i].end, &d[i]));
  for (int i = 0; i < 4; ++i) {
    npdf_revision_objects o = {0};
    CHECK(npdf_document_new_objects(i ? d[i - 1].doc : NULL, d[i].doc, &o));
    const struct npdf_revision_object *__bidi_indexable x =
        NPDF_VIEW(const struct npdf_revision_object *, o.objects, o.count);
    size_t replaced = 0, added = 0;
    for (size_t k = 0; k < o.count; ++k) {
      replaced += x[k].replaced != 0;
      added += !x[k].replaced;
    }
    if (i == 0) CHECK(!replaced && added > 4);
    if (i == 1) CHECK(replaced == 1 && added >= 2); /* the page; the mark and its picture */
    if (i == 2) CHECK(!replaced && added == 1 && x[0].number == number);
    if (i == 3) CHECK(replaced >= 1);
    free(o.objects);
  }
  /* Delete the previously added stream. The old body remains in the
   * input bytes, but the fallback scanner must not resurrect it. */
  npdf_buffer update = {0};
  npdf_buffer_append(&update, view(&third), third.size);
  npdf_buffer_printf(&update, "xref\n%u 1\n0000000000 00001 f \n"
      "trailer\n<< /Size %zu /Root %u 0 R /Prev %zu >>\nstartxref\n%zu\n%%%%EOF\n",
      number, npdf_document_size(d[3].doc), npdf_document_root_object(d[3].doc),
      all[3].xref, third.size);
  npdf_document_out latest = {0};
  CHECK(npdf_document_open(npdf_bytes_view(update.data, update.size), update.size, &latest));
  if (latest.doc) {
    npdf_object_list deleted = {0};
    CHECK(npdf_document_deleted_objects(d[3].doc, latest.doc, &deleted));
    CHECK(deleted.count == 1 && deleted.keys && deleted.keys[0] == ((uint64_t)number << 32));
    free(deleted.keys);
    npdf_resolved_object gone = {0};
    CHECK(!npdf_document_load_object(latest.doc, number, 0, &gone));
    npdf_resolved_object_destroy(&gone);
    npdf_document_close(latest.doc);
  }
  npdf_buffer_destroy(&update);
  for (int i = 0; i < 4; ++i)
    if (d[i].doc) npdf_document_close(d[i].doc);
  save("revisions", &third);
  drop(&first);
  drop(&inside);
  drop(&second);
  drop(&third);
}

int main(int argc, char **argv) {
  if (argc > 1) snprintf(save_to, sizeof(save_to), "%s", argv[1]);
  test_revisions();
  test_certificate_files();
  test_levels();
  test_deep_compare();
  test_locked("All", "", 1);
  test_locked("Include", "(name)", 1);
  test_locked("Include", "(nam) (addr)", 0);
  test_locked("Exclude", "(name)", 0);
  test_locked("Exclude", "(addr)", 1);
  printf("certify: %s\n", failures ? "FAILED" : "OK");
  return failures ? 1 : 0;
}
