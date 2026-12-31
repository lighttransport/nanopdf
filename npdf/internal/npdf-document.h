/* SPDX-License-Identifier: Apache-2.0
 * npdf-document.h — Pure C11 PDF document container (parser + xref + resolution)
 *
 * The C11 replacement for the C++ `Pdf` class. Owns the parsed xref state and
 * object caches but BORROWS the input byte buffer from the caller: the buffer
 * must remain valid for the lifetime of the document.
 *
 * Threading: this first cut is single-threaded (no internal locks). The C++
 * core's cache_mutex guards are dropped; concurrent use of one document is not
 * supported yet.
 */
#ifndef NANOPDF_DOCUMENT_H_
#define NANOPDF_DOCUMENT_H_

#include <stddef.h>
#include <stdint.h>

#include "npdf-safec.h"
#include "npdf-object.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct npdf_document npdf_document;

/* Error kinds mirroring the C++ ErrorKind enum (subset). */
typedef enum {
  NPDF_ERROR_NONE = 0,
  NPDF_ERROR_MALFORMED,
  NPDF_ERROR_UNSUPPORTED,
  NPDF_ERROR_ENCRYPTED,
  NPDF_ERROR_INTERNAL,
  NPDF_ERROR_OOM
} npdf_error_kind;

/* Result of decoding a stream. `data` is owned (free() it). */
typedef struct {
  uint8_t *_Nullable _Owned __counted_by(size) data;
  size_t size;
  int success;
  const char *_Nullable _Unchecked error; /* static string, only valid when success == 0 */
} npdf_decoded_stream;

/* Result of resolving an object. `value` is owned. */
typedef struct {
  int success;
  npdf_value value;
  const char *_Nullable _Unchecked error; /* static string, only valid when success == 0 */
} npdf_resolved_object;

typedef struct {
  npdf_document *_Nullable _Owned doc;
} npdf_document_out;

/**
 * Open a PDF document from a memory buffer (borrowed). Returns 1 on success.
 */
int npdf_document_open(const uint8_t *__counted_by(size) data, size_t size, npdf_document_out *out);
/* The same for a file that needs a password: `password` is UTF-8, and may be the
 * user's or the owner's. A wrong one opens the document too, but then
 * npdf_document_is_encrypted() holds and its contents cannot be read. Ask for a
 * password when that is so after npdf_document_open(). */
int npdf_document_open_password(const uint8_t *__counted_by(size) data, size_t size,
                                const char *__null_terminated password,
                                npdf_document_out *out);
/* Open another revision of a file whose encryption state is already `known`: the
 * password is not checked again, which is slow by design. */
typedef struct npdf_security npdf_security;
int npdf_document_open_secured(const uint8_t *__counted_by(size) data, size_t size,
                               const char *__null_terminated password,
                               const npdf_security *_Nullable known, npdf_document_out *out);
/* Leave annotations out of rendering and export (npdf_annotation_kinds, 0 for
 * none). Those that are hidden in the file never show. */
typedef enum {
  NPDF_ANNOTATIONS_MARKUP = 1, /* all but form fields */
  NPDF_ANNOTATIONS_FIELDS = 2,
  NPDF_ANNOTATIONS_ALL = 3
} npdf_annotation_kinds;
void npdf_document_hide_annotations(npdf_document *doc, unsigned kinds);
unsigned npdf_document_hidden_annotations(const npdf_document *doc);

void npdf_document_close(npdf_document *_Owned doc);
/* SHA-256 of the original input, hex encoded (65-byte output). */
void npdf_document_fingerprint(const npdf_document *doc, char *__counted_by(65) out);

int npdf_document_version_major(const npdf_document *doc);
int npdf_document_version_minor(const npdf_document *doc);
/* Whether the contents cannot be read: the file needs another password, or uses
 * an unknown scheme. */
int npdf_document_is_encrypted(const npdf_document *doc);
/* Trailer /Size as an upper bound on object numbers. */
size_t npdf_document_size(const npdf_document *doc);
/* How many bytes the file has. */
size_t npdf_document_file_size(const npdf_document *doc);

/* The objects the file defines, each as number << 32 | generation, in order.
 * `out` must be zeroed; free its keys. Returns 0 if out of memory. */
typedef struct {
  size_t count;
  uint64_t *_Nullable _Owned __counted_by_or_null(count) keys;
} npdf_object_list;
int npdf_document_objects(npdf_document *doc, npdf_object_list *out);
/* Where the file has an object: its offset, or the number of the object stream it is in
 * and its place in that. Returns 0 if the file does not define it. */
int npdf_document_object_place(npdf_document *doc, uint64_t key, uint64_t place[2]);
/* Number of xref entries (offsets + object-stream entries). */
size_t npdf_document_xref_count(const npdf_document *doc);

/* Root /Info catalog object numbers from the trailer (0 if absent). */
uint32_t npdf_document_root_object(const npdf_document *doc);
uint32_t npdf_document_info_object(const npdf_document *doc);
/* Whether the file has an /Encrypt dictionary, decryptable or not. */
/* 1 if the file's index has errors that were made up for, 2 if it is so damaged that
 * it had to be made anew, else 0. */
