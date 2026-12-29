/* SPDX-License-Identifier: Apache-2.0
 * npdf-sign.c — signature placeholder + CMS embedding (see npdf-sign.h).
 */
#include "npdf-sign.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-annot-write.h"
#include "npdf-document.h"
#include "npdf-forms.h"
#include "npdf-object.h"
#include "npdf-render.h"
#include "npdf-text-util.h"

/* Fixed-width /ByteRange placeholder: patched in place after writing. */
static const char kByteRangeMark[] = "/ByteRange [0 0000000000 0000000000 0000000000]";

static int sign_set_name(npdf_value *dict, const char *__null_terminated key,
                         const char *__null_terminated _Noescape name) {
  npdf_value n;
  npdf_value_init(&n);
  if (!npdf_value_set_name(&n, name)) {
    npdf_value_destroy(&n);
    return 0;
  }
  int ok = npdf_value_dict_set(dict, key, &n);
  npdf_value_destroy(&n);
  return ok;
}

static int sign_set_ref(npdf_value *dict, const char *__null_terminated key, uint32_t num,
                        uint16_t gen) {
  npdf_value r;
  npdf_value_init(&r);
  npdf_value_set_reference(&r, num, gen);
  int ok = npdf_value_dict_set(dict, key, &r);
  npdf_value_destroy(&r);
  return ok;
}

static int sign_set_int(npdf_value *dict, const char *__null_terminated key, int64_t v) {
  npdf_value n;
  npdf_value_init(&n);
  npdf_value_set_integer(&n, v);
  int ok = npdf_value_dict_set(dict, key, &n);
  npdf_value_destroy(&n);
  return ok;
}

/* The /Sig dictionary body, written by hand so /ByteRange and /Contents have
 * fixed widths. Returns the new object number or 0. */
static uint32_t sign_add_sig_dict(npdf_writer *w, size_t capacity, int timestamp,
                                           npdf_certification certify,
                                           const char *_Nullable __null_terminated reason,
                                           const char *_Nullable __null_terminated location,
                                           const char *_Nullable __null_terminated signer_name,
                                           const char *_Nullable __null_terminated signing_time) {
  /* Optional text entries, serialized through a scratch dictionary. */
  npdf_value extra;
  npdf_value_init(&extra);
  npdf_value_set_dict(&extra);
  int ok = 1;
  if (reason && reason[0]) ok = ok && npdf_dict_set_text(&extra, "Reason", reason);
  if (location && location[0]) ok = ok && npdf_dict_set_text(&extra, "Location", location);
  if (signer_name && signer_name[0]) ok = ok && npdf_dict_set_text(&extra, "Name", signer_name);
  if (signing_time && signing_time[0]) ok = ok && npdf_dict_set_text(&extra, "M", signing_time);
  npdf_buffer ex = {0};
  if (ok) ok = npdf_value_serialize(&extra, &ex) && ex.data && ex.size >= 4;
  npdf_value_destroy(&extra);

  npdf_buffer b = {0};
  uint32_t num = 0;
  if (ok) {
    npdf_buffer_puts(&b, timestamp ? "<</Type /DocTimeStamp" : "<</Type /Sig");
    npdf_buffer_puts(&b, " /Filter /Adobe.PPKLite /SubFilter ");
    npdf_buffer_puts(&b, timestamp ? "/ETSI.RFC3161 " : "/adbe.pkcs7.detached ");
    npdf_buffer_puts(&b, kByteRangeMark);
    npdf_buffer_puts(&b, " /Contents <");
    for (size_t i = 0; i < capacity * 2; i++) npdf_buffer_append(&b, "0", 1);
    npdf_buffer_puts(&b, "> ");
    if (certify != NPDF_CERTIFY_NOT) {
      npdf_buffer_puts(&b, "/Reference [<</Type /SigRef /TransformMethod /DocMDP /TransformParams "
                           "<</Type /TransformParams /V /1.2 /P ");
      npdf_buffer_puts(&b, certify == NPDF_CERTIFY_NO_CHANGES ? "1"
                           : certify == NPDF_CERTIFY_FORMS    ? "2"
                                                              : "3");
      npdf_buffer_puts(&b, ">>>>] ");
    }
    const char *__bidi_indexable exv = npdf_chars_view(ex.data, ex.size);
    npdf_buffer_append(&b, &exv[2], ex.size - 4); /* entries without << >> */
    npdf_buffer_puts(&b, ">>");
    if (!b.failed && b.data)
      num = npdf_writer_add_object(w, npdf_bytes_view(b.data, b.size), b.size);
  }
  npdf_buffer_destroy(&ex);
  npdf_buffer_destroy(&b);
  return num;
}

