/* SPDX-License-Identifier: Apache-2.0
 * npdf-shrink.h — rewrite a PDF so that it takes less space
 */
#ifndef NPDF_SHRINK_H_
#define NPDF_SHRINK_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-document.h"
#include "npdf-security.h"
#include "npdf-safec.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  int classic; /* no object streams, for readers older than PDF 1.5 */
  /* If not 0, images that pages show at a higher resolution are reduced to
   * this one, and ones that were stored without loss may become JPEGs. This
   * does lose detail; 150 suits screens, 300 print. */
  int image_dpi;
  int jpeg_quality; /* 1 to 100, 0 for 80 */
  int keep_streams; /* only leave out what is not in use, which is fast: no stream is
                     * packed and nothing is merged; the options above don't apply */
  int keep_fonts;   /* leave characters in embedded fonts that no page uses */
  int remove_encryption; /* the output opens without a password */
  int allow_signed; /* take signed files too: the signatures stay in the output, but are
                     * only good for the input */
  int always_rewrite; /* never give the input back, which may have earlier revisions, for want
                       * of a gain */
  /* Encrypt the output as this file is, which must be open: the same passwords open
   * both, with the same permissions. Has no effect if that is not encrypted. */
  npdf_document *_Nullable _Unchecked encrypt_like;
  /* Or give it these passwords, in place of any it has. */
  const npdf_new_passwords *_Nullable _Unchecked new_passwords;
} npdf_shrink_options;

typedef struct {
  size_t objects_in, objects_out; /* without object and xref streams */
  size_t merged;                  /* objects that were copies of others */
  size_t streams_packed;          /* streams that got smaller */
  size_t images_reduced;          /* with image_dpi */
  size_t fonts_reduced;
  int unchanged;                  /* no gain: the output is the input */
  const char *_Nullable _Unchecked __null_terminated error; /* static */
} npdf_shrink_report;

/* Rewrite a PDF without earlier revisions, unused objects and duplicates, with
 * all data compressed as well as Flate can. Unless image_dpi is set, nothing
 * visible changes: images in JPEG and similar formats and the document's metadata
 * stay as they are. TrueType fonts, and CFF ones in composite fonts, lose the
 * characters that nothing in the file shows, so text typed into the file later
 * may lack some; fonts for filling in forms stay whole.
 *
 * A damaged file becomes a sound one, even if that is larger. What cannot be read of a
 * file whose index had to be made anew is left out.
 *
 * An encrypted file stays encrypted, with the same passwords and permissions, unless
 * remove_encryption, encrypt_like or new_passwords is set.
 *
 * Refuses, with a reason in `report`, files that need a password, signed files (a
 * signature would break; see allow_signed) and files with an object that cannot be read. `options` and
 * `report` may be NULL. Returns 1 on success; the caller frees *out. */
int npdf_shrink(const uint8_t *__counted_by(size) data, size_t size,
                const npdf_shrink_options *_Nullable options,
                uint8_t *_Owned _Nullable *out, size_t *out_size,
                npdf_shrink_report *_Nullable report);

/* The same for a file that needs a password (UTF-8): the user's or the owner's.
 * Whether npdf_document_permissions() allows changes is for the caller to check. */
int npdf_shrink_password(const uint8_t *__counted_by(size) data, size_t size,
                         const char *__null_terminated password,
                         const npdf_shrink_options *_Nullable options,
                         uint8_t *_Owned _Nullable *out, size_t *out_size,
                         npdf_shrink_report *_Nullable report);

#ifdef __cplusplus
}
#endif

#endif /* NPDF_SHRINK_H_ */