int npdf_document_is_repaired(const npdf_document *doc);
int npdf_document_has_encryption(const npdf_document *doc);
/* What the author allows, as bits of /P (ISO 32000-1, table 22); everything if
 * the file is not encrypted or was opened with the owner password. This library
 * leaves it to the application to keep to it. */
uint32_t npdf_document_permissions(const npdf_document *doc);
uint32_t npdf_document_encrypt_object(const npdf_document *doc);

/* Borrowed trailer dictionary (NULL if none). Valid for doc lifetime. */
const npdf_value *_Nullable npdf_document_trailer(const npdf_document *doc);

/* Last error state. */
npdf_error_kind npdf_document_last_error_kind(const npdf_document *doc);
char *_Nullable _Owned __null_terminated npdf_document_last_error(const npdf_document *doc);

/* --- page tree --- */

/* Number of /Type /Page leaves in the catalog page tree. */
uint32_t npdf_document_page_count(npdf_document *doc);
/* Load the page tree root (/Pages dictionary) into `out` (owned). */
int npdf_document_get_pages(npdf_document *doc, npdf_value *out_pages);
/* Load the page dict for `index` into `out` (owned). Returns 1 on success. */
int npdf_document_get_page(npdf_document *doc, uint32_t index,
                           npdf_value *out_page);

/* Resolve /Info dictionary (owned). Returns 1 if present. */
int npdf_document_get_info(npdf_document *doc, npdf_value *out_info);


/* --- document outline (bookmarks) --- */

typedef enum {
  NPDF_OUTLINE_NONE = 0, /* no action, or one of another kind */
  NPDF_OUTLINE_GOTO,     /* dest_page, if it is known */
  NPDF_OUTLINE_URI,      /* target is the address */
  NPDF_OUTLINE_GOTO_R,   /* target is another file */
  NPDF_OUTLINE_LAUNCH    /* target is a file */
} npdf_outline_action;

/* One outline item (flattened, depth-first document order). `title` is owned
 * (raw string bytes, see npdf_pdf_string()). `dest_page` is the 0-based page index or
 * 0xFFFFFFFF. */
typedef struct {
  char *_Nullable _Owned __null_terminated title;
  size_t title_len;
  uint32_t depth;
  uint32_t dest_page;
  npdf_outline_action action;
  char *_Nullable _Owned __null_terminated target; /* UTF-8, or NULL */
  float color[3];
  uint8_t bold, italic, closed; /* closed: the items below are not shown at first */
} npdf_outline_item;

void npdf_outline_item_destroy(npdf_outline_item *_Empties item);

/* 0-based page index for a page object number, or 0xFFFFFFFF if unknown. */
uint32_t npdf_document_page_index_of_object(npdf_document *doc,
                                            uint32_t object_number);

/* The reverse; 0 if there is no such page, or it has no number. */
uint32_t npdf_document_object_of_page(npdf_document *doc, uint32_t index);

/* --- named destinations --- */

/* One named destination: `name` is owned, `page_index` is 0-based or
 * 0xFFFFFFFF. */
typedef struct {
  char *_Nullable _Owned __null_terminated name;
  uint32_t page_index;
} npdf_named_destination;

void npdf_named_destination_destroy(npdf_named_destination *_Empties d);

uint32_t npdf_document_named_destination_count(npdf_document *doc);
int npdf_document_get_named_destination(npdf_document *doc, uint32_t index,
                                        npdf_named_destination *out);

/* --- page labels --- */

typedef enum {
  NPDF_PAGE_LABEL_NONE = 0,
  NPDF_PAGE_LABEL_DECIMAL,
  NPDF_PAGE_LABEL_UPPERCASE_ROMAN,
  NPDF_PAGE_LABEL_LOWERCASE_ROMAN,
  NPDF_PAGE_LABEL_UPPERCASE_LETTERS,
  NPDF_PAGE_LABEL_LOWERCASE_LETTERS
} npdf_page_label_style;

typedef struct {
  npdf_page_label_style style;
  char *_Nullable _Owned __null_terminated prefix; /* NUL-terminated */
  uint32_t start_value;
  uint32_t page_index; /* first page this label applies to */
} npdf_page_label;

void npdf_page_label_destroy(npdf_page_label *_Empties label);

uint32_t npdf_document_page_label_count(npdf_document *doc);
int npdf_document_get_page_label(npdf_document *doc, uint32_t index,
                                 npdf_page_label *out);

/* --- page annotations --- */