/* Object number of terminal field `name`, 0 if there is none; *is_sig tells
 * whether it is a signature field. */
static uint32_t sign_find_field(npdf_document *doc, const char *__null_terminated _Noescape name,
                                int *is_sig) {
  uint32_t n = npdf_document_form_field_count(doc);
  *is_sig = 0;
  for (uint32_t i = 0; i < n; i++) {
    npdf_form_field_info f;
    if (!npdf_document_get_form_field(doc, i, &f) || strcmp(f.name, name) != 0) continue;
    *is_sig = strcmp(f.type, "Sig") == 0;
    return f.object_number ? f.object_number : UINT32_MAX;
  }
  return 0;
}

/* ---- appearance ---- */

static const char *__bidi_indexable sign_chars(const npdf_buffer *b) {
  return npdf_chars_view(b->data, b->size ? b->size : 1);
}
static void sign_free(npdf_buffer *_Empties b) {
  npdf_buffer_destroy(b);
}
/* Add the stream object that `head` starts. */
static uint32_t sign_add_stream(npdf_writer *w, npdf_buffer *head,
                                         const npdf_buffer *content) {
  if (content->failed || !content->data) return 0;
  npdf_buffer_append(head, sign_chars(content), content->size);
  npdf_buffer_puts(head, "\nendstream");
  if (head->failed || !head->data) return 0;
  return npdf_writer_add_object(w, npdf_bytes_view(head->data, head->size),
                                head->size);
}

/* Helvetica advances of codes 32 to 126, in 1/1000 em. */
static const uint16_t kHelvetica[95] = {
    278, 278, 355, 556, 556, 889, 667, 191, 333, 333, 389, 584, 278, 333, 278, 278,
    556, 556, 556, 556, 556, 556, 556, 556, 556, 556, 278, 278, 584, 584, 584, 556,
    1015, 667, 667, 722, 722, 667, 611, 778, 722, 278, 500, 667, 556, 833, 722, 778,
    667, 778, 722, 667, 611, 722, 667, 944, 667, 667, 611, 278, 278, 278, 469, 556,
    333, 556, 556, 500, 556, 556, 278, 556, 556, 222, 222, 500, 222, 833, 556, 556,
    556, 556, 333, 500, 278, 556, 500, 722, 500, 500, 500, 334, 260, 334, 584};

/* One line of text: its width at size 1, and with `out` its string operand. */
static double sign_line(npdf_writer *w, int font, const char *__null_terminated _Noescape line,
                        npdf_buffer *_Nullable out) {
  if (font) {
    if (out) {
      char *_Owned _Nullable __null_terminated s = npdf_writer_font_text(w, font, line, NULL);
      npdf_buffer_puts(out, s ? s : "<>");
      free(s);
    }
    return npdf_writer_font_text_width(w, font, line);
  }
  size_t n = strlen(line), pos = 0;
  const char *__bidi_indexable p = __null_terminated_to_indexable(line);
  double width = 0;
  if (out) npdf_buffer_puts(out, "<");
  while (pos < n) {
    uint32_t c = npdf_utf8_next_chars(p, n, &pos);
    if (c < 32 || c > 255 || (c > 126 && c < 160)) c = '?';
    width += c < 127 ? kHelvetica[c - 32] / 1000.0 : 0.6;
    if (out) {
      char hex[3];
      snprintf(hex, sizeof(hex), "%02X", (unsigned)c);
      npdf_buffer_puts(out, hex);
    }
  }
  if (out) npdf_buffer_puts(out, ">");
  return width;
}

