/* SPDX-License-Identifier: Apache-2.0
 * npdf-changes.h — what was changed in a PDF after it was signed, and whether the
 * signature allows it (DocMDP and FieldMDP, ISO 32000-1 12.8.2)
 *
 * A signature covers the file as it was; later changes are appended and leave it
 * valid. This compares the two states by their contents, so that whoever reads the
 * document can be told what was not signed. The signature itself is checked by
 * npdf_signature_verify (npdf-sign-verify.h).
 */
#ifndef NPDF_CHANGES_H_
#define NPDF_CHANGES_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What a certification allows afterwards, as in /P. A document can be certified once,
 * by its first signature. */
typedef enum {
  NPDF_CERTIFY_NOT = 0,       /* an ordinary signature */
  NPDF_CERTIFY_NO_CHANGES,    /* only data for checking signatures, and timestamps */
  NPDF_CERTIFY_FORMS,         /* filling in the form and signing as well */
  NPDF_CERTIFY_COMMENTS,      /* and comments */
} npdf_certification;

/* Kinds of changes. */
enum {
  NPDF_CHANGED_VALIDATION = 1, /* data for checking signatures, timestamps */
  NPDF_CHANGED_METADATA = 2,   /* title, author, dates and the like */
  NPDF_CHANGED_FIELDS = 4,     /* values of the form */
  NPDF_CHANGED_SIGNATURES = 8,
  NPDF_CHANGED_COMMENTS = 16,
  NPDF_CHANGED_LOCKED = 32,    /* a form field that this signature locks */
  NPDF_CHANGED_CONTENT = 64,   /* anything else: pages, the form itself, scripts, ... */
};

typedef struct {
  int checked;      /* 0: the signed state cannot be read, or the file is damaged */
  unsigned changes; /* NPDF_CHANGED_..., 0 if nothing was changed */
  npdf_certification certification; /* what the signed document was certified with, by this
                                     * signature or before it */
  int certifies;    /* this signature certifies the document */
  int allowed;      /* the certification and locked fields allow the changes. Without a
                     * certification nothing but locked fields is forbidden, not even
                     * NPDF_CHANGED_CONTENT: see `changes`. */
  uint32_t object;  /* an object of the worst change, 0 if it has no number */
} npdf_signature_changes;

/* What the document was certified with. */
npdf_certification npdf_document_certification(npdf_document *doc);

/* Compare the state that the signature with `byte_range` covers to the whole file. `pdf` is
 * the file as it is stored; `password` opens it if it is encrypted. Returns
 * result->checked. */
int npdf_signature_check_changes(const uint8_t *__counted_by(size) pdf, size_t size,
                                 const char *_Nullable __null_terminated _Noescape password,
                                 const size_t byte_range[4], npdf_signature_changes *result);

/* --- earlier versions --- */

/* What was appended to a file at one time. The first `end` bytes are the file as it was
 * then, and can be opened. */
typedef struct {
  size_t start, end;
  size_t xref; /* offset of its index */
} npdf_revision;

/* The versions a file has in it, oldest first. Returns how many there are, of which up to
 * `capacity` are stored; 0 if the file has no sound index. PDF files embedded in the file and
 * the two parts of a file for viewing while it loads are not taken for versions. */
size_t npdf_revisions(const uint8_t *__counted_by(size) pdf, size_t size,
                      npdf_revision *_Nullable __counted_by(capacity) out, size_t capacity);

typedef struct {
  size_t count;
  /* Object numbers in order. An object that was replaced is there with `replaced`. */
  struct npdf_revision_object {
    uint32_t number;
    int replaced;
  } *_Nullable _Owned __counted_by_or_null(count) objects;
} npdf_revision_objects;

/* The objects that `after`, a later version of the file `before`, adds or replaces. All
 * objects if `before` is NULL. `out` must be zeroed; free its objects. Returns 0 when out of
 * memory. */
int npdf_document_new_objects(npdf_document *_Nullable before, npdf_document *after,
                              npdf_revision_objects *out);

/* Keys present in before and no longer defined in after, in numeric order.
 * Includes the previous generation in the low 32 bits. Zero-initialize out
 * and free out->keys when finished. */
int npdf_document_deleted_objects(npdf_document *before, npdf_document *after,
                                  npdf_object_list *out);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_CHANGES_H_ */