typedef enum {
  NPDF_ANNOTATION_TEXT = 0,
  NPDF_ANNOTATION_LINK,
  NPDF_ANNOTATION_FREE_TEXT,
  NPDF_ANNOTATION_LINE,
  NPDF_ANNOTATION_SQUARE,
  NPDF_ANNOTATION_CIRCLE,
  NPDF_ANNOTATION_POLYGON,
  NPDF_ANNOTATION_POLY_LINE,
  NPDF_ANNOTATION_HIGHLIGHT,
  NPDF_ANNOTATION_UNDERLINE,
  NPDF_ANNOTATION_SQUIGGLY,
  NPDF_ANNOTATION_STRIKE_OUT,
  NPDF_ANNOTATION_STAMP,
  NPDF_ANNOTATION_CARET,
  NPDF_ANNOTATION_INK,
  NPDF_ANNOTATION_POPUP,
  NPDF_ANNOTATION_FILE_ATTACHMENT,
  NPDF_ANNOTATION_SOUND,
  NPDF_ANNOTATION_MOVIE,
  NPDF_ANNOTATION_WIDGET,
  NPDF_ANNOTATION_SCREEN,
  NPDF_ANNOTATION_PRINTER_MARK,
  NPDF_ANNOTATION_TRAP_NET,
  NPDF_ANNOTATION_WATERMARK,
  NPDF_ANNOTATION_3D,
  NPDF_ANNOTATION_REDACT,
  NPDF_ANNOTATION_UNKNOWN
} npdf_annotation_type;

typedef enum {
  NPDF_ANNOTATION_ACTION_NONE = 0,
  NPDF_ANNOTATION_ACTION_GOTO,
  NPDF_ANNOTATION_ACTION_GOTO_REMOTE,
  NPDF_ANNOTATION_ACTION_LAUNCH,
  NPDF_ANNOTATION_ACTION_URI,
  NPDF_ANNOTATION_ACTION_NAMED,
  NPDF_ANNOTATION_ACTION_JAVASCRIPT
} npdf_annotation_action_type;

typedef struct {
  npdf_annotation_type type;
  double rect[4]; /* left, bottom, right, top */
  char *_Nullable _Owned __null_terminated contents; /* owned, NUL-terminated */
  uint32_t flags;
  npdf_annotation_action_type action_type;
  char *_Nullable _Owned __null_terminated uri; /* owned, NUL-terminated */
} npdf_annotation;

void npdf_annotation_destroy(npdf_annotation *_Empties a);

/* Number of /Annots entries on the page (0 when none). */
uint32_t npdf_page_annotation_count(npdf_document *doc,
                                    const npdf_value *page_dict);
/* Copy the annotation at `index` into `out` (caller destroys it). */
int npdf_page_get_annotation(npdf_document *doc, const npdf_value *page_dict,
                             uint32_t index, npdf_annotation *out);

/* Build the outline list (cached on the document). Returns the item count. */
uint32_t npdf_document_outline_count(npdf_document *doc);
/* Copy the outline item at `index` into `out` (caller destroys it). */
int npdf_document_get_outline(npdf_document *doc, uint32_t index,
                              npdf_outline_item *out);

/* Resolve object obj_num/gen (may come from the offset table or an object
 * stream). On success the caller owns result->value. Direct stream payloads
 * may borrow the document input buffer and therefore remain valid only until
 * npdf_document_close(); copying the value materializes owned stream bytes. */
int npdf_document_load_object(npdf_document *doc,
                              uint32_t obj_num, uint16_t gen,
                              npdf_resolved_object *out);
void npdf_resolved_object_destroy(npdf_resolved_object *_Empties result);

/* Decode a STREAM value through its filter chain. Returns owned bytes. */
int npdf_document_decode_stream(npdf_document *doc,
                                const npdf_value *stream_obj,
                                uint32_t obj_num,
                                uint16_t gen,
                                npdf_decoded_stream *out);
/* Whether nothing is in a stream once it is decoded: encryption and compression make even
 * an empty one take up some bytes. */
int npdf_document_stream_is_empty(npdf_document *doc, const npdf_value *stream_obj,
                                  uint32_t obj_num, uint16_t gen);
/* Decode a page's /Contents. An array of streams is one program that may be
 * split between any two tokens (ISO 32000-1 7.8.2), so the parts are joined,
 * with a line break between them. `failed`, if given, counts unreadable
 * parts. Returns 0 when there is nothing to run. */
int npdf_page_decode_contents(npdf_document *doc, const npdf_value *page_dict,
                              npdf_decoded_stream *out,
                              uint32_t *_Nullable failed);
/* As above, but permit DCTDecode to use 1/2, 1/4, or 1/8 native JPEG
 * reduction. Decoded JPEG dimensions/channels are returned when present. */
int npdf_document_decode_stream_reduced_dct(
    npdf_document *doc, const npdf_value *stream_obj, uint32_t obj_num,
    uint16_t gen, int reduction, int *decoded_width, int *decoded_height,
    int *decoded_channels, npdf_decoded_stream *out);
void npdf_decoded_stream_destroy(npdf_decoded_stream *_Empties stream);

/* The profile in `stream` for colors with `components`, or NULL if it is of no
 * use or changes nothing. It belongs to the document. */
const struct npdf_color_profile *_Nullable _Unchecked npdf_document_color_profile(
    npdf_document *doc, const npdf_value *stream, int components);

#ifdef __cplusplus
}
#endif

#endif /* NANOPDF_DOCUMENT_H_ */