/* Take the next line of `text` from `pos` on. Returns 0 at the end. */
static int sign_next_line(const char *__counted_by(n) text, size_t n, size_t *pos,
                          char *__counted_by(512) line) {
  if (*pos >= n) return 0;
  size_t len = 0;
  for (; *pos < n && text[*pos] != '\n'; ++*pos)
    if (len < 511 && text[*pos] != '\r') line[len++] = text[*pos];
  if (*pos < n) ++*pos;
  /* not in the middle of a character */
  if (len == 511)
    while (len > 0 && ((unsigned char)line[len] & 0xc0) == 0x80) --len;
  line[len] = 0;
  return 1;
}

/* Write the appearance of a `width` x `height` signature showing `text`, for a page
 * turned by `rotation`. The text is as large as fits, up to 12 units. Returns its
 * object number. */
static uint32_t sign_add_appearance(npdf_writer *w, double width, double height,
                                    int rotation, int font,
                                    const char *__counted_by(n) text, size_t n) {
  const double margin = 3;
  /* The text runs along the box as it is shown, and is turned back. */
  char matrix[128] = "";
  if (rotation == 90 || rotation == 270) {
    double swap = width;
    width = height;
    height = swap;
  }
  if (rotation == 90)
    snprintf(matrix, sizeof(matrix), "/Matrix [0 1 -1 0 %.3f 0] ", height);
  else if (rotation == 180)
    snprintf(matrix, sizeof(matrix), "/Matrix [-1 0 0 -1 %.3f %.3f] ", width, height);
  else if (rotation == 270)
    snprintf(matrix, sizeof(matrix), "/Matrix [0 -1 1 0 0 %.3f] ", width);
  char line[512] = {0};
  double widest = 0;
  size_t pos = 0, lines = 0;
  while (sign_next_line(text, n, &pos, line)) {
    double advance = sign_line(w, font, line, NULL);
    if (advance > widest) widest = advance;
    ++lines;
  }
  double size = 12;
  if (lines && (height - 2 * margin) / (1.2 * (double)lines) < size)
    size = (height - 2 * margin) / (1.2 * (double)lines);
  if (widest > 0 && (width - 2 * margin) / widest < size) size = (width - 2 * margin) / widest;

  uint32_t font_object = 0;
  if (font) {
    font_object = npdf_writer_font_object(w, font);
  } else {
    static const uint8_t helvetica[] =
        "<</Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding>>";
    font_object = npdf_writer_add_object(w, helvetica, sizeof(helvetica) - 1);
  }
  if (!font_object) return 0;

  npdf_buffer c = {0}, b = {0};
  char part[512];
  snprintf(part, sizeof(part), "q 0.6 G 0.5 w 0.25 0.25 %.3f %.3f re S Q\n", width - 0.5,
           height - 0.5);
  npdf_buffer_puts(&c, part);
  if (size > 0.5) {
    snprintf(part, sizeof(part), "BT /F0 %.3f Tf %.3f TL %.3f %.3f Td 0 g\n", size, size * 1.2,
             margin, height - margin - size * 0.95);
    npdf_buffer_puts(&c, part);
    pos = 0;
    while (sign_next_line(text, n, &pos, line)) {
      sign_line(w, font, line, &c);
      npdf_buffer_puts(&c, " Tj T*\n");
    }
    npdf_buffer_puts(&c, "ET");
  }
  snprintf(part, sizeof(part),
           "<</Type /XObject /Subtype /Form /BBox [0 0 %.3f %.3f] %s/Resources <</Font "
           "<</F0 %u 0 R>>>> /Length %zu>>\nstream\n",
           width, height, matrix, font_object, c.size);
  npdf_buffer_puts(&b, part);
  uint32_t num = sign_add_stream(w, &b, &c);
  sign_free(&c);
  sign_free(&b);
  return num;
}

static void sign_text_line(npdf_buffer *b, const char *__null_terminated _Noescape label,
                           const char *_Nullable __null_terminated _Noescape value) {
  if (!value || !value[0]) return;
  if (b->size) npdf_buffer_puts(b, "\n");
  npdf_buffer_puts(b, label);
  npdf_buffer_puts(b, value);
}

/* The lines shown when the caller gives none. */
static void sign_default_text(npdf_buffer *b, const npdf_signature_options *o) {
  sign_text_line(b, "Digitally signed by ", o->signer_name);
  const char *_Nullable __null_terminated given = o->signing_time;
  size_t glen = given ? strlen(given) : 0;
  if (given && glen >= 16) {
    const char *__bidi_indexable t = __null_terminated_to_indexable(given);
    char date[64] = {0};
    size_t k = 0;
    date[k++] = t[2]; date[k++] = t[3]; date[k++] = t[4]; date[k++] = t[5];
    date[k++] = '-';
    date[k++] = t[6]; date[k++] = t[7];
    date[k++] = '-';
    date[k++] = t[8]; date[k++] = t[9];
    date[k++] = ' ';
    date[k++] = t[10]; date[k++] = t[11];
    date[k++] = ':';
    date[k++] = t[12]; date[k++] = t[13];
    date[k++] = ':';
    date[k++] = t[14]; date[k++] = t[15];
    if (glen == 17 && t[16] == 'Z') {
      date[k++] = ' '; date[k++] = 'U'; date[k++] = 'T'; date[k++] = 'C';
    }
    date[k] = 0;
    sign_text_line(b, "Date: ", date);
  }
  sign_text_line(b, "Reason: ", o->reason);
  sign_text_line(b, "Location: ", o->location);
  if (!b->size) npdf_buffer_puts(b, "Digitally signed");
}

/* Give `widget` the appearance for its /Rect, unless that is empty, and mark it
 * as printed and locked. */
static int sign_draw(npdf_writer *w, npdf_document *doc, npdf_value *widget,
                     const npdf_signature_options *o) {
  double rect[4] = {0, 0, 0, 0};
  npdf_value array;
  npdf_value_init(&array);
  const npdf_value *r = npdf_value_dict_get_const(widget, "Rect");
  if (r && npdf_resolve_copy(doc, r, &array) && array.kind == NPDF_VALUE_ARRAY)
    for (size_t i = 0; i < 4; ++i) {
      const npdf_value *v = npdf_value_array_get_const(&array, i);
      if (v && v->kind == NPDF_VALUE_NUMBER) rect[i] = npdf_value_as_real(v);
    }
  npdf_value_destroy(&array);
  int64_t flags = 0;
  const npdf_value *f = npdf_value_dict_get_const(widget, "F");
  if (f && f->kind == NPDF_VALUE_NUMBER) flags = npdf_value_as_integer(f);
  if (!sign_set_int(widget, "F", flags | 132)) return 0;
  double width = fabs(rect[2] - rect[0]), height = fabs(rect[3] - rect[1]);
  if (!(width >= 1 && height >= 1 && width < 1e5 && height < 1e5)) return 1;

  npdf_page_view view = {0};
  const npdf_value *p = npdf_value_dict_get_const(widget, "P");
  if (p && p->kind == NPDF_VALUE_REFERENCE)
    npdf_document_page_view(
        doc, npdf_document_page_index_of_object(doc, p->ref.object_number), &view);

  npdf_buffer text = {0};
  if (o->text)
    npdf_buffer_puts(&text, o->text);
  else
    sign_default_text(&text, o);
  uint32_t drawing =
      text.failed || !text.size
          ? 0
          : sign_add_appearance(w, width, height, view.rotation, o->font, sign_chars(&text), text.size);
  sign_free(&text);
  npdf_value ap;
  npdf_value_init(&ap);
  npdf_value_set_dict(&ap);
  int ok = drawing && sign_set_ref(&ap, "N", drawing, 0) && npdf_value_dict_set(widget, "AP", &ap);
  npdf_value_destroy(&ap);
  return ok;
}

/* Add `field_num`, unless 0, to /AcroForm /Fields and set /SigFlags 3, creating
 * the AcroForm when the catalog has none. `certifying`, unless 0, is the signature that
 * certifies the document. */
static int sign_register_field(npdf_writer *w, npdf_document *doc, uint32_t field_num,
                               uint32_t certifying) {
  uint32_t root_num = npdf_document_root_object(doc);
  npdf_resolved_object root;
  npdf_document_load_object(doc, root_num, 0, &root);
  int ok = root.success && root.value.kind == NPDF_VALUE_DICT;
  npdf_value acro, fields, ref;
  npdf_value_init(&acro);
  npdf_value_init(&fields);
  npdf_value_init(&ref);
  uint32_t acro_num = 0;
  if (ok && certifying) {
    npdf_value perms;
    npdf_value_init(&perms);
    const npdf_value *p = npdf_value_dict_get_const(&root.value, "Perms");
    if (!p || !npdf_resolve_copy(doc, p, &perms) || perms.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&perms);
      npdf_value_init(&perms);
      npdf_value_set_dict(&perms);
    }
    ok = sign_set_ref(&perms, "DocMDP", certifying, 0) &&
         npdf_value_dict_set(&root.value, "Perms", &perms);
    npdf_value_destroy(&perms);
  }
  if (ok) {
    const npdf_value *af = npdf_value_dict_get_const(&root.value, "AcroForm");
    if (af && af->kind == NPDF_VALUE_REFERENCE) acro_num = af->ref.object_number;
    if (!af || !npdf_resolve_copy(doc, af, &acro) || acro.kind != NPDF_VALUE_DICT) {
      npdf_value_destroy(&acro);
      npdf_value_init(&acro);
      npdf_value_set_dict(&acro);
      acro_num = 0;
    }
    const npdf_value *f = npdf_value_dict_get_const(&acro, "Fields");
    if (!f || !npdf_resolve_copy(doc, f, &fields) || fields.kind != NPDF_VALUE_ARRAY) {
      npdf_value_destroy(&fields);
      npdf_value_init(&fields);
      npdf_value_set_array(&fields);
    }
    npdf_value_set_reference(&ref, field_num, 0);
    if (field_num) ok = npdf_value_array_push(&fields, &ref);
    ok = ok && npdf_value_dict_set(&acro, "Fields", &fields) &&
         sign_set_int(&acro, "SigFlags", 3);
  }
  if (ok) {
    if (acro_num) {
      ok = npdf_writer_replace_value(w, acro_num, &acro) &&
           (!certifying || npdf_writer_replace_value(w, root_num, &root.value));
    } else {
      uint32_t created = npdf_writer_add_value(w, &acro);
      ok = created && sign_set_ref(&root.value, "AcroForm", created, 0) &&
           npdf_writer_replace_value(w, root_num, &root.value);
    }
  }
  npdf_value_destroy(&ref);
  npdf_value_destroy(&fields);
  npdf_value_destroy(&acro);
  npdf_resolved_object_destroy(&root);
  return ok;
}

/* Sign an empty signature field of the form. */
static int sign_existing_field(npdf_writer *w, npdf_document *doc, uint32_t field_num,
                               uint32_t sig_num, const npdf_signature_options *o) {
  npdf_resolved_object field;
  npdf_document_load_object(doc, field_num, 0, &field);
  int ok = field.success && field.value.kind == NPDF_VALUE_DICT &&
           sign_set_ref(&field.value, "V", sig_num, 0);
  const npdf_value *kids = ok ? npdf_value_dict_get_const(&field.value, "Kids") : NULL;
  if (ok && npdf_value_dict_get_const(&field.value, "Rect")) {
    ok = sign_draw(w, doc, &field.value, o);
  } else if (kids && kids->kind == NPDF_VALUE_ARRAY) {
    /* separate widgets */
    for (size_t i = 0; ok && i < npdf_value_array_length(kids); ++i) {
      const npdf_value *kid = npdf_value_array_get_const(kids, i);
      if (!kid || kid->kind != NPDF_VALUE_REFERENCE) continue;
      npdf_resolved_object widget;
      npdf_document_load_object(doc, kid->ref.object_number, kid->ref.generation, &widget);
      if (widget.success && widget.value.kind == NPDF_VALUE_DICT)
        ok = sign_draw(w, doc, &widget.value, o) &&
             npdf_writer_replace_value(w, kid->ref.object_number, &widget.value);
      npdf_resolved_object_destroy(&widget);
    }
  }
  ok = ok && npdf_writer_replace_value(w, field_num, &field.value);
  npdf_resolved_object_destroy(&field);
  return ok && sign_register_field(w, doc, 0, o->certify ? sig_num : 0);
}

/* Whether an existing field can be signed: it has no value yet. */
static int sign_field_is_empty(npdf_document *doc, uint32_t field_num) {
  npdf_resolved_object field;
  npdf_document_load_object(doc, field_num, 0, &field);
  int ok = field.success && field.value.kind == NPDF_VALUE_DICT;
  const npdf_value *v = ok ? npdf_value_dict_get_const(&field.value, "V") : NULL;
  if (v && v->kind != NPDF_VALUE_NULL) ok = 0;
  npdf_resolved_object_destroy(&field);
  return ok;
}

/* A signature field merged with its widget. */
static int sign_new_field(npdf_writer *w, npdf_document *doc, uint32_t sig_num,
                          const char *__null_terminated _Noescape name,
                          const npdf_signature_options *o) {
  npdf_value page;
  npdf_value_init(&page);
  int ok = npdf_document_get_page(doc, o->page_index, &page) && page.object_number != 0;
  uint32_t page_num = page.object_number;
  uint16_t page_gen = page.generation;
  npdf_value_destroy(&page);
  npdf_value field, rect;
  npdf_value_init(&field);
  npdf_value_init(&rect);
  npdf_value_set_dict(&field);
  npdf_value_set_array(&rect);
  for (int i = 0; i < 4 && ok; i++) {
    double low = fmin(o->rect[i % 2], o->rect[i % 2 + 2]);
    double high = fmax(o->rect[i % 2], o->rect[i % 2 + 2]);
    npdf_value z;
    npdf_value_init(&z);
    npdf_value_set_real(&z, i < 2 ? low : high);
    ok = npdf_value_array_push(&rect, &z);
    npdf_value_destroy(&z);
  }
  ok = ok && sign_set_name(&field, "FT", "Sig") && npdf_dict_set_text(&field, "T", name) &&
       sign_set_ref(&field, "V", sig_num, 0) && sign_set_name(&field, "Type", "Annot") &&
       sign_set_name(&field, "Subtype", "Widget") &&
       npdf_value_dict_set(&field, "Rect", &rect) &&
       sign_set_ref(&field, "P", page_num, page_gen) && sign_draw(w, doc, &field, o);
  npdf_value_destroy(&rect);
  uint32_t field_num = ok ? npdf_writer_add_value(w, &field) : 0;
  npdf_value_destroy(&field);
  return field_num && npdf_writer_append_page_annot(w, doc, o->page_index, field_num) &&
         sign_register_field(w, doc, field_num, o->certify ? sig_num : 0);
}

/* Whether the document has a signature, or a timestamp. */
static int sign_is_signed(npdf_document *doc) {
  const uint32_t n = npdf_document_form_field_count(doc);
  int is = 0;
  for (uint32_t i = 0; !is && i < n; i++) {
    npdf_form_field_info f;
    if (npdf_document_get_form_field(doc, i, &f) && strcmp(f.type, "Sig") == 0)
      is = !f.object_number || !sign_field_is_empty(doc, f.object_number);
  }
  return is;
}

static int sign_prepare_doc(npdf_writer *w, npdf_document *doc,
                            const npdf_signature_options *o) {
  int is_sig = 0;
  if (o->timestamp) {
    /* The first free name. */
    char name[32];
    for (uint32_t i = 1; i <= npdf_document_form_field_count(doc) + 1; i++) {
      snprintf(name, sizeof(name), "Timestamp%u", (unsigned)i);
      if (sign_find_field(doc, name, &is_sig)) continue;
      if (o->page_index >= npdf_document_page_count(doc)) return 0;
      const uint32_t num = sign_add_sig_dict(w, o->contents_capacity, 1, NPDF_CERTIFY_NOT, NULL, NULL, NULL, NULL);
      return num && sign_new_field(w, doc, num, name, o);
    }
    return 0;
  }
  const char *_Nullable __null_terminated name = o->field_name;
  if (!name || !name[0]) return 0;
  if (npdf_document_certification(doc) == NPDF_CERTIFY_NO_CHANGES ||
      (o->certify != NPDF_CERTIFY_NOT && sign_is_signed(doc)))
    return 0;
  uint32_t field_num = sign_find_field(doc, name, &is_sig);
  /* Check first: a failure must not leave objects behind in the writer. */
  if (field_num) {
    if (!is_sig || field_num == UINT32_MAX || !sign_field_is_empty(doc, field_num)) return 0;
  } else if (o->page_index >= npdf_document_page_count(doc)) {
    return 0;
  }
  uint32_t sig_num = sign_add_sig_dict(w, o->contents_capacity + o->timestamp_capacity, 0, o->certify,
                               o->reason, o->location, o->signer_name, o->signing_time);
  if (!sig_num) return 0;
  return field_num ? sign_existing_field(w, doc, field_num, sig_num, o)
                   : sign_new_field(w, doc, sig_num, name, o);
}

/* Find the last /ByteRange placeholder in `pdf` at or after `from`, patch it
 * with the real ranges and report them. */
static int sign_patch(uint8_t *__counted_by(size) pdf, size_t size, size_t from,
                               size_t *__counted_by(4) br) {
  size_t mlen = strlen(kByteRangeMark);
  size_t mark = SIZE_MAX;
  for (size_t i = from; i + mlen <= size; i++)
    if (memcmp(pdf + i, kByteRangeMark, mlen) == 0) mark = i;
  if (mark == SIZE_MAX) return 0;
  static const char kContents[] = " /Contents <";
  size_t clen = strlen(kContents);
  size_t c = mark + mlen;
  if (c + clen > size || memcmp(pdf + c, kContents, clen) != 0) return 0;
  size_t lt = c + clen - 1; /* the '<' */
  size_t gt = lt + 1;
  while (gt < size && pdf[gt] == '0') gt++;
  if (gt >= size || pdf[gt] != '>') return 0;
  br[0] = 0;
  br[1] = lt;
  br[2] = gt + 1;
  br[3] = size - (gt + 1);
  char nums[64];
  int n = snprintf(nums, sizeof(nums), "/ByteRange [0 %010zu %010zu %010zu]", br[1], br[2], br[3]);
  if (n != (int)mlen) return 0; /* a range wider than 10 digits */
  memcpy(pdf + mark, nums, mlen);
  return 1;
}

/* sign_patch over an owned single pointer and its known size. */
static int sign_patch_owned(uint8_t *pdf, size_t size, size_t *__counted_by(4) br) {
  return sign_patch(npdf_mut_bytes_view(pdf, size), size, 0, br);
}

int npdf_writer_prepare_signature_ex(npdf_writer *w, const npdf_signature_options *options,
                                     uint8_t *_Owned _Nullable *out, size_t *out_size,
                                     size_t byte_range[4]) {
  if (*out) free(_Take(*out));
  *out_size = 0;
  if (!w || !options || options->contents_capacity == 0 ||
      options->contents_capacity > NPDF_SIGN_MAX_CONTENTS ||
      options->timestamp_capacity > NPDF_SIGN_MAX_CONTENTS - options->contents_capacity)
    return 0;

  uint8_t *__single _Owned _Nullable bytes = NULL;
  size_t size = 0;
  int ok = npdf_writer_current_bytes(w, &bytes, &size);
  if (!bytes) return 0;
  npdf_document_out opened = {0};
  if (ok) ok = npdf_writer_open_revision(w, npdf_bytes_view(bytes, size), size, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (doc) {
    if (ok) ok = sign_prepare_doc(w, doc, options);
    npdf_document_close(doc);
  } else {
    ok = 0;
  }
  free(_Take(bytes));
  if (!ok) return 0;

  uint8_t *__single _Owned _Nullable pdf = NULL;
  size_t pdf_size = 0;
  if (!npdf_writer_write_incremental(w, &pdf, &pdf_size) || !pdf) {
    if (pdf) free(_Take(pdf));
    return 0;
  }
  if (!pdf) return 0;
  /* Ours is the last placeholder: the update is appended after the original. */
  size_t br[4] = {0, 0, 0, 0};
  int patched = sign_patch_owned(pdf, pdf_size, br);
  if (!patched) {
    free(_Take(pdf));
    return 0;
  }
  for (int i = 0; i < 4; i++) byte_range[i] = br[i];
  *out = _Take(pdf);
  *out_size = pdf_size;
  return 1;
}

int npdf_writer_prepare_signature(
    npdf_writer *w, const char *__null_terminated _Noescape field_name, uint32_t page_index,
    const char *_Nullable __null_terminated _Noescape reason,
    const char *_Nullable __null_terminated _Noescape location,
    const char *_Nullable __null_terminated _Noescape signer_name,
    const char *_Nullable __null_terminated _Noescape signing_time, size_t contents_capacity,
    uint8_t *_Owned _Nullable *out, size_t *out_size, size_t byte_range[4]) {
  npdf_signature_options o = {0};
  o.field_name = field_name;
  o.page_index = page_index;
  o.reason = reason;
  o.location = location;
  o.signer_name = signer_name;
  o.signing_time = signing_time;
  o.contents_capacity = contents_capacity;
  return npdf_writer_prepare_signature_ex(w, &o, out, out_size, byte_range);
}

int npdf_writer_prepare_timestamp(npdf_writer *w, size_t contents_capacity,
                                  uint8_t *_Owned _Nullable *out, size_t *out_size,
                                  size_t byte_range[4]) {
  npdf_signature_options o = {0};
  o.timestamp = 1;
  o.contents_capacity = contents_capacity ? contents_capacity : 16384;
  return npdf_writer_prepare_signature_ex(w, &o, out, out_size, byte_range);
}

int npdf_signature_embed(uint8_t *__counted_by(size) pdf, size_t size,
                         const size_t byte_range[4], const uint8_t *__counted_by(cms_len) cms,
                         size_t cms_len) {
  static const char hex[] = "0123456789abcdef";
  if (!pdf || !byte_range) return 0;
  size_t r0 = byte_range[0], r1 = byte_range[1], r2 = byte_range[2], r3 = byte_range[3];
  if (r0 != 0 || r1 >= r2 || r2 > size || r3 != size - r2 || r2 - r1 < 2) return 0;
  if (pdf[r1] != '<' || pdf[r2 - 1] != '>') return 0;
  size_t capacity = (r2 - r1 - 2) / 2;
  if (cms_len > capacity) return 0;
  for (size_t i = 0; i < cms_len; i++) {
    pdf[r1 + 1 + 2 * i] = (uint8_t)hex[cms[i] >> 4];
    pdf[r1 + 2 + 2 * i] = (uint8_t)hex[cms[i] & 15];
  }
  return 1;
}
