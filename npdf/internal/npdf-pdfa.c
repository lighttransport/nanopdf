/* SPDX-License-Identifier: Apache-2.0
 * npdf-pdfa — check files against PDF/A-1, -2 and -3
 *
 * Two passes: every object by itself, then the pages, following their content
 * streams, since fonts and colors only count where they are used.
 */
#include "npdf-pdfa.h"
#include "npdf-worklist.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-content.h"
#include "npdf-imap.h"
#include "npdf-object.h"
#include "npdf-text-util.h"
#include "npdf-xml.h"
#include "npdf-xmp.h"

#define PA_MAX_ISSUES 1000
#define PA_MAX_DEPTH 24
#define PA_NO_PAGE UINT32_MAX

typedef struct {
  npdf_document *_Unchecked doc;
  npdf_pdfa_report *_Unchecked report;
  int part;
  char level; /* 'A', 'B', 'U'; of part 4: 0, 'E', 'F' */
  uint32_t page;    /* being checked */
  npdf_imap seen;   /* objects reached from content, already checked */
  int has_intent;   /* a PDF/A output intent */
  int intent_parts; /* components of its profile, 0 if there is none */
  int transparency; /* used on this page */
  int associated;   /* some object has associated files */
  int attached;     /* there are files that must be associated */
} pa_check;

static npdf_document *pa_doc(pa_check *c) { __unsafe { return c->doc; } }
static npdf_pdfa_report *pa_report(pa_check *c) { __unsafe { return c->report; } }

static const char *const kRuleText[] = {
    "",
    "The file must start with a %PDF-1.x header (%PDF-2.x for PDF/A-4) and a comment of binary bytes.",
    "The trailer must have an ID, and nothing may follow the end of the file.",
    "PDF/A-1 does not allow cross-reference streams and object streams.",
    "The file must not be encrypted.",
    "Only standard filters other than LZWDecode may be used.",
    "Stream data must be inside the file.",
    "A value is beyond the limits for PDF/A.",
    "The document must have well-formed, uncompressed XMP metadata.",
    "The XMP metadata must state the PDF/A part and conformance level.",
    "The information dictionary must agree with the XMP metadata (PDF/A-4: be left out).",
    "XMP properties must be predefined or described by an extension schema.",
    "The PDF/A output intent must have a valid ICC profile.",
    "ICC profiles must be valid and have the right number of components.",
    "Device colors need an output intent for the same kind of color.",
    "Fonts used to show text must be embedded.",
    "The font's dictionary lacks something PDF/A needs.",
    "Text must be mappable to Unicode.",
    "Transparency is not allowed (PDF/A-1) or needs a color space.",
    "The graphics state uses an entry or value PDF/A does not allow.",
    "The content stream uses an operator PDF does not define.",
    "The image uses a feature PDF/A does not allow.",
    "The XObject uses a feature PDF/A does not allow.",
    "The annotation's type or flags are not allowed.",
    "The annotation's appearance is missing or not allowed.",
    "The form uses a feature PDF/A does not allow.",
    "The action is not allowed.",
    "The embedded file is not allowed or not described as required.",
    "Layers are not allowed (PDF/A-1) or not described as required.",
    "Level A needs a tagged document with a structure tree.",
    "The language is not a valid language tag.",
    "The permissions dictionary has entries PDF/A does not allow.",
};

const char *__null_terminated npdf_pdfa_rule_text(npdf_pdfa_rule rule) {
  size_t i = (size_t)rule;
  return i < sizeof(kRuleText) / sizeof(kRuleText[0]) ? kRuleText[i] : "";
}

void npdf_pdfa_report_destroy(npdf_pdfa_report *_Empties report) {
  free(_Take(report->issues));
  report->issue_cap = 0;
  report->issues = NULL;
  report->issue_count = 0;
}

static void pa_issue(pa_check *c, npdf_pdfa_rule rule, uint32_t object,
                     const char *__null_terminated _Noescape detail) {
  npdf_pdfa_report *r = pa_report(c);
  if (!r->issues || (c->part == 4 && rule == NPDF_PDFA_LIMIT)) return; /* PDF 2.0 has none */
  for (size_t i = 0; i < r->issue_count; ++i)
    if (r->issues[i].rule == rule && r->issues[i].object == object &&
        strcmp(r->issues[i].detail, detail) == 0)
      return;
  r->total++;
  if (r->issue_count >= r->issue_cap) return;
  npdf_pdfa_issue *issue = &r->issues[r->issue_count++];
  issue->rule = rule;
  issue->object = object;
  issue->page = c->page;
  snprintf(issue->detail, sizeof(issue->detail), "%s", detail);
}

/* The same with a name after the text. */
static void pa_issue_name(pa_check *c, npdf_pdfa_rule rule, uint32_t object,
                          const char *__null_terminated _Noescape detail,
                          const char *__null_terminated _Nullable _Noescape name) {
  char text[96];
  snprintf(text, sizeof(text), "%s%.60s", detail, name ? name : "?");
  pa_issue(c, rule, object, text);
}

/* ---- values ---- */

static int pa_load(pa_check *c, const npdf_value *ref, npdf_resolved_object *out) {
  npdf_document_load_object(pa_doc(c), ref->ref.object_number, ref->ref.generation, out);
  return out->success;
}

/* Copy a value, following a reference; undefined if there is none. */
static void pa_copy(pa_check *c, const npdf_value *_Nullable v, npdf_value *out) {
  npdf_value_init(out);
  if (!v) return;
  if (v->kind != NPDF_VALUE_REFERENCE) {
    npdf_value_copy(out, v);
    return;
  }
  npdf_resolved_object ro;
  if (pa_load(c, v, &ro)) npdf_value_move(out, &ro.value);
  npdf_resolved_object_destroy(&ro);
  if (out->kind != NPDF_VALUE_UNDEFINED) out->object_number = v->ref.object_number;
}

/* An entry of a dictionary, or of a stream's dictionary. */
static const npdf_value *_Nullable pa_get(const npdf_value *v, const char *__null_terminated key) {
  if (v->kind == NPDF_VALUE_DICT) return npdf_value_dict_get_const(v, key);
  if (v->kind != NPDF_VALUE_STREAM) return NULL;
  const npdf_value *d = npdf_value_stream_dict_const(v);
  return d ? npdf_value_dict_get_const(d, key) : NULL;
}

static void pa_entry(pa_check *c, const npdf_value *v, const char *__null_terminated key,
                     npdf_value *out) {
  pa_copy(c, pa_get(v, key), out);
}

static int pa_is_name(const npdf_value *_Nullable v, const char *__null_terminated _Noescape name) {
  if (!v || v->kind != NPDF_VALUE_NAME) return 0;
  const char *_Nullable __null_terminated have = npdf_value_name(v);
  return have && strcmp(have, name) == 0;
}

/* Whether an entry is that name. */
static int pa_entry_is(pa_check *c, const npdf_value *v, const char *__null_terminated key,
                       const char *__null_terminated _Noescape name) {
  npdf_value e;
  pa_entry(c, v, key, &e);
  int is = pa_is_name(&e, name);
  npdf_value_destroy(&e);
  return is;
}

static int pa_entry_true(pa_check *c, const npdf_value *v, const char *__null_terminated key) {
  npdf_value e;
  pa_entry(c, v, key, &e);
  int is = e.kind == NPDF_VALUE_BOOL && e.boolean;
  npdf_value_destroy(&e);
  return is;
}

/* An entry as text, for names. */
static void pa_entry_name(pa_check *c, const npdf_value *v, const char *__null_terminated key,
                          char *__counted_by(64) out) {
  npdf_value e;
  pa_entry(c, v, key, &e);
  const char *_Nullable __null_terminated name =
      e.kind == NPDF_VALUE_NAME ? npdf_value_name(&e) : NULL;
  snprintf(out, 64, "%s", name ? name : "");
  npdf_value_destroy(&e);
}

static double pa_entry_number(pa_check *c, const npdf_value *v, const char *__null_terminated key,
                              double fallback) {
  npdf_value e;
  pa_entry(c, v, key, &e);
  double n = e.kind == NPDF_VALUE_NUMBER ? npdf_value_as_real(&e) : fallback;
  npdf_value_destroy(&e);
  return n;
}

/* Whether `name` is in a list of names separated and enclosed by spaces. */
static int pa_listed(const char *__null_terminated list,
                     const char *__null_terminated _Noescape name) {
  size_t total = strlen(list), n = strlen(name);
  const char *__bidi_indexable l = __null_terminated_to_indexable(list);
  const char *__bidi_indexable w = __null_terminated_to_indexable(name);
  for (size_t i = 0; n && i + n + 2 <= total; ++i)
    if (l[i] == ' ' && l[i + n + 1] == ' ' && npdf_memcmp_bytes(l + i + 1, w, n) == 0) return 1;
  return 0;
}

/* Remember an object; 1 the first time. Direct objects always count as new. */
static int pa_first(pa_check *c, uint32_t object) {
  if (!object) return 1;
  if (npdf_imap_contains(&c->seen, object)) return 0;
  return npdf_imap_set(&c->seen, object, 1, 0);
}

/* An object's resources, with the dictionaries in them resolved so that looking
 * something up need not copy them. */
static void pa_resources(pa_check *c, const npdf_value *owner, npdf_value *out) {
  static const char *const kinds[] = {"ColorSpace", "ExtGState", "Font",
                                      "Pattern",    "Shading",   "XObject"};
  pa_entry(c, owner, "Resources", out);
  if (out->kind != NPDF_VALUE_DICT) return;
  for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
    const npdf_value *v = npdf_value_dict_get_const(out, kinds[i]);
    if (!v || v->kind != NPDF_VALUE_REFERENCE) continue;
    npdf_value group;
    pa_copy(c, v, &group);
    if (group.kind == NPDF_VALUE_DICT) npdf_value_dict_set(out, kinds[i], &group);
    npdf_value_destroy(&group);
  }
}

/* resources[kind][name], for resources from pa_resources. */
static void pa_resource(const npdf_value *_Nullable resources,
                        const char *__null_terminated kind,
                        const char *__null_terminated _Noescape name, npdf_value *out) {
  npdf_value_init(out);
  if (!resources || resources->kind != NPDF_VALUE_DICT) return;
  const npdf_value *group = npdf_value_dict_get_const(resources, kind);
  if (!group || group->kind != NPDF_VALUE_DICT) return;
  const npdf_value *v = npdf_value_dict_get_const(group, name);
  if (v) npdf_value_copy(out, v);
}

/* ---- colors ---- */

/* What an ICC profile says about itself. Returns its number of components, 0
 * if it is damaged. */
static int pa_profile(pa_check *c, const npdf_value *stream, uint32_t object,
                      int *major, char *__counted_by(5) device_class) {
  npdf_decoded_stream d = {0};
  int parts = 0;
  int ok = 0;
  ok = npdf_document_decode_stream(pa_doc(c), stream, object, 0, &d);
  if (ok && d.data && d.size >= 128 && d.data[36] == 'a' && d.data[37] == 'c' &&
      d.data[38] == 's' && d.data[39] == 'p') {
    char space[5] = {0};
    for (int i = 0; i < 4; ++i) {
      device_class[i] = (char)d.data[12 + i];
      space[i] = (char)d.data[16 + i];
    }
    device_class[4] = 0;
    *major = d.data[8];
    if (strcmp(space, "RGB ") == 0 || strcmp(space, "Lab ") == 0) parts = 3;
    if (strcmp(space, "GRAY") == 0) parts = 1;
    if (strcmp(space, "CMYK") == 0) parts = 4;
  }
  npdf_decoded_stream_destroy(&d);
  return parts;
}

static void pa_device_color(pa_check *c, int parts) {
  if (c->has_intent && (parts == 1 || c->intent_parts == parts)) return;
  pa_issue(c, NPDF_PDFA_DEVICE_COLOR, 0,
           parts == 1   ? "DeviceGray without an output intent"
           : parts == 3 ? "DeviceRGB without an RGB output intent"
                        : "DeviceCMYK without a CMYK output intent");
}

static int pa_device_parts(const char *__null_terminated _Noescape name) {
  return strcmp(name, "DeviceGray") == 0 || strcmp(name, "G") == 0      ? 1
         : strcmp(name, "DeviceRGB") == 0 || strcmp(name, "RGB") == 0   ? 3
         : strcmp(name, "DeviceCMYK") == 0 || strcmp(name, "CMYK") == 0 ? 4
                                                                        : 0;
}

static void pa_color_space(pa_check *c, const npdf_value *_Nullable resources,
                           const npdf_value *_Nullable given, int depth);

static void pa_use_device(pa_check *c, const npdf_value *_Nullable resources, int parts,
                          int depth) {
  npdf_value entry, chosen;
  pa_resource(resources, "ColorSpace",
              parts == 1   ? "DefaultGray"
              : parts == 3 ? "DefaultRGB"
                           : "DefaultCMYK",
              &entry);
  pa_copy(c, &entry, &chosen);
  if (chosen.kind == NPDF_VALUE_ARRAY)
    pa_color_space(c, NULL, &chosen, depth + 1);
  else
    pa_device_color(c, parts);
  npdf_value_destroy(&chosen);
  npdf_value_destroy(&entry);
}

static void pa_color_name(pa_check *c, const npdf_value *_Nullable resources,
                         const char *__null_terminated _Noescape name, int depth);
static void pa_icc_space(pa_check *c, const npdf_value *_Nullable ref);

typedef struct {
  npdf_value value;
  int depth;
} pa_color_task;

__unsafe static void pa_color_space(pa_check *c, const npdf_value *_Nullable resources,
                           const npdf_value *_Nullable given, int depth) {
  if (!given || depth > PA_MAX_DEPTH) return;
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 16);
  pa_color_task *first = (pa_color_task *)calloc(1, sizeof(*first));
  if (!first) {
    npdf_worklist_destroy(&stack);
    return;
  }
  npdf_value_init(&first->value);
  pa_copy(c, given, &first->value);
  first->depth = depth;
  if (!npdf_worklist_push(&stack, (uintptr_t)first)) {
    npdf_value_destroy(&first->value);
    free(first);
    npdf_worklist_destroy(&stack);
    return;
  }
  while (stack.count) {
    pa_color_task *task =
        __unsafe_forge_single(pa_color_task *, (void *)npdf_worklist_pop(&stack));
    npdf_value cs;
    npdf_value_init(&cs);
    npdf_value_move(&cs, &task->value);
    const npdf_value *res = resources;
    int dep = task->depth;
    free(task);
    if (dep > PA_MAX_DEPTH) {
      npdf_value_destroy(&cs);
      continue;
    }
    const char *_Nullable __null_terminated direct = npdf_value_name(&cs);
    if (cs.kind == NPDF_VALUE_NAME && direct) {
      pa_color_name(c, res, direct, dep);
    } else if (cs.kind == NPDF_VALUE_ARRAY) {
      npdf_value kind;
      pa_copy(c, npdf_value_array_get_const(&cs, 0), &kind);
      const npdf_value *second = npdf_value_array_get_const(&cs, 1);
      const npdf_value *third = npdf_value_array_get_const(&cs, 2);
      const char *_Nullable __null_terminated one = npdf_value_name(&kind);
      if (pa_is_name(&kind, "ICCBased")) {
        if (second &&
            (second->kind != NPDF_VALUE_REFERENCE || pa_first(c, second->ref.object_number)))
          pa_icc_space(c, second);
      } else if (pa_is_name(&kind, "Indexed") || pa_is_name(&kind, "I") ||
                 pa_is_name(&kind, "Pattern")) {
        if (second) {
          pa_color_task *next = (pa_color_task *)calloc(1, sizeof(*next));
          if (next) {
            npdf_value_init(&next->value);
            pa_copy(c, second, &next->value);
            next->depth = dep + 1;
            if (!npdf_worklist_push(&stack, (uintptr_t)next)) {
              npdf_value_destroy(&next->value);
              free(next);
            }
          }
        }
      } else if (pa_is_name(&kind, "Separation") || pa_is_name(&kind, "DeviceN")) {
        npdf_value names;
        pa_copy(c, second, &names);
        if (names.kind == NPDF_VALUE_ARRAY &&
            npdf_value_array_length(&names) > (c->part == 1 ? 8u : 32u))
          pa_issue(c, NPDF_PDFA_LIMIT, 0, "too many colorants in DeviceN");
        npdf_value_destroy(&names);
        if (third) {
          pa_color_task *next = (pa_color_task *)calloc(1, sizeof(*next));
          if (next) {
            npdf_value_init(&next->value);
            pa_copy(c, third, &next->value);
            next->depth = dep + 1;
            if (!npdf_worklist_push(&stack, (uintptr_t)next)) {
              npdf_value_destroy(&next->value);
              free(next);
            }
          }
        }
      } else if (kind.kind == NPDF_VALUE_NAME && one && pa_device_parts(one)) {
        pa_color_name(c, res, one, dep);
      }
      npdf_value_destroy(&kind);
    }
    npdf_value_destroy(&cs);
  }
  npdf_worklist_destroy(&stack);
}

static void pa_color_name(pa_check *c, const npdf_value *_Nullable resources,
                          const char *__null_terminated _Noescape name, int depth) {
  int parts = pa_device_parts(name);
  if (parts) {
    pa_use_device(c, resources, parts, depth);
    return;
  }
  if (!resources || strcmp(name, "Pattern") == 0 || depth > PA_MAX_DEPTH) return;
  npdf_value entry, space;
  pa_resource(resources, "ColorSpace", name, &entry);
  pa_copy(c, &entry, &space);
  if (space.kind != NPDF_VALUE_UNDEFINED) pa_color_space(c, resources, &space, depth + 1);
  npdf_value_destroy(&space);
  npdf_value_destroy(&entry);
}

static void pa_icc_space(pa_check *c, const npdf_value *_Nullable ref) {
  npdf_value stream;
  pa_copy(c, ref, &stream);
  uint32_t object = stream.object_number;
  if (stream.kind != NPDF_VALUE_STREAM) {
    pa_issue(c, NPDF_PDFA_ICC_PROFILE, object, "profile missing");
  } else {
    char device_class[5] = {0};
    int major = 0;
    int parts = pa_profile(c, &stream, object, &major, device_class);
    int n = (int)pa_entry_number(c, &stream, "N", 0);
    if (!parts)
      pa_issue(c, NPDF_PDFA_ICC_PROFILE, object, "profile damaged");
    else if (n != parts)
      pa_issue(c, NPDF_PDFA_ICC_PROFILE, object, "N does not match the profile");
    else if (major > (c->part == 1 ? 2 : 4))
      pa_issue(c, NPDF_PDFA_ICC_PROFILE, object, "profile version too new");
    else if (!pa_listed(" prtr mntr scnr spac ", device_class))
      pa_issue(c, NPDF_PDFA_ICC_PROFILE, object, "profile of the wrong class");
  }
  npdf_value_destroy(&stream);
}



/* ---- fonts ---- */

static void pa_content(pa_check *c, const npdf_value *stream, uint32_t object,
                       const npdf_value *_Nullable resources, int depth);

static int pa_has_stream(pa_check *c, const npdf_value *v, const char *__null_terminated key) {
  npdf_value e;
  pa_entry(c, v, key, &e);
  int is = e.kind == NPDF_VALUE_STREAM;
  npdf_value_destroy(&e);
  return is;
}

static const char kCMaps[] =
    " Identity-H Identity-V GB-EUC-H GB-EUC-V GBpc-EUC-H GBpc-EUC-V GBK-EUC-H GBK-EUC-V "
    "GBKp-EUC-H GBKp-EUC-V GBK2K-H GBK2K-V UniGB-UCS2-H UniGB-UCS2-V UniGB-UTF16-H "
    "UniGB-UTF16-V B5pc-H B5pc-V HKscs-B5-H HKscs-B5-V ETen-B5-H ETen-B5-V ETenms-B5-H "
    "ETenms-B5-V CNS-EUC-H CNS-EUC-V UniCNS-UCS2-H UniCNS-UCS2-V UniCNS-UTF16-H "
    "UniCNS-UTF16-V 83pv-RKSJ-H 90ms-RKSJ-H 90ms-RKSJ-V 90msp-RKSJ-H 90msp-RKSJ-V "
    "90pv-RKSJ-H Add-RKSJ-H Add-RKSJ-V EUC-H EUC-V Ext-RKSJ-H Ext-RKSJ-V H V UniJIS-UCS2-H "
    "UniJIS-UCS2-V UniJIS-UCS2-HW-H UniJIS-UCS2-HW-V UniJIS-UTF16-H UniJIS-UTF16-V "
    "KSC-EUC-H KSC-EUC-V KSCms-UHC-H KSCms-UHC-V KSCms-UHC-HW-H KSCms-UHC-HW-V KSCpc-EUC-H "
    "UniKS-UCS2-H UniKS-UCS2-V UniKS-UTF16-H UniKS-UTF16-V ";

/* A composite font's descendant into `out`. */
static void pa_descendant(pa_check *c, const npdf_value *font, npdf_value *out) {
  npdf_value list;
  pa_entry(c, font, "DescendantFonts", &list);
  if (list.kind == NPDF_VALUE_ARRAY)
    pa_copy(c, npdf_value_array_get_const(&list, 0), out);
  else
    npdf_value_init(out);
  npdf_value_destroy(&list);
}

/* Whether two dictionaries have the same string under a key. */
static int pa_same_string(pa_check *c, const npdf_value *a, const npdf_value *b,
                          const char *__null_terminated key) {
  npdf_value x, y;
  pa_entry(c, a, key, &x);
  pa_entry(c, b, key, &y);
  int same = 1;
  if (x.kind == NPDF_VALUE_STRING && y.kind == NPDF_VALUE_STRING) {
    size_t n = npdf_value_string_size(&x);
    same = n == npdf_value_string_size(&y);
    const uint8_t *p = npdf_value_string_data(&x);
    const uint8_t *q = npdf_value_string_data(&y);
    if (same && n && p && q)
      same = npdf_memcmp_bytes(npdf_bytes_view(p, n), npdf_bytes_view(q, n), n) == 0;
  }
  npdf_value_destroy(&y);
  npdf_value_destroy(&x);
  return same;
}

static void pa_composite_font(pa_check *c, const npdf_value *font, const npdf_value *cid,
                              uint32_t object, int mapped) {
  char cmap[64], ordering[64] = {0};
  pa_entry_name(c, font, "Encoding", cmap);
  int own_cmap = pa_has_stream(c, font, "Encoding");
  if (!own_cmap && !pa_listed(kCMaps, cmap))
    pa_issue_name(c, NPDF_PDFA_FONT_DICTIONARY, object, "CMap not embedded: ", cmap);
  if (own_cmap) {
    npdf_value stream, base;
    pa_entry(c, font, "Encoding", &stream);
    pa_entry(c, &stream, "UseCMap", &base);
    const char *_Nullable __null_terminated name = npdf_value_name(&base);
    if (base.kind == NPDF_VALUE_STREAM ||
        (base.kind == NPDF_VALUE_NAME && name && !pa_listed(kCMaps, name)))
      pa_issue(c, NPDF_PDFA_FONT_DICTIONARY, object, "CMap uses another CMap");
    npdf_value_destroy(&base);
    npdf_value a, b;
    pa_entry(c, &stream, "CIDSystemInfo", &a);
    pa_entry(c, cid, "CIDSystemInfo", &b);
    if (a.kind == NPDF_VALUE_DICT && b.kind == NPDF_VALUE_DICT &&
        (!pa_same_string(c, &a, &b, "Registry") || !pa_same_string(c, &a, &b, "Ordering") ||
         (c->part > 1 &&
          pa_entry_number(c, &b, "Supplement", 0) > pa_entry_number(c, &a, "Supplement", 0))))
      pa_issue(c, NPDF_PDFA_FONT_DICTIONARY, object, "CMap for another character collection");
    npdf_value_destroy(&b);
    npdf_value_destroy(&a);
    npdf_value_destroy(&stream);
  }
  npdf_value info, o;
  pa_entry(c, cid, "CIDSystemInfo", &info);
  pa_entry(c, &info, "Ordering", &o);
  if (o.kind == NPDF_VALUE_STRING) {
    size_t n = npdf_value_string_size(&o);
    const uint8_t *s = npdf_value_string_data(&o);
    if (s && n && n < sizeof(ordering)) npdf_memcpy_bytes(ordering, npdf_bytes_view(s, n), n);
  }
  npdf_value_destroy(&o);
  npdf_value_destroy(&info);
  if (pa_entry_is(c, cid, "Subtype", "CIDFontType2") && !pa_has_stream(c, cid, "CIDToGIDMap") &&
      !pa_entry_is(c, cid, "CIDToGIDMap", "Identity"))
    pa_issue(c, NPDF_PDFA_FONT_DICTIONARY, object, "CIDToGIDMap missing");
  if ((c->level == 'A' || c->level == 'U') && !mapped && !pa_listed(" GB1 CNS1 Japan1 Korea1 ", ordering))
    pa_issue(c, NPDF_PDFA_NO_UNICODE, object, "font without ToUnicode");
}

static void pa_font(pa_check *c, const npdf_value *_Nullable ref, int depth) {
  npdf_value font;
  pa_copy(c, ref, &font);
  uint32_t object = font.object_number;
  if (font.kind == NPDF_VALUE_DICT && pa_first(c, object)) {
    char subtype[64], name[64];
    pa_entry_name(c, &font, "Subtype", subtype);
    pa_entry_name(c, &font, "BaseFont", name);
    int mapped = pa_has_stream(c, &font, "ToUnicode");
    if (strcmp(subtype, "Type3") == 0) {
      npdf_value glyphs, resources;
      pa_entry(c, &font, "CharProcs", &glyphs);
      pa_resources(c, &font, &resources);
      const npdf_dict_entry *__bidi_indexable e =
          glyphs.kind == NPDF_VALUE_DICT ? npdf_value_dict_entries(&glyphs) : NULL;
      for (size_t i = 0; e && i < npdf_value_dict_length(&glyphs); ++i) {
        npdf_value glyph;
        pa_copy(c, &e[i].value, &glyph);
        if (glyph.kind == NPDF_VALUE_STREAM && pa_first(c, glyph.object_number))
          pa_content(c, &glyph, glyph.object_number, &resources, depth + 1);
        npdf_value_destroy(&glyph);
      }
      npdf_value_destroy(&resources);
      npdf_value_destroy(&glyphs);
    } else {
      npdf_value descriptor;
      int composite = strcmp(subtype, "Type0") == 0;
      if (composite) {
        npdf_value cid;
        pa_descendant(c, &font, &cid);
        pa_composite_font(c, &font, &cid, object, mapped);
        pa_entry(c, &cid, "FontDescriptor", &descriptor);
        npdf_value_destroy(&cid);
      } else {
        pa_entry(c, &font, "FontDescriptor", &descriptor);
      }
      if (!pa_has_stream(c, &descriptor, "FontFile") &&
          !pa_has_stream(c, &descriptor, "FontFile2") &&
          !pa_has_stream(c, &descriptor, "FontFile3"))
        pa_issue_name(c, NPDF_PDFA_FONT_NOT_EMBEDDED, object, "font ", name);
      int subset = 0;
      if (strlen(name) > 7) {
        subset = 1;
        for (int i = 0; i < 6; ++i) subset = subset && name[i] >= 'A' && name[i] <= 'Z';
        subset = subset && name[6] == '+';
      }
      if (c->part == 1 && subset) {
        if (composite && !pa_has_stream(c, &descriptor, "CIDSet"))
          pa_issue(c, NPDF_PDFA_FONT_DICTIONARY, object, "CIDSet missing");
        if (!composite && (strcmp(subtype, "Type1") == 0 || strcmp(subtype, "MMType1") == 0) && !pa_get(&descriptor, "CharSet"))
          pa_issue(c, NPDF_PDFA_FONT_DICTIONARY, object, "CharSet missing");
      }
      npdf_value encoding;
      pa_entry(c, &font, "Encoding", &encoding);
      if (!composite) {
        double flags = pa_entry_number(c, &descriptor, "Flags", 0);
        int symbolic = flags >= 0 && flags < 4294967296.0 && ((uint32_t)flags & 4u) != 0;
        if (strcmp(subtype, "TrueType") == 0) {
          char base[64];
          pa_entry_name(c, &encoding, "BaseEncoding", base);
          const char *_Nullable __null_terminated whole = npdf_value_name(&encoding);
          int standard = encoding.kind == NPDF_VALUE_NAME && whole
                             ? pa_listed(" WinAnsiEncoding MacRomanEncoding ", whole)
                             : pa_listed(" WinAnsiEncoding MacRomanEncoding ", base);
          if (!symbolic && !standard)
            pa_issue(c, NPDF_PDFA_FONT_DICTIONARY, object,
                     "encoding of a nonsymbolic TrueType font");
          if (symbolic && encoding.kind != NPDF_VALUE_UNDEFINED)
            pa_issue(c, NPDF_PDFA_FONT_DICTIONARY, object, "encoding of a symbolic TrueType font");
        }
        /* Standard encodings and glyph names say which characters are meant. */
        if ((c->level == 'A' || c->level == 'U') && !mapped &&
            encoding.kind == NPDF_VALUE_UNDEFINED && symbolic && strcmp(subtype, "TrueType") == 0)
          pa_issue(c, NPDF_PDFA_NO_UNICODE, object, "font without ToUnicode");
      }
      npdf_value_destroy(&encoding);
      npdf_value_destroy(&descriptor);
    }
  }
  npdf_value_destroy(&font);
}

/* ---- graphics state, XObjects, patterns ---- */

static void pa_transparent(pa_check *c, uint32_t object, const char *__null_terminated what) {
  c->transparency = 1;
  if (c->part == 1) pa_issue(c, NPDF_PDFA_TRANSPARENCY, object, what);
}

static const char kIntents[] =
    " RelativeColorimetric AbsoluteColorimetric Perceptual Saturation ";
static const char kBlendModes[] =
    " Normal Compatible Multiply Screen Overlay Darken Lighten ColorDodge ColorBurn HardLight "
    "SoftLight Difference Exclusion Hue Saturation Color Luminosity ";

static void pa_blend_mode(pa_check *c, const npdf_value *gs, uint32_t object) {
  npdf_value mode;
  pa_entry(c, gs, "BM", &mode);
  if (mode.kind == NPDF_VALUE_ARRAY) {
    npdf_value first;
    pa_copy(c, npdf_value_array_get_const(&mode, 0), &first);
    npdf_value_destroy(&mode);
    npdf_value_init(&mode);
    npdf_value_move(&mode, &first);
    npdf_value_destroy(&first);
  }
  const char *_Nullable __null_terminated name = npdf_value_name(&mode);
  if (mode.kind == NPDF_VALUE_NAME && name) {
    if (!pa_listed(kBlendModes, name))
      pa_issue_name(c, NPDF_PDFA_GRAPHICS_STATE, object, "blend mode ", name);
    if (strcmp(name, "Normal") != 0 && strcmp(name, "Compatible") != 0)
      pa_transparent(c, object, "blend mode");
  }
  npdf_value_destroy(&mode);
}

static void pa_graphics_state(pa_check *c, const npdf_value *_Nullable ref,
                              const npdf_value *_Nullable resources, int depth) {
  npdf_value gs, v;
  pa_copy(c, ref, &gs);
  uint32_t object = gs.object_number;
  if (pa_get(&gs, "TR")) pa_issue(c, NPDF_PDFA_GRAPHICS_STATE, object, "transfer function");
  if (pa_get(&gs, "TR2") && !pa_entry_is(c, &gs, "TR2", "Default"))
    pa_issue(c, NPDF_PDFA_GRAPHICS_STATE, object, "transfer function");
  if (pa_get(&gs, c->part == 4 ? "HTO" : "HTP"))
    pa_issue(c, NPDF_PDFA_GRAPHICS_STATE, object, "halftone phase");
  pa_entry(c, &gs, "RI", &v);
  const char *_Nullable __null_terminated intent = npdf_value_name(&v);
  if (v.kind == NPDF_VALUE_NAME && intent && !pa_listed(kIntents, intent))
    pa_issue_name(c, NPDF_PDFA_GRAPHICS_STATE, object, "rendering intent ", intent);
  npdf_value_destroy(&v);
  pa_entry(c, &gs, "HT", &v);
  if (c->part > 1 && (v.kind == NPDF_VALUE_DICT || v.kind == NPDF_VALUE_STREAM)) {
    double type = pa_entry_number(c, &v, "HalftoneType", 0);
    if (type != 1 && type != 5)
      pa_issue(c, NPDF_PDFA_GRAPHICS_STATE, object, "halftone type");
    if (pa_get(&v, "HalftoneName"))
      pa_issue(c, NPDF_PDFA_GRAPHICS_STATE, object, "halftone name");
  }
  npdf_value_destroy(&v);
  if (pa_entry_number(c, &gs, "CA", 1) < 0.99999 || pa_entry_number(c, &gs, "ca", 1) < 0.99999)
    pa_transparent(c, object, "opacity");
  pa_entry(c, &gs, "SMask", &v);
  if (v.kind != NPDF_VALUE_UNDEFINED && !pa_is_name(&v, "None")) {
    pa_transparent(c, object, "soft mask");
    npdf_value group;
    pa_entry(c, &v, "G", &group);
    if (group.kind == NPDF_VALUE_STREAM && pa_first(c, group.object_number))
      pa_content(c, &group, group.object_number, resources, depth + 1);
    npdf_value_destroy(&group);
  }
  npdf_value_destroy(&v);
  pa_blend_mode(c, &gs, object);
  npdf_value_destroy(&gs);
}

static void pa_group(pa_check *c, const npdf_value *v, uint32_t object,
                     const npdf_value *_Nullable resources) {
  npdf_value group;
  pa_entry(c, v, "Group", &group);
  if (pa_entry_is(c, &group, "S", "Transparency")) {
    pa_transparent(c, object, "transparency group");
    pa_color_space(c, resources, pa_get(&group, "CS"), 0);
  }
  npdf_value_destroy(&group);
}

static void pa_image(pa_check *c, const npdf_value *image, uint32_t object,
                     const npdf_value *_Nullable resources, int is_inline, int is_mask,
                     int depth) {
  npdf_value owned;
  npdf_value_init(&owned);
  if (!image || !npdf_value_copy(&owned, image)) {
    npdf_value_destroy(&owned);
    return;
  }
  const npdf_value *cur = &owned;
  const npdf_value *cur_resources = resources;
  uint32_t cur_object = object;
  int cur_inline = is_inline, cur_mask = is_mask, cur_depth = depth;
  for (;;) {
    if (cur_depth > PA_MAX_DEPTH) break;
    if (pa_get(cur, "Alternates")) pa_issue(c, NPDF_PDFA_IMAGE, cur_object, "alternate images");
    if (pa_get(cur, "OPI")) pa_issue(c, NPDF_PDFA_IMAGE, cur_object, "OPI information");
    if (pa_entry_true(c, cur, "Interpolate"))
      pa_issue(c, NPDF_PDFA_IMAGE, cur_object, "Interpolate is true");
    npdf_value v;
    pa_entry(c, cur, "Intent", &v);
    const char *_Nullable __null_terminated intent = npdf_value_name(&v);
    if (v.kind == NPDF_VALUE_NAME && intent && !pa_listed(kIntents, intent))
      pa_issue_name(c, NPDF_PDFA_IMAGE, cur_object, "rendering intent ", intent);
    npdf_value_destroy(&v);
    if (!cur_mask && !pa_entry_true(c, cur, "ImageMask"))
      pa_color_space(c, cur_resources, pa_get(cur, "ColorSpace"), cur_depth + 1);
    if (cur_inline) {
      if (c->part == 4 &&
          pa_entry_number(c, cur, "Length", -1) != (double)npdf_value_stream_size(cur))
        pa_issue(c, NPDF_PDFA_IMAGE, cur_object, "inline image without its length");
      break;
    }
    npdf_value smask;
    pa_entry(c, cur, "SMask", &smask);
    int recurse = smask.kind == NPDF_VALUE_STREAM && cur_depth < PA_MAX_DEPTH &&
                  pa_first(c, smask.object_number);
    if (smask.kind != NPDF_VALUE_UNDEFINED && !pa_is_name(&smask, "None")) {
      pa_transparent(c, cur_object, "image with a soft mask");
    }
    if (recurse) {
      uint32_t next_obj = smask.object_number;
      npdf_value_destroy(&owned);
      npdf_value_move(&owned, &smask);
      cur = &owned;
      cur_resources = NULL;
      cur_object = next_obj;
      cur_inline = 0;
      cur_mask = 1;
      cur_depth++;
      if (pa_entry_number(c, cur, "SMaskInData", 0) != 0)
        pa_transparent(c, cur_object, "image with a soft mask");
      continue;
    }
    npdf_value_destroy(&smask);
    if (pa_entry_number(c, cur, "SMaskInData", 0) != 0)
      pa_transparent(c, cur_object, "image with a soft mask");
    break;
  }
  npdf_value_destroy(&owned);
}

static void pa_xobject(pa_check *c, const npdf_value *_Nullable ref,
                       const npdf_value *_Nullable resources, int depth) {
  npdf_value xo;
  pa_copy(c, ref, &xo);
  uint32_t object = xo.object_number;
  if (xo.kind == NPDF_VALUE_STREAM) {
    /* Transparency counts on every page that uses it. */
    int first = pa_first(c, object);
    if (!first && pa_get(&xo, "Group")) pa_group(c, &xo, object, resources);
    if (!first && pa_get(&xo, "SMask")) c->transparency = 1;
    if (first && pa_entry_is(c, &xo, "Subtype", "Image")) {
      pa_image(c, &xo, object, resources, 0, 0, depth);
    } else if (first && pa_entry_is(c, &xo, "Subtype", "Form")) {
      if (pa_get(&xo, "OPI")) pa_issue(c, NPDF_PDFA_XOBJECT, object, "OPI information");
      if (pa_get(&xo, "PS") || pa_entry_is(c, &xo, "Subtype2", "PS"))
        pa_issue(c, NPDF_PDFA_XOBJECT, object, "PostScript");
      if (pa_get(&xo, "Ref")) pa_issue(c, NPDF_PDFA_XOBJECT, object, "reference to another file");
      pa_group(c, &xo, object, resources);
      pa_content(c, &xo, object, resources, depth + 1);
    } else if (first && pa_entry_is(c, &xo, "Subtype", "PS")) {
      pa_issue(c, NPDF_PDFA_XOBJECT, object, "PostScript");
    }
  }
  npdf_value_destroy(&xo);
}

static void pa_pattern(pa_check *c, const npdf_value *_Nullable ref,
                       const npdf_value *_Nullable resources, int depth) {
  npdf_value pattern;
  pa_copy(c, ref, &pattern);
  if (pa_first(c, pattern.object_number)) {
    if (pattern.kind == NPDF_VALUE_STREAM) {
      pa_content(c, &pattern, pattern.object_number, resources, depth + 1);
    } else if (pattern.kind == NPDF_VALUE_DICT) {
      npdf_value shading;
      pa_entry(c, &pattern, "Shading", &shading);
      pa_color_space(c, resources, pa_get(&shading, "ColorSpace"), depth + 1);
      npdf_value_destroy(&shading);
      if (pa_get(&pattern, "ExtGState"))
        pa_graphics_state(c, pa_get(&pattern, "ExtGState"), resources, depth + 1);
    }
  }
  npdf_value_destroy(&pattern);
}

/* ---- content ---- */

static const char kOperators[] =
    " b B b* B* BDC BI BMC BT BX c cm CS cs d d0 d1 Do DP EI EMC ET EX f F f* G g gs h i ID j J "
    "K k l m M MP n q Q re RG rg ri s S SC sc SCN scn sh T* Tc Td TD Tf Tj TJ TL Tm Tr Ts Tw Tz v "
    "w W W* y ' \" ";

#define PA_STACK 32
typedef struct {
  char font[64];
  int hidden; /* text rendering mode 3 */
} pa_text;

static void pa_copy_name(char *__counted_by(64) out, const char *__counted_by(64) name) {
  for (int i = 0; i < 64; ++i) out[i] = name[i];
}

static void pa_operator_text(const npdf_content_token *t, char *__counted_by(8) out) {
  out[0] = 0;
  if (!t->op) return;
  if (t->op_len >= 7) {
    snprintf(out, 8, "%s", "unknown");
    return;
  }
  const char *__bidi_indexable op = __null_terminated_to_indexable(t->op);
  size_t n = t->op_len;
  const size_t avail = strlen(t->op);
  if (n > avail) n = avail;
  for (size_t i = 0; i < n; ++i) out[i] = op[i];
  out[n] = 0;
}

/* 1 the first time for a kind of resource and its name. */
static int pa_once(npdf_imap *done, int kind, const char *__null_terminated _Noescape name) {
  uint64_t hash = 14695981039346656037u ^ (uint64_t)kind;
  for (; *name; ++name) hash = (hash ^ (uint8_t)*name) * 1099511628211u;
  if (npdf_imap_contains(done, hash)) return 0;
  npdf_imap_set(done, hash, 1, 0);
  return 1;
}

static void pa_run(pa_check *c, const uint8_t *__counted_by(size) data, size_t size,
                   const npdf_value *_Nullable resources, uint32_t object, int depth) {
  npdf_parser p;
  npdf_parser_init(&p, data, size);
  pa_text *_Owned _Nullable stack = (pa_text *)calloc(PA_STACK, sizeof(*stack));
  if (!stack) return;
  int level = 0;
  npdf_imap done = {0}; /* resources checked, each once per stream */
  char name[64] = {0};
  double number = 0;
  for (;;) {
    npdf_content_token t = {0};
    if (!npdf_content_next(&p, &t) || t.kind == NPDF_CTOK_EOF) {
      npdf_content_token_destroy(&t);
      break;
    }
    if (t.kind == NPDF_CTOK_NAME) {
      snprintf(name, sizeof(name), "%s", t.name ? t.name : "");
    } else if (t.kind == NPDF_CTOK_NUMBER) {
      number = t.number;
      if (t.is_integer && (t.integer > 2147483647 || t.integer < -2147483648LL))
        pa_issue(c, NPDF_PDFA_LIMIT, object, "integer too large");
      if (c->part == 1 && !t.is_integer && (number > 32767 || number < -32767))
        pa_issue(c, NPDF_PDFA_LIMIT, object, "real number too large");
    } else if (t.kind == NPDF_CTOK_STRING) {
      if (t.str_len > (c->part == 1 ? 65535u : 32767u))
        pa_issue(c, NPDF_PDFA_LIMIT, object, "string too long");
    } else if (t.kind == NPDF_CTOK_OPERATOR) {
      char op[8] = {0};
      pa_operator_text(&t, op);
      pa_text *now = &stack[level < PA_STACK ? level : PA_STACK - 1];
      if (strcmp(op, "true") == 0 || strcmp(op, "false") == 0 || strcmp(op, "null") == 0) {
        /* an operand */
      } else if (!pa_listed(kOperators, op)) {
        pa_issue_name(c, NPDF_PDFA_OPERATOR, object, "operator ", op);
      } else if (strcmp(op, "q") == 0) {
        ++level;
        if (level < PA_STACK) stack[level] = *now;
        if (level == 29) pa_issue(c, NPDF_PDFA_LIMIT, object, "q nested more than 28 deep");
      } else if (strcmp(op, "Q") == 0) {
        if (level > 0) --level;
      } else if (strcmp(op, "Tf") == 0) {
        pa_copy_name(now->font, name);
      } else if (strcmp(op, "Tr") == 0) {
        now->hidden = number == 3;
      } else if (pa_listed(" Tj TJ ' \" ", op)) {
        char key[64];
        pa_copy_name(key, now->font);
        if (!now->hidden && key[0] && pa_once(&done, 1, key)) {
          npdf_value font;
          pa_resource(resources, "Font", key, &font);
          pa_font(c, &font, depth);
          npdf_value_destroy(&font);
        }
      } else if (strcmp(op, "g") == 0 || strcmp(op, "G") == 0) {
        if (pa_once(&done, 2, "")) pa_use_device(c, resources, 1, 0);
      } else if (strcmp(op, "rg") == 0 || strcmp(op, "RG") == 0) {
        if (pa_once(&done, 3, "")) pa_use_device(c, resources, 3, 0);
      } else if (strcmp(op, "k") == 0 || strcmp(op, "K") == 0) {
        if (pa_once(&done, 4, "")) pa_use_device(c, resources, 4, 0);
      } else if (strcmp(op, "cs") == 0 || strcmp(op, "CS") == 0) {
        if (pa_once(&done, 5, name)) pa_color_name(c, resources, name, 0);
      } else if (strcmp(op, "ri") == 0) {
        if (!pa_listed(kIntents, name))
          pa_issue_name(c, NPDF_PDFA_GRAPHICS_STATE, object, "rendering intent ", name);
      } else if (strcmp(op, "gs") == 0) {
        if (pa_once(&done, 6, name)) {
          npdf_value v;
          pa_resource(resources, "ExtGState", name, &v);
          pa_graphics_state(c, &v, resources, depth);
          npdf_value_destroy(&v);
        }
      } else if (strcmp(op, "Do") == 0) {
        if (pa_once(&done, 7, name)) {
          npdf_value v;
          pa_resource(resources, "XObject", name, &v);
          pa_xobject(c, &v, resources, depth);
          npdf_value_destroy(&v);
        }
      } else if (strcmp(op, "sh") == 0) {
        if (pa_once(&done, 8, name)) {
          npdf_value v, shading;
          pa_resource(resources, "Shading", name, &v);
          pa_copy(c, &v, &shading);
          pa_color_space(c, resources, pa_get(&shading, "ColorSpace"), 0);
          npdf_value_destroy(&shading);
          npdf_value_destroy(&v);
        }
      } else if (strcmp(op, "scn") == 0 || strcmp(op, "SCN") == 0) {
        if (name[0] && pa_once(&done, 9, name)) {
          npdf_value v;
          pa_resource(resources, "Pattern", name, &v);
          pa_pattern(c, &v, resources, depth);
          npdf_value_destroy(&v);
        }
      } else if (strcmp(op, "BI") == 0) {
        npdf_value image, filter;
        if (npdf_content_inline_image(&p, &image)) {
          pa_image(c, &image, object, resources, 1, 0, depth);
          pa_entry(c, &image, "Filter", &filter);
          int lzw = pa_is_name(&filter, "LZWDecode");
          for (size_t i = 0; filter.kind == NPDF_VALUE_ARRAY && i < npdf_value_array_length(&filter);
               ++i)
            lzw = lzw || pa_is_name(npdf_value_array_get_const(&filter, i), "LZWDecode");
          if (lzw) pa_issue(c, NPDF_PDFA_FILTER, object, "LZWDecode");
          npdf_value_destroy(&filter);
        }
        npdf_value_destroy(&image);
      }
      name[0] = 0;
    }
    npdf_content_token_destroy(&t);
  }
  npdf_imap_destroy(&done);
  free(stack);
}

/* A form, pattern or glyph, with its own resources or else those given. */
static void pa_content(pa_check *c, const npdf_value *stream, uint32_t object,
                       const npdf_value *_Nullable resources, int depth) {
  if (depth > PA_MAX_DEPTH) return;
  npdf_decoded_stream d = {0};
  int ok = 0;
  ok = npdf_document_decode_stream(pa_doc(c), stream, object, 0, &d);
  if (ok && d.data && d.size) {
    npdf_value own;
    pa_resources(c, stream, &own);
    if (own.kind == NPDF_VALUE_DICT)
      pa_run(c, npdf_bytes_view(d.data, d.size), d.size, &own, object, depth);
    else
      pa_run(c, npdf_bytes_view(d.data, d.size), d.size, resources, object, depth);
    npdf_value_destroy(&own);
  }
  npdf_decoded_stream_destroy(&d);
}

/* ---- annotations and pages ---- */

static int pa_empty_rect(pa_check *c, const npdf_value *annot) {
  npdf_value rect;
  pa_entry(c, annot, "Rect", &rect);
  double r[4] = {0, 0, 0, 0};
  for (size_t i = 0; i < 4 && rect.kind == NPDF_VALUE_ARRAY; ++i) {
    const npdf_value *v = npdf_value_array_get_const(&rect, i);
    if (v && v->kind == NPDF_VALUE_NUMBER) r[i] = npdf_value_as_real(v);
  }
  npdf_value_destroy(&rect);
  return r[0] == r[2] && r[1] == r[3];
}

static void pa_appearance(pa_check *c, const npdf_value *annot, uint32_t object,
                          const char *__null_terminated _Noescape subtype, int depth) {
  npdf_value ap, normal;
  pa_entry(c, annot, "AP", &ap);
  if (ap.kind != NPDF_VALUE_DICT) {
    int empty = pa_empty_rect(c, annot);
    if (c->part == 1 ? strcmp(subtype, "Widget") == 0
                     : !empty && !pa_listed(c->part == 4 ? " Popup Link Projection " : " Popup Link ",
                                             subtype))
      pa_issue(c, NPDF_PDFA_APPEARANCE, object, "no appearance");
    npdf_value_destroy(&ap);
    return;
  }
  if (pa_get(&ap, "R") || pa_get(&ap, "D"))
    pa_issue(c, NPDF_PDFA_APPEARANCE, object, "appearance other than the normal one");
  pa_entry(c, &ap, "N", &normal);
  npdf_value type;
  pa_entry(c, annot, "FT", &type);
  if (type.kind == NPDF_VALUE_UNDEFINED) {
    npdf_value parent;
    pa_entry(c, annot, "Parent", &parent);
    npdf_value_destroy(&type);
    pa_entry(c, &parent, "FT", &type);
    npdf_value_destroy(&parent);
  }
  int button = strcmp(subtype, "Widget") == 0 && pa_is_name(&type, "Btn");
  npdf_value_destroy(&type);
  if (normal.kind == NPDF_VALUE_STREAM) {
    if (button) pa_issue(c, NPDF_PDFA_APPEARANCE, object, "button without separate states");
    pa_group(c, &normal, normal.object_number, NULL);
    if (pa_first(c, normal.object_number))
      pa_content(c, &normal, normal.object_number, NULL, depth + 1);
  } else if (normal.kind == NPDF_VALUE_DICT) {
    if (!button) pa_issue(c, NPDF_PDFA_APPEARANCE, object, "normal appearance is no stream");
    const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(&normal);
    for (size_t i = 0; e && i < npdf_value_dict_length(&normal); ++i) {
      npdf_value state;
      pa_copy(c, &e[i].value, &state);
      if (state.kind == NPDF_VALUE_STREAM && pa_first(c, state.object_number))
        pa_content(c, &state, state.object_number, NULL, depth + 1);
      npdf_value_destroy(&state);
    }
  } else {
    pa_issue(c, NPDF_PDFA_APPEARANCE, object, "no normal appearance");
  }
  npdf_value_destroy(&normal);
  npdf_value_destroy(&ap);
}

static void pa_annotation(pa_check *c, const npdf_value *annot, uint32_t object) {
  char subtype[64];
  pa_entry_name(c, annot, "Subtype", subtype);
  int allowed = pa_listed(
      " Text Link FreeText Line Square Circle Highlight Underline Squiggly StrikeOut Stamp Ink "
      "Popup Widget PrinterMark TrapNet ",
      subtype);
  if (c->part > 1)
    allowed = allowed || pa_listed(" Polygon PolyLine Caret Watermark Redact ", subtype);
  if ((c->part > 1 && c->part < 4) || c->level == 'F')
    allowed = allowed || strcmp(subtype, "FileAttachment") == 0;
  if (c->part == 4) allowed = allowed || strcmp(subtype, "Projection") == 0;
  if (c->level == 'E') allowed = allowed || pa_listed(" 3D RichMedia ", subtype);
  if (!allowed) pa_issue_name(c, NPDF_PDFA_ANNOTATION, object, "type ", subtype);
  double f = pa_entry_number(c, annot, "F", -1);
  uint32_t flags = f >= 0 && f < 4294967296.0 ? (uint32_t)f : 0;
  if (f < 0) {
    if (c->part > 1 && strcmp(subtype, "Popup") != 0 &&
        !(c->part == 4 && pa_empty_rect(c, annot)))
      pa_issue(c, NPDF_PDFA_ANNOTATION, object, "flags missing");
  } else {
    /* Invisible, Hidden and NoView must be off, Print on; later ToggleNoView off. */
    uint32_t off = 1u | 2u | 32u | (c->part > 1 ? 256u : 0u);
    if (flags & off || !(flags & 4u))
      pa_issue(c, NPDF_PDFA_ANNOTATION, object, "hidden or not printed");
    if (c->part > 1 && c->part < 4 && strcmp(subtype, "Text") == 0 && (flags & 24u) != 24u)
      pa_issue(c, NPDF_PDFA_ANNOTATION, object, "note without NoZoom and NoRotate");
  }
  double opacity = pa_entry_number(c, annot, "CA", 1);
  if (opacity != 1) {
    c->transparency = 1;
    if (c->part == 1) pa_issue(c, NPDF_PDFA_ANNOTATION, object, "opacity");
  }
  if (c->part == 1 && (pa_get(annot, "C") || pa_get(annot, "IC")) && c->intent_parts != 3)
    pa_issue(c, NPDF_PDFA_DEVICE_COLOR, object, "annotation color without an RGB output intent");
  if (strcmp(subtype, "Widget") == 0 && pa_get(annot, "A"))
    pa_issue(c, NPDF_PDFA_FORM, object, "field with an action");
  pa_appearance(c, annot, object, subtype, 0);
}

static void pa_page_box(pa_check *c, const npdf_value *page, const char *__null_terminated key) {
  npdf_value box;
  pa_entry(c, page, key, &box);
  double r[4] = {0, 0, 0, 0};
  int ok = box.kind == NPDF_VALUE_ARRAY && npdf_value_array_length(&box) == 4;
  for (size_t i = 0; ok && i < 4; ++i) {
    const npdf_value *v = npdf_value_array_get_const(&box, i);
    if (v && v->kind == NPDF_VALUE_NUMBER)
      r[i] = npdf_value_as_real(v);
    else
      ok = 0;
  }
  double w = r[2] > r[0] ? r[2] - r[0] : r[0] - r[2];
  double h = r[3] > r[1] ? r[3] - r[1] : r[1] - r[3];
  if (ok && (w < 3 || h < 3 || w > 14400 || h > 14400))
    pa_issue_name(c, NPDF_PDFA_LIMIT, page->object_number, "size of ", key);
  npdf_value_destroy(&box);
}

static void pa_output_intents(pa_check *c, const npdf_value *root);

static void pa_page(pa_check *c, uint32_t index) {
  npdf_value page, resources, annots;
  npdf_value_init(&page);
  int ok = 0;
  ok = npdf_document_get_page(pa_doc(c), index, &page);
  c->page = index;
  c->transparency = 0;
  const int document_intent = c->has_intent, document_parts = c->intent_parts;
  if (ok && page.kind == NPDF_VALUE_DICT) {
    /* A page may have an intent of its own since PDF 2.0. */
    if (c->part == 4 && pa_get(&page, "OutputIntents")) pa_output_intents(c, &page);
    if (c->part > 1 && pa_get(&page, "PresSteps"))
      pa_issue(c, NPDF_PDFA_ACTION, page.object_number, "sub-page navigation");
    pa_resources(c, &page, &resources);
    npdf_decoded_stream d = {0};
    ok = npdf_page_decode_contents(pa_doc(c), &page, &d, NULL);
    if (ok && d.data && d.size)
      pa_run(c, npdf_bytes_view(d.data, d.size), d.size, &resources, page.object_number, 0);
    npdf_decoded_stream_destroy(&d);
    if (c->part > 1) {
      static const char *const boxes[] = {"MediaBox", "CropBox", "BleedBox", "TrimBox", "ArtBox"};
      for (int i = 0; i < 5; ++i) pa_page_box(c, &page, boxes[i]);
    }
    pa_entry(c, &page, "Annots", &annots);
    for (size_t i = 0; annots.kind == NPDF_VALUE_ARRAY && i < npdf_value_array_length(&annots);
         ++i) {
      npdf_value annot;
      pa_copy(c, npdf_value_array_get_const(&annots, i), &annot);
      if (annot.kind == NPDF_VALUE_DICT) pa_annotation(c, &annot, annot.object_number);
      npdf_value_destroy(&annot);
    }
    npdf_value_destroy(&annots);
    int used = c->transparency;
    pa_group(c, &page, page.object_number, &resources);
    if (c->part > 1 && used && !c->has_intent) {
      npdf_value group;
      pa_entry(c, &page, "Group", &group);
      if (!pa_get(&group, "CS"))
        pa_issue(c, NPDF_PDFA_TRANSPARENCY, page.object_number,
                 "transparency without a color space to blend in");
      npdf_value_destroy(&group);
    }
    npdf_value_destroy(&resources);
  }
  npdf_value_destroy(&page);
  c->has_intent = document_intent;
  c->intent_parts = document_parts;
  c->page = PA_NO_PAGE;
}

/* ---- every object by itself ---- */

static void pa_action(pa_check *c, const npdf_value *_Nullable given, uint32_t object) {
  npdf_value action;
  pa_copy(c, given, &action);
  if (action.kind == NPDF_VALUE_DICT) {
    char type[64], name[64];
    pa_entry_name(c, &action, "S", type);
    pa_entry_name(c, &action, "N", name);
    int allowed = pa_listed(" GoTo GoToR Thread URI Named SubmitForm ", type) ||
                  (c->part > 1 && strcmp(type, "GoToE") == 0) ||
                  (c->part == 4 && pa_listed(" JavaScript RichMediaExecute GoToDp ", type)) ||
                  (c->level == 'E' && pa_listed(" SetOCGState GoTo3DView ", type));
    /* Structure elements have attributes under the same key. */
    if (!allowed && type[0])
      pa_issue_name(c, NPDF_PDFA_ACTION, action.object_number ? action.object_number : object,
                    "action ", type);
    if (strcmp(type, "Named") == 0 && !pa_listed(" NextPage PrevPage FirstPage LastPage ", name))
      pa_issue_name(c, NPDF_PDFA_ACTION, action.object_number ? action.object_number : object,
                    "named action ", name);
  }
  npdf_value_destroy(&action);
}

/* Additional actions: PDF/A-4 allows what a mouse or the focus does to an annotation, and all of
 * form fields. */
static void pa_additional_actions(pa_check *c, const npdf_value *v, uint32_t object) {
  if (c->part < 4) {
    pa_issue(c, NPDF_PDFA_ACTION, object, "additional actions");
    return;
  }
  int field = pa_entry_is(c, v, "Subtype", "Widget") || pa_get(v, "FT") ||
              (pa_get(v, "T") && pa_get(v, "Kids"));
  npdf_value actions;
  pa_entry(c, v, "AA", &actions);
  const npdf_dict_entry *__bidi_indexable e =
      actions.kind == NPDF_VALUE_DICT ? npdf_value_dict_entries(&actions) : NULL;
  for (size_t i = 0; e && i < npdf_value_dict_length(&actions); ++i) {
    const char *_Nullable __null_terminated key = NULL;
    key = e[i].key;
    if (key && !field && !pa_listed(" E X D U Fo Bl ", key))
      pa_issue_name(c, NPDF_PDFA_ACTION, object, "additional action ", key);
    pa_action(c, &e[i].value, object);
  }
  npdf_value_destroy(&actions);
}

static void pa_embedded_file(pa_check *c, const npdf_value *spec, uint32_t object) {
  if (c->part == 1) {
    pa_issue(c, NPDF_PDFA_EMBEDDED_FILE, object, "embedded file");
    return;
  }
  if (!pa_get(spec, "F") || !pa_get(spec, "UF"))
    pa_issue(c, NPDF_PDFA_EMBEDDED_FILE, object, "F or UF missing");
  if (c->part > 2 && !pa_get(spec, "AFRelationship"))
    pa_issue(c, NPDF_PDFA_EMBEDDED_FILE, object, "AFRelationship missing");
  c->attached = 1;
  npdf_value files, file;
  pa_entry(c, spec, "EF", &files);
  pa_entry(c, &files, "F", &file);
  if (c->part > 2 && file.kind == NPDF_VALUE_STREAM && !pa_get(&file, "Subtype"))
    pa_issue(c, NPDF_PDFA_EMBEDDED_FILE, object, "MIME type missing");
  if ((c->part == 2 || (c->part == 4 && !c->level)) && file.kind == NPDF_VALUE_STREAM) {
    /* Must be PDF/A itself; look at its claim. */
    npdf_decoded_stream d = {0};
    npdf_document_out opened = {0};
    int claimed = 0;
    if (npdf_document_decode_stream(pa_doc(c), &file, file.object_number, 0, &d) && d.data && d.size)
      npdf_document_open(npdf_bytes_view(d.data, d.size), d.size, &opened);
    npdf_document *_Owned _Nullable inner = _Take(opened.doc);
    if (inner) {
      npdf_xmp xmp = {0};
      claimed = npdf_document_get_xmp(inner, &xmp) && (xmp.pdfa_part == 1 || xmp.pdfa_part == 2 ||
                                                      (c->part == 4 && xmp.pdfa_part == 4));
      npdf_xmp_destroy(&xmp);
      npdf_document_close(inner);
    }
    npdf_decoded_stream_destroy(&d);
    if (!claimed) pa_issue(c, NPDF_PDFA_EMBEDDED_FILE, object, "file that is not PDF/A");
  }
  npdf_value_destroy(&file);
  npdf_value_destroy(&files);
}

static int pa_language_ok(const npdf_value *v) {
  size_t n = npdf_value_string_size(v), run = 0, parts = 0;
  if (n == 0) return 1;
  int ok = 1;
  const uint8_t *data = npdf_value_string_data(v);
  if (!data) return 1;
  const uint8_t *__bidi_indexable s = npdf_bytes_view(data, n);
  if (n >= 2 && ((s[0] == 0xFE && s[1] == 0xFF) || s[0] == 0xEF)) return 1;
  for (size_t i = 0; i <= n && ok; ++i) {
    if (i == n || s[i] == '-') {
      ok = run >= 1 && run <= 8;
      run = 0;
      ++parts;
    } else {
      int letter = (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z');
      ok = letter || (parts > 0 && s[i] >= '0' && s[i] <= '9');
      ++run;
    }
  }
  return ok;
}

static void pa_filters(pa_check *c, const npdf_value *stream, uint32_t object) {
  npdf_value filter;
  pa_entry(c, stream, "Filter", &filter);
  size_t n = filter.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&filter) : 1;
  for (size_t i = 0; i < n; ++i) {
    npdf_value one;
    if (filter.kind == NPDF_VALUE_ARRAY)
      pa_copy(c, npdf_value_array_get_const(&filter, i), &one);
    else
      pa_copy(c, &filter, &one);
    const char *_Nullable __null_terminated name = npdf_value_name(&one);
    if (one.kind == NPDF_VALUE_NAME && name) {
      int ok = pa_listed(
          " ASCIIHexDecode ASCII85Decode FlateDecode RunLengthDecode CCITTFaxDecode JBIG2Decode "
          "DCTDecode ",
          name);
      if (c->part > 1 && strcmp(name, "JPXDecode") == 0) ok = 1;
      if (c->part > 1 && strcmp(name, "Crypt") == 0) {
        npdf_value parms;
        pa_entry(c, stream, "DecodeParms", &parms);
        ok = !pa_get(&parms, "Name") || pa_entry_is(c, &parms, "Name", "Identity");
        npdf_value_destroy(&parms);
      }
      if (!ok) pa_issue_name(c, NPDF_PDFA_FILTER, object, "filter ", name);
    }
    npdf_value_destroy(&one);
  }
  npdf_value_destroy(&filter);
  if (pa_get(stream, "F") || pa_get(stream, "FFilter") || pa_get(stream, "FDecodeParms"))
    pa_issue(c, NPDF_PDFA_EXTERNAL_STREAM, object, "data in another file");
}

__unsafe static void pa_walk(pa_check *c, const npdf_value *v, uint32_t object, int depth) {
  (void)depth;
  if (!v) return;
  npdf_worklist stack;
  npdf_worklist_init(&stack, (size_t)1 << 20);
  if (!npdf_worklist_push(&stack, (uintptr_t)v)) {
    npdf_worklist_destroy(&stack);
    return;
  }
  while (stack.count) {
    const npdf_value *cur =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&stack));
    if (cur->kind == NPDF_VALUE_NUMBER) {
      if (cur->is_integer && (cur->integer > 2147483647 || cur->integer < -2147483648LL))
        pa_issue(c, NPDF_PDFA_LIMIT, object, "integer too large");
      double real = cur->is_integer ? 0 : npdf_value_as_real(cur);
      if (c->part == 1 && (real > 32767 || real < -32767))
        pa_issue(c, NPDF_PDFA_LIMIT, object, "real number too large");
    } else if (cur->kind == NPDF_VALUE_STRING) {
      if (npdf_value_string_size(cur) > (c->part == 1 ? 65535u : 32767u))
        pa_issue(c, NPDF_PDFA_LIMIT, object, "string too long");
    } else if (cur->kind == NPDF_VALUE_NAME) {
      const char *_Nullable __null_terminated name = npdf_value_name(cur);
      if (name && strlen(name) > 127) pa_issue(c, NPDF_PDFA_LIMIT, object, "name too long");
    } else if (cur->kind == NPDF_VALUE_ARRAY) {
      size_t n = npdf_value_array_length(cur);
      if (c->part == 1 && n > 8191) pa_issue(c, NPDF_PDFA_LIMIT, object, "array too long");
      for (size_t i = n; i > 0; --i) {
        const npdf_value *item = npdf_value_array_get_const(cur, i - 1);
        if (item) (void)npdf_worklist_push(&stack, (uintptr_t)item);
      }
    } else if (cur->kind == NPDF_VALUE_STREAM) {
      pa_filters(c, cur, object);
      if (c->part == 1 &&
          (pa_entry_is(c, cur, "Type", "XRef") || pa_entry_is(c, cur, "Type", "ObjStm")))
        pa_issue(c, NPDF_PDFA_XREF_STREAM, object, "cross-reference or object stream");
      if (pa_entry_is(c, cur, "Subtype", "PS") && pa_entry_is(c, cur, "Type", "XObject"))
        pa_issue(c, NPDF_PDFA_XOBJECT, object, "PostScript");
      const npdf_value *d = npdf_value_stream_dict_const(cur);
      if (d) (void)npdf_worklist_push(&stack, (uintptr_t)d);
    } else if (cur->kind == NPDF_VALUE_DICT) {
      size_t n = npdf_value_dict_length(cur);
      if (c->part == 1 && n > 4095) pa_issue(c, NPDF_PDFA_LIMIT, object, "dictionary too large");
      pa_action(c, npdf_value_dict_get_const(cur, "A"), object);
      if (npdf_value_dict_get_const(cur, "Next") && npdf_value_dict_get_const(cur, "S"))
        pa_action(c, npdf_value_dict_get_const(cur, "Next"), object);
      pa_action(c, npdf_value_dict_get_const(cur, "OpenAction"), object);
      if (npdf_value_dict_get_const(cur, "AA")) pa_additional_actions(c, cur, object);
      if (npdf_value_dict_get_const(cur, "AF")) c->associated = 1;
      if (npdf_value_dict_get_const(cur, "EF")) pa_embedded_file(c, cur, object);
      const npdf_value *lang = npdf_value_dict_get_const(cur, "Lang");
      if (c->level == 'A' && lang && lang->kind == NPDF_VALUE_STRING && !pa_language_ok(lang))
        pa_issue(c, NPDF_PDFA_LANGUAGE, object, "language");
      const npdf_dict_entry *__bidi_indexable e = npdf_value_dict_entries(cur);
      for (size_t i = n; e && i > 0; --i) {
        const char *_Nullable __null_terminated key = NULL;
        key = e[i - 1].key;
        if (key && strlen(key) > 127) pa_issue(c, NPDF_PDFA_LIMIT, object, "name too long");
        (void)npdf_worklist_push(&stack, (uintptr_t)&e[i - 1].value);
      }
    }
  }
  npdf_worklist_destroy(&stack);
}

/* ---- the document ---- */

static void pa_file(pa_check *c, const uint8_t *__counted_by(size) d, size_t size) {
  int ok = size >= 9 && npdf_memcmp_bytes(d, "%PDF-", 5) == 0 && d[6] == '.' &&
           (d[8] == '\r' || d[8] == '\n');
  /* PDF/A-1 leaves the version number open. */
  if (c->part == 1)
    ok = ok && d[5] >= '0' && d[5] <= '9' && d[7] >= '0' && d[7] <= '9';
  else if (c->part == 4)
    ok = ok && d[5] == '2' && d[7] >= '0' && d[7] <= '9';
  else
    ok = ok && d[5] == '1' && d[7] >= '0' && d[7] <= '7';
  if (!ok) {
    if (c->part == 4)
      pa_issue(c, NPDF_PDFA_FILE_HEADER, 0, "no %PDF-2.x header at the start");
    else
      pa_issue(c, NPDF_PDFA_FILE_HEADER, 0, "no %PDF-1.x header at the start");
  }
  if (ok) {
    size_t i = 9;
    if (d[8] == '\r' && i < size && d[i] == '\n') ++i;
    int binary = i < size && d[i] == '%';
    for (size_t k = 1; k <= 4; ++k) binary = binary && i + k < size && d[i + k] > 127;
    if (!binary) pa_issue(c, NPDF_PDFA_FILE_HEADER, 0, "no binary comment after the header");
  }
  size_t end = size;
  if (end && d[end - 1] == '\n') --end;
  if (end && d[end - 1] == '\r') --end;
  if (end < 5 || npdf_memcmp_bytes(d + end - 5, "%%EOF", 5) != 0)
    pa_issue(c, NPDF_PDFA_FILE_TRAILER, 0, "data after the end of the file");
  int has_id = 0, encrypted = 0, damaged = 0;
  {
    const npdf_value *trailer = npdf_document_trailer(pa_doc(c));
    has_id = trailer && pa_get(trailer, "ID") != NULL;
    if (c->part == 1 && trailer && pa_is_name(pa_get(trailer, "Type"), "XRef"))
      pa_issue(c, NPDF_PDFA_XREF_STREAM, 0, "cross-reference stream");
    encrypted = npdf_document_has_encryption(pa_doc(c));
    damaged = npdf_document_is_repaired(pa_doc(c));
  }
  if (!has_id) pa_issue(c, NPDF_PDFA_FILE_TRAILER, 0, "ID missing");
  if (damaged)
    pa_issue(c, NPDF_PDFA_FILE_TRAILER, 0, "damaged cross-reference data");
  if (encrypted) pa_issue(c, NPDF_PDFA_ENCRYPTED, 0, "encrypted");
}

static void pa_output_intents(pa_check *c, const npdf_value *root) {
  npdf_value intents;
  pa_entry(c, root, "OutputIntents", &intents);
  uint32_t first_profile = 0;
  int own = 0; /* PDF/A intents here */
  for (size_t i = 0; intents.kind == NPDF_VALUE_ARRAY && i < npdf_value_array_length(&intents);
       ++i) {
    npdf_value intent, profile;
    pa_copy(c, npdf_value_array_get_const(&intents, i), &intent);
    pa_entry(c, &intent, "DestOutputProfile", &profile);
    if (pa_get(&intent, "DestOutputProfileRef") && c->part > 1)
      pa_issue(c, NPDF_PDFA_OUTPUT_INTENT, intent.object_number, "profile in another file");
    if (profile.kind == NPDF_VALUE_STREAM) {
      if (first_profile && first_profile != profile.object_number)
        pa_issue(c, NPDF_PDFA_OUTPUT_INTENT, intent.object_number, "different profiles");
      first_profile = profile.object_number;
    }
    if (pa_entry_is(c, &intent, "S", "GTS_PDFA1")) {
      if (++own > 1 && c->part == 4)
        pa_issue(c, NPDF_PDFA_OUTPUT_INTENT, intent.object_number, "more than one PDF/A intent");
      char device_class[5] = {0};
      int major = 0;
      if (profile.kind == NPDF_VALUE_STREAM) {
        int parts = pa_profile(c, &profile, profile.object_number, &major, device_class);
        if (!parts || !pa_listed(" prtr mntr ", device_class) || major > (c->part == 1 ? 2 : 4) ||
            pa_entry_number(c, &profile, "N", 0) != parts)
          pa_issue(c, NPDF_PDFA_OUTPUT_INTENT, intent.object_number, "profile not usable");
        c->intent_parts = parts;
        c->has_intent = 1;
      } else if (!pa_get(&intent, "OutputConditionIdentifier")) {
        pa_issue(c, NPDF_PDFA_OUTPUT_INTENT, intent.object_number, "no profile");
      }
    }
    npdf_value_destroy(&profile);
    npdf_value_destroy(&intent);
  }
  npdf_value_destroy(&intents);
}

/* Compare an information entry with its XMP property. */
static void pa_info_entry(pa_check *c, const npdf_value *info, const char *__null_terminated key,
                          const char *_Nullable __null_terminated _Noescape xmp, int is_date) {
  const npdf_value *v = pa_get(info, key);
  if (!v || v->kind != NPDF_VALUE_STRING) return;
  int same = 0;
  size_t n = npdf_value_string_size(v);
  if (!n) return;
  char *_Nullable _Owned __null_terminated text = NULL;
  const uint8_t *s = npdf_value_string_data(v);
  if (s) text = npdf_pdf_string(npdf_bytes_view(s, n), n);
  if (text && xmp) {
    if (is_date) {
      /* Same digits up to where the shorter one ends. */
      char a[15] = {0}, b[15] = {0};
      size_t na = 0, nb = 0;
      for (const char *__null_terminated p = text; *p && na < 14; ++p) {
        if (*p >= '0' && *p <= '9') a[na++] = *p;
        if (*p == '+' || *p == '-' || *p == 'Z') break;
      }
      size_t at = 0;
      for (const char *__null_terminated p = xmp; *p && nb < 14 && at < 19; ++p, ++at)
        if (*p >= '0' && *p <= '9') b[nb++] = *p;
      size_t m = na < nb ? na : nb;
      same = m >= 4 && npdf_memcmp_bytes(a, b, m) == 0;
    } else {
      same = strcmp(text, xmp) == 0;
    }
  } else if (text && !text[0]) {
    same = 1;
  }
  free(text);
  if (!same) pa_issue_name(c, NPDF_PDFA_INFO_MISMATCH, info->object_number, "entry ", key);
}

#define PA_NS_EXT "http://www.aiim.org/pdfa/ns/"
#define PA_NS_RDF "http://www.w3.org/1999/02/22-rdf-syntax-ns#"

/* The properties PDF/A knows without a description, three strings each: the
 * schema's namespace, the properties of XMP 2004 for part 1, and those added
 * by XMP 2005 for the other parts. */
static const char *const kSchemas[] = {
    "http://purl.org/dc/elements/1.1/",
     " contributor coverage creator date description format identifier language publisher "
     "relation rights source subject title type ",
     " ",
    "http://ns.adobe.com/xap/1.0/",
     " Advisory BaseURL CreateDate CreatorTool Identifier MetadataDate ModifyDate Nickname "
     "Thumbnails ",
     " Label Rating ",
    "http://ns.adobe.com/xap/1.0/rights/", " Certificate Marked Owner UsageTerms WebStatement ",
     " ",
    "http://ns.adobe.com/xap/1.0/mm/",
     " DerivedFrom DocumentID History InstanceID ManagedFrom Manager ManageTo ManageUI "
     "ManagerVariant RenditionClass RenditionParams VersionID Versions LastURL RenditionOf "
     "SaveID ",
     " ",
    "http://ns.adobe.com/xap/1.0/bj/", " JobRef ", " ",
    "http://ns.adobe.com/xap/1.0/t/pg/", " MaxPageSize NPages ", " Fonts Colorants PlateNames ",
    "http://ns.adobe.com/pdf/1.3/", " Keywords PDFVersion Producer ", " ",
    "http://ns.adobe.com/photoshop/1.0/",
     " AuthorsPosition CaptionWriter Category City Country Credit DateCreated Headline "
     "Instructions Source State SupplementalCategories TransmissionReference Urgency ",
     " ",
    "http://ns.adobe.com/tiff/1.0/",
     " ImageWidth ImageLength BitsPerSample Compression PhotometricInterpretation Orientation "
     "SamplesPerPixel PlanarConfiguration YCbCrSubSampling YCbCrPositioning XResolution "
     "YResolution ResolutionUnit TransferFunction WhitePoint PrimaryChromaticities "
     "YCbCrCoefficients ReferenceBlackWhite DateTime ImageDescription Make Model Software Artist "
     "Copyright ",
     " ",
    "http://ns.adobe.com/exif/1.0/",
     " ExifVersion FlashpixVersion ColorSpace ComponentsConfiguration CompressedBitsPerPixel "
     "PixelXDimension PixelYDimension MakerNote UserComment RelatedSoundFile DateTimeOriginal "
     "DateTimeDigitized ExposureTime FNumber ExposureProgram SpectralSensitivity ISOSpeedRatings "
     "OECF ShutterSpeedValue ApertureValue BrightnessValue ExposureBiasValue MaxApertureValue "
     "SubjectDistance MeteringMode LightSource Flash FocalLength SubjectArea FlashEnergy "
     "SpatialFrequencyResponse FocalPlaneXResolution FocalPlaneYResolution "
     "FocalPlaneResolutionUnit SubjectLocation ExposureIndex SensingMethod FileSource SceneType "
     "CFAPattern CustomRendered ExposureMode WhiteBalance DigitalZoomRatio "
     "FocalLengthIn35mmFilm SceneCaptureType GainControl Contrast Saturation Sharpness "
     "DeviceSettingDescription SubjectDistanceRange ImageUniqueID GPSVersionID GPSLatitude "
     "GPSLongitude GPSAltitudeRef GPSAltitude GPSTimeStamp GPSSatellites GPSStatus "
     "GPSMeasureMode GPSDOP GPSSpeedRef GPSSpeed GPSTrackRef GPSTrack GPSImgDirectionRef "
     "GPSImgDirection GPSMapDatum GPSDestLatitude GPSDestLongitude GPSDestBearingRef "
     "GPSDestBearing GPSDestDistanceRef GPSDestDistance GPSProcessingMethod GPSAreaInformation "
     "GPSDifferential ",
     " ",
    "http://ns.adobe.com/exif/1.0/aux/", " ", " Lens SerialNumber ",
    "http://ns.adobe.com/camera-raw-settings/1.0/", " ",
     " AutoBrightness AutoContrast AutoExposure AutoShadows BlueHue BlueSaturation Brightness "
     "CameraProfile ChromaticAberrationB ChromaticAberrationR ColorNoiseReduction Contrast "
     "CropTop CropLeft CropBottom CropRight CropAngle CropWidth CropHeight CropUnits Exposure "
     "GreenHue GreenSaturation HasCrop HasSettings LuminanceSmoothing RawFileName RedHue "
     "RedSaturation Saturation Shadows ShadowTint Sharpness Temperature Tint ToneCurve "
     "ToneCurveName Version VignetteAmount VignetteMidpoint WhiteBalance ",
    "http://ns.adobe.com/xmp/1.0/DynamicMedia/", " ",
     " absPeakAudioFilePath album altTapeName altTimecode artist audioChannelType "
     "audioCompressor audioModDate audioSampleRate audioSampleType beatSpliceParams composer "
     "contributedMedia copyright duration engineer fileDataRate genre instrument introTime key "
     "logComment loop markers metadataModDate numberOfBeats outCue projectRef pullDown "
     "relativePeakAudioFilePath relativeTimestamp releaseDate resampleParams scaleType scene "
     "shotDate shotLocation shotName speakerPlacement startTimecode stretchMode tapeName tempo "
     "timeScaleParams timeSignature trackNumber Tracks videoAlphaMode "
     "videoAlphaPremultipleColor videoAlphaUnityIsTransparent videoColorSpace videoCompressor "
     "videoFieldOrder videoFrameRate videoFrameSize videoModDate videoPixelAspectRatio "
     "videoPixelDepth ",
    PA_NS_EXT "id/", " part conformance amd ", " corr ",
    PA_NS_EXT "extension/", " schemas ", " ",
};

/* Whether an extension schema in the packet describes the property. */
static int pa_described(const npdf_xml *xml, const char *__null_terminated _Noescape ns,
                        const char *__null_terminated _Noescape name) {
  for (uint32_t i = 0; i < xml->count; ++i) {
    if (!npdf_xml_is(xml, i, PA_NS_EXT "property#", "name") ||
        strcmp(npdf_xml_text(xml, npdf_xml_at(xml, i).text), name) != 0)
      continue;
    for (uint32_t up = npdf_xml_at(xml, i).parent; up != NPDF_XML_NONE;
         up = npdf_xml_at(xml, up).parent) {
      uint32_t uri = npdf_xml_find(xml, up, PA_NS_EXT "schema#", "namespaceURI");
      if (uri != NPDF_XML_NONE && strcmp(npdf_xml_text(xml, npdf_xml_at(xml, uri).text), ns) == 0)
        return 1;
    }
  }
  return 0;
}

/* The entries each part of an extension schema must have: its namespace, an
 * entry that shows it is one, and the others. */
static const char *const kExtension[] = {
    PA_NS_EXT "schema#",   "namespaceURI", " schema prefix ",
    PA_NS_EXT "schema#",   "property",     " schema prefix namespaceURI ",
    PA_NS_EXT "property#", "name",         " valueType category description ",
    PA_NS_EXT "property#", "valueType",    " name category description ",
    PA_NS_EXT "type#",     "type",         " namespaceURI prefix description ",
    PA_NS_EXT "type#",     "prefix",       " type namespaceURI description ",
    PA_NS_EXT "field#",    "name",         " valueType description ",
    PA_NS_EXT "field#",    "valueType",    " name description ",
};

/* Whether `parent` has all entries of a list. */
static int pa_xml_has_all(const npdf_xml *xml, uint32_t parent,
                          const char *__null_terminated _Noescape ns,
                          const char *__null_terminated names) {
  int missing = 0, found = 0;
  for (const char *__null_terminated p = names; *p; ++p) missing += *p == ' ';
  if (parent == NPDF_XML_NONE) return 0;
  for (uint32_t i = npdf_xml_at(xml, parent).child; i != NPDF_XML_NONE;
       i = npdf_xml_at(xml, i).next) {
    npdf_xml_node n = npdf_xml_at(xml, i);
    if (strcmp(npdf_xml_text(xml, n.ns), ns) == 0)
      found += pa_listed(names, npdf_xml_text(xml, n.name));
  }
  return found >= missing - 1;
}

/* Extension schemas must be complete themselves. */
static void pa_extension(pa_check *c, const npdf_xml *xml, uint32_t object) {
  for (uint32_t i = 0; i < xml->count; ++i) {
    npdf_xml_node n = npdf_xml_at(xml, i);
    for (size_t k = 0; k + 2 < sizeof(kExtension) / sizeof(kExtension[0]); k += 3)
      if (npdf_xml_is(xml, i, kExtension[k], kExtension[k + 1]) &&
          !pa_xml_has_all(xml, n.parent, kExtension[k], kExtension[k + 2]))
        pa_issue(c, NPDF_PDFA_XMP_PROPERTY, object, "extension schema not complete");
    if (npdf_xml_is(xml, i, PA_NS_EXT "property#", "category") &&
        !pa_listed(" external internal ", npdf_xml_text(xml, n.text)))
      pa_issue(c, NPDF_PDFA_XMP_PROPERTY, object, "extension property category");
  }
}

/* ISO 8601 as XMP has it: YYYY[-MM[-DD[Thh:mm[:ss[.s]]TZD]]] */
static int pa_date_ok(const char *__null_terminated _Noescape text) {
  size_t n = strlen(text), i = 0;
  const char *__bidi_indexable s = __null_terminated_to_indexable(text);
  static const char form[] = "0000-00-00T00:00:00";
  for (; i < n && i < 19 && s[i] != 'Z' && s[i] != '+' && !(i > 10 && s[i] == '-'); ++i)
    if (form[i] == '0' ? s[i] < '0' || s[i] > '9' : s[i] != form[i]) return 0;
  if (i != 4 && i != 7 && i != 10 && i != 16 && i != 19) return 0;
  if (i == 19 && i < n && s[i] == '.')
    for (++i; i < n && s[i] >= '0' && s[i] <= '9';) ++i;
  if (i == n) return 1;
  if (i < 16) return 0;
  if (s[i] == 'Z') return i + 1 == n;
  return i + 6 == n && (s[i] == '+' || s[i] == '-') && s[i + 3] == ':';
}

static const char kAlternatives[] =
    " title description rights UsageTerms ImageDescription Copyright UserComment ";
static const char kSequences[] =
    " creator date History Versions BitsPerSample YCbCrSubSampling TransferFunction WhitePoint "
    "PrimaryChromaticities YCbCrCoefficients ReferenceBlackWhite ComponentsConfiguration "
    "ISOSpeedRatings SubjectArea SubjectLocation ";
static const char kBags[] =
    " contributor language publisher relation subject type Advisory Identifier Owner JobRef "
    "SupplementalCategories ";
static const char kDates[] =
    " CreateDate ModifyDate MetadataDate DateCreated DateTime DateTimeOriginal "
    "DateTimeDigitized ";
static const char kTexts[] =
    " coverage format identifier source BaseURL CreatorTool Nickname Label Certificate "
    "WebStatement DocumentID InstanceID Manager ManageTo ManageUI ManagerVariant RenditionClass "
    "RenditionParams VersionID LastURL SaveID Keywords PDFVersion Producer AuthorsPosition "
    "CaptionWriter Category City Country Credit Headline Instructions Source State "
    "TransmissionReference Make Model Software Artist part conformance ";
static const char kIntegers[] =
    " NPages Urgency ImageWidth ImageLength Compression PhotometricInterpretation Orientation "
    "SamplesPerPixel PlanarConfiguration YCbCrPositioning ResolutionUnit PixelXDimension "
    "PixelYDimension ExposureProgram MeteringMode SensingMethod SceneCaptureType GainControl "
    "CustomRendered ";

/* Whether a predefined property has the kind of value it should: lists of the
 * right type, dates, integers and plain text. */
static int pa_shape_ok(int part, const npdf_xml *xml, uint32_t node,
                       const char *__null_terminated _Noescape ns,
                       const char *__null_terminated _Noescape name) {
  npdf_xml_node n = npdf_xml_at(xml, node);
  /* These have properties of the same names but other kinds. */
  if (strcmp(ns, "http://ns.adobe.com/xmp/1.0/DynamicMedia/") == 0 ||
      strcmp(ns, "http://ns.adobe.com/camera-raw-settings/1.0/") == 0)
    return 1;
  uint32_t child = n.attribute ? NPDF_XML_NONE : n.child;
  while (child != NPDF_XML_NONE && npdf_xml_at(xml, child).attribute)
    child = npdf_xml_at(xml, child).next;
  const char *__null_terminated text = npdf_xml_text(xml, n.text);
  if (pa_listed(kAlternatives, name))
    return child != NPDF_XML_NONE && npdf_xml_is(xml, child, PA_NS_RDF, "Alt");
  if (pa_listed(kSequences, name))
    return child != NPDF_XML_NONE && npdf_xml_is(xml, child, PA_NS_RDF, "Seq");
  if (part == 1 && strcmp(name, "SupplementalCategories") == 0) return child == NPDF_XML_NONE;
  if (pa_listed(kBags, name))
    return child != NPDF_XML_NONE && npdf_xml_is(xml, child, PA_NS_RDF, "Bag");
  if (pa_listed(kDates, name)) return child == NPDF_XML_NONE && pa_date_ok(text);
  if (pa_listed(kTexts, name)) return child == NPDF_XML_NONE;
  if (pa_listed(kIntegers, name)) {
    if (child != NPDF_XML_NONE || !*text) return 0;
    if (*text == '-' || *text == '+') ++text;
    for (; *text; ++text)
      if (*text < '0' || *text > '9') return 0;
  }
  if (strcmp(name, "Marked") == 0)
    return strcmp(text, "True") == 0 || strcmp(text, "False") == 0;
  return 1;
}

static void pa_property(pa_check *c, const npdf_xml *xml, uint32_t node, uint32_t object,
                        int *budget) {
  npdf_xml_node n = npdf_xml_at(xml, node);
  const char *__null_terminated ns = npdf_xml_text(xml, n.ns);
  const char *__null_terminated name = npdf_xml_text(xml, n.name);
  if (!ns[0] || strcmp(ns, PA_NS_RDF) == 0 ||
      strcmp(ns, "http://www.w3.org/XML/1998/namespace") == 0)
    return;
  for (size_t i = 0; i + 2 < sizeof(kSchemas) / sizeof(kSchemas[0]); i += 3) {
    if (strcmp(ns, kSchemas[i]) != 0) continue;
    if (!pa_listed(kSchemas[i + 1], name) &&
        !(c->part > 1 && pa_listed(kSchemas[i + 2], name)))
      break;
    if (!pa_shape_ok(c->part, xml, node, ns, name))
      pa_issue_name(c, NPDF_PDFA_XMP_PROPERTY, object, "kind of value of ", name);
    return;
  }
  /* Looking through the packet each time adds up in one made for it. */
  if (--*budget < 0) return;
  if (!pa_described(xml, ns, name))
    pa_issue_name(c, NPDF_PDFA_XMP_PROPERTY, object, "XMP property ", name);
}

static void pa_properties(pa_check *c, const npdf_value *stream) {
  npdf_decoded_stream d = {0};
  npdf_xml xml = {0};
  int ok = 0;
  ok = npdf_document_decode_stream(pa_doc(c), stream, stream->object_number, 0, &d);
  if (ok && d.data && d.size && npdf_xml_parse(npdf_bytes_view(d.data, d.size), d.size, &xml)) {
    int budget = 1000;
    const uint8_t *__bidi_indexable p = npdf_bytes_view(d.data, d.size);
    for (size_t i = 0; c->part > 1 && i + 10 < d.size && p[i] != '>'; ++i)
      if (npdf_memcmp_bytes(p + i, " bytes=", 7) == 0 ||
          npdf_memcmp_bytes(p + i, " encoding=", 10) == 0)
        pa_issue(c, NPDF_PDFA_METADATA, stream->object_number, "bytes or encoding in the header");
    /* PDF/A-4 leaves other properties to those who write them. */
    if (c->part < 4) pa_extension(c, &xml, stream->object_number);
    for (uint32_t i = 0; c->part < 4 && i < xml.count; ++i) {
      npdf_xml_node n = npdf_xml_at(&xml, i);
      if (n.parent == NPDF_XML_NONE ||
          !npdf_xml_is(&xml, n.parent, PA_NS_RDF,
                       "Description"))
        continue;
      uint32_t up = npdf_xml_at(&xml, n.parent).parent;
      if (up != NPDF_XML_NONE &&
          npdf_xml_is(&xml, up, PA_NS_RDF, "RDF"))
        pa_property(c, &xml, i, stream->object_number, &budget);
    }
  }
  npdf_xml_destroy(&xml);
  npdf_decoded_stream_destroy(&d);
}

static void pa_metadata(pa_check *c, const npdf_value *root, int readable, const npdf_xmp *xmp) {
  npdf_value stream;
  pa_entry(c, root, "Metadata", &stream);
  if (stream.kind != NPDF_VALUE_STREAM)
    pa_issue(c, NPDF_PDFA_METADATA, 0, "no metadata");
  else if (!readable)
    pa_issue(c, NPDF_PDFA_METADATA, stream.object_number, "metadata not readable");
  if (c->part == 1 && pa_get(&stream, "Filter"))
    pa_issue(c, NPDF_PDFA_METADATA, stream.object_number, "metadata compressed");
  if (readable) {
    pa_properties(c, &stream);
    if (!xmp->pdfa_part)
      pa_issue(c, NPDF_PDFA_IDENTIFICATION, stream.object_number, "no PDF/A part");
    else if (xmp->pdfa_part != c->part)
      pa_issue(c, NPDF_PDFA_IDENTIFICATION, stream.object_number, "claims another part");
    char level[4] = {0};
    level[0] = xmp->pdfa_conformance[0];
    level[1] = xmp->pdfa_conformance[1];
    level[2] = xmp->pdfa_conformance[2];
    int valid = 0;
    if (c->part == 4)
      valid = level[0] == c->level && (!level[0] || !level[1]);
    else
      valid = pa_listed(c->part == 1 ? " A B " : " A B U ", level);
    if (!valid)
      pa_issue(c, NPDF_PDFA_IDENTIFICATION, stream.object_number, "no valid conformance level");
    int revised = 0;
    revised = strcmp(xmp->pdfa_rev, "2020") == 0;
    if (c->part == 4 && !revised)
      pa_issue(c, NPDF_PDFA_IDENTIFICATION, stream.object_number, "revision is not 2020");
    if (c->part == 1) {
      npdf_value info;
      npdf_value_init(&info);
      int ok = 0;
      ok = npdf_document_get_info(pa_doc(c), &info);
      if (ok && info.kind == NPDF_VALUE_DICT) {
        pa_info_entry(c, &info, "Title", xmp->title, 0);
        pa_info_entry(c, &info, "Author", xmp->author, 0);
        pa_info_entry(c, &info, "Subject", xmp->description, 0);
        pa_info_entry(c, &info, "Keywords", xmp->keywords, 0);
        pa_info_entry(c, &info, "Creator", xmp->creator_tool, 0);
        pa_info_entry(c, &info, "Producer", xmp->producer, 0);
        pa_info_entry(c, &info, "CreationDate", xmp->create_date, 1);
        pa_info_entry(c, &info, "ModDate", xmp->modify_date, 1);
      }
      npdf_value_destroy(&info);
    }
  }
  npdf_value_destroy(&stream);
}

/* The layers an /Order array has, also in nested arrays. */
__unsafe static void pa_layer_order(pa_check *c, const npdf_value *_Nullable given, npdf_imap *found,
                           int depth) {
  (void)depth;
  if (!given) return;
  npdf_worklist stack, cleanup;
  npdf_worklist_init(&stack, (size_t)1 << 16);
  npdf_worklist_init(&cleanup, (size_t)1 << 16);
  npdf_value *root = (npdf_value *)calloc(1, sizeof(npdf_value));
  if (!root) goto done;
  npdf_value_init(root);
  pa_copy(c, given, root);
  if (!npdf_worklist_push(&cleanup, (uintptr_t)root) ||
      !npdf_worklist_push(&stack, (uintptr_t)root)) {
    npdf_value_destroy(root);
    free(root);
    goto done;
  }
  while (stack.count) {
    const npdf_value *cur =
        __unsafe_forge_single(const npdf_value *, (void *)npdf_worklist_pop(&stack));
    if (cur->kind != NPDF_VALUE_ARRAY) continue;
    size_t n = npdf_value_array_length(cur);
    for (size_t i = n; i > 0; --i) {
      const npdf_value *item = npdf_value_array_get_const(cur, i - 1);
      if (!item) continue;
      if (item->kind == NPDF_VALUE_ARRAY) {
        npdf_value *copy = (npdf_value *)calloc(1, sizeof(npdf_value));
        if (!copy) continue;
        npdf_value_init(copy);
        pa_copy(c, item, copy);
        if (!npdf_worklist_push(&cleanup, (uintptr_t)copy) ||
            !npdf_worklist_push(&stack, (uintptr_t)copy)) {
          npdf_value_destroy(copy);
          free(copy);
        }
      } else if (item->kind == NPDF_VALUE_REFERENCE &&
                 !npdf_imap_contains(found, item->ref.object_number)) {
        npdf_imap_set(found, item->ref.object_number, 1, 0);
        npdf_value *copy = (npdf_value *)calloc(1, sizeof(npdf_value));
        if (!copy) continue;
        npdf_value_init(copy);
        pa_copy(c, item, copy);
        if (copy->kind != NPDF_VALUE_ARRAY) {
          npdf_value_destroy(copy);
          free(copy);
          continue;
        }
        if (!npdf_worklist_push(&cleanup, (uintptr_t)copy) ||
            !npdf_worklist_push(&stack, (uintptr_t)copy)) {
          npdf_value_destroy(copy);
          free(copy);
        }
      }
    }
  }
done:
  while (cleanup.count) {
    npdf_value *v = __unsafe_forge_single(npdf_value *, (void *)npdf_worklist_pop(&cleanup));
    npdf_value_destroy(v);
    free(v);
  }
  npdf_worklist_destroy(&stack);
  npdf_worklist_destroy(&cleanup);
}

/* A configuration's name must differ from the others; its order must have all layers. */
static void pa_layer_config(pa_check *c, const npdf_value *props, const npdf_value *config,
                            npdf_imap *names) {
  npdf_value name, layers;
  pa_entry(c, config, "Name", &name);
  if (name.kind == NPDF_VALUE_STRING) {
    uint64_t hash = 14695981039346656037u;
    size_t n = npdf_value_string_size(&name);
    const uint8_t *s = npdf_value_string_data(&name);
    if (s && n) {
      const uint8_t *__bidi_indexable p = npdf_bytes_view(s, n);
      for (size_t i = 0; i < n; ++i) hash = (hash ^ p[i]) * 1099511628211u;
    }
    if (npdf_imap_contains(names, hash))
      pa_issue(c, NPDF_PDFA_LAYERS, props->object_number, "two configurations of one name");
    npdf_imap_set(names, hash, 1, 0);
  }
  npdf_value_destroy(&name);
  if (!pa_get(config, "Order")) return;
  npdf_imap found = {0};
  pa_layer_order(c, pa_get(config, "Order"), &found, 0);
  pa_entry(c, props, "OCGs", &layers);
  int missing = 0;
  for (size_t i = 0; layers.kind == NPDF_VALUE_ARRAY && i < npdf_value_array_length(&layers); ++i) {
    const npdf_value *layer = npdf_value_array_get_const(&layers, i);
    if (layer && layer->kind == NPDF_VALUE_REFERENCE &&
        !npdf_imap_contains(&found, layer->ref.object_number))
      missing = 1;
  }
  if (missing) pa_issue(c, NPDF_PDFA_LAYERS, props->object_number, "layer missing in the order");
  npdf_value_destroy(&layers);
  npdf_imap_destroy(&found);
}

static void pa_layers(pa_check *c, const npdf_value *root) {
  npdf_value props;
  pa_entry(c, root, "OCProperties", &props);
  if (props.kind == NPDF_VALUE_DICT) {
    if (c->part == 1) {
      pa_issue(c, NPDF_PDFA_LAYERS, props.object_number, "layers");
    } else {
      npdf_value configs;
      npdf_imap names = {0};
      pa_entry(c, &props, "Configs", &configs);
      size_t n = configs.kind == NPDF_VALUE_ARRAY ? npdf_value_array_length(&configs) : 0;
      for (size_t i = 0; i <= n; ++i) {
        npdf_value config;
        if (i == n)
          pa_entry(c, &props, "D", &config);
        else
          pa_copy(c, npdf_value_array_get_const(&configs, i), &config);
        if (config.kind == NPDF_VALUE_DICT && !pa_get(&config, "Name"))
          pa_issue(c, NPDF_PDFA_LAYERS, props.object_number, "configuration without a name");
        if (config.kind == NPDF_VALUE_DICT) pa_layer_config(c, &props, &config, &names);
        if (c->part < 4 && pa_get(&config, "AS"))
          pa_issue(c, NPDF_PDFA_LAYERS, props.object_number, "automatic states");
        npdf_value_destroy(&config);
      }
      npdf_imap_destroy(&names);
      npdf_value_destroy(&configs);
    }
  }
  npdf_value_destroy(&props);
}

/* What only PDF 2.0 and PDF/A-4 have in the catalog and trailer. */
static void pa_catalog_4(pa_check *c, const npdf_value *root) {
  npdf_value v;
  char version[64];
  pa_entry_name(c, root, "Version", version);
  if (pa_get(root, "Version") &&
      !(version[0] == '2' && version[1] == '.' && version[2] >= '0' && version[2] <= '9' &&
        !version[3]))
    pa_issue_name(c, NPDF_PDFA_FILE_HEADER, root->object_number, "version ", version);
  npdf_value_init(&v);
  int has_info = 0;
  {
    const npdf_value *trailer = npdf_document_trailer(pa_doc(c));
    has_info = trailer && pa_get(trailer, "Info") != NULL;
    if (has_info) npdf_document_get_info(pa_doc(c), &v);
  }
  if (has_info && !pa_get(root, "PieceInfo"))
    pa_issue(c, NPDF_PDFA_INFO_MISMATCH, v.object_number, "information dictionary");
  else if (has_info && (npdf_value_dict_length(&v) != 1 || !pa_get(&v, "ModDate")))
    pa_issue(c, NPDF_PDFA_INFO_MISMATCH, v.object_number, "entries other than ModDate");
  npdf_value_destroy(&v);
  if (c->level == 'F') {
    pa_entry(c, root, "Names", &v);
    if (!pa_get(&v, "EmbeddedFiles"))
      pa_issue(c, NPDF_PDFA_EMBEDDED_FILE, root->object_number, "PDF/A-4f without embedded files");
    npdf_value_destroy(&v);
  }
}

static void pa_catalog(pa_check *c, const npdf_value *root) {
  npdf_value v;
  if (c->part == 4) pa_catalog_4(c, root);
  if (c->part > 1) {
    pa_entry(c, root, "Names", &v);
    if (pa_get(&v, "AlternatePresentations"))
      pa_issue(c, NPDF_PDFA_ACTION, root->object_number, "alternate presentations");
    npdf_value_destroy(&v);
    if (pa_get(root, "Requirements"))
      pa_issue(c, NPDF_PDFA_ACTION, root->object_number, "requirements for the viewer");
  }
  pa_entry(c, root, "AcroForm", &v);
  if (pa_entry_true(c, &v, "NeedAppearances"))
    pa_issue(c, NPDF_PDFA_FORM, v.object_number, "NeedAppearances is true");
  if (c->part > 1 && pa_get(&v, "XFA")) pa_issue(c, NPDF_PDFA_FORM, v.object_number, "XFA form");
  npdf_value_destroy(&v);
  if (c->part > 1 && pa_get(root, "NeedsRendering"))
    pa_issue(c, NPDF_PDFA_FORM, root->object_number, "NeedsRendering");
  pa_layers(c, root);
  pa_entry(c, root, "Perms", &v);
  const npdf_dict_entry *__bidi_indexable e =
      v.kind == NPDF_VALUE_DICT ? npdf_value_dict_entries(&v) : NULL;
  for (size_t i = 0; c->part > 1 && e && i < npdf_value_dict_length(&v); ++i) {
    const char *_Nullable __null_terminated key = NULL;
    key = e[i].key;
    if (key && !pa_listed(c->part == 4 ? " DocMDP " : " UR3 DocMDP ", key))
      pa_issue_name(c, NPDF_PDFA_PERMISSIONS, root->object_number, "permission ", key);
  }
  npdf_value_destroy(&v);
  if (c->level == 'A') {
    pa_entry(c, root, "MarkInfo", &v);
    if (!pa_entry_true(c, &v, "Marked"))
      pa_issue(c, NPDF_PDFA_STRUCTURE, root->object_number, "document not marked as tagged");
    npdf_value_destroy(&v);
    if (!pa_get(root, "StructTreeRoot"))
      pa_issue(c, NPDF_PDFA_STRUCTURE, root->object_number, "no structure tree");
  }
}

int npdf_pdfa_check(const uint8_t *__counted_by(size) data, size_t size, int part,
                    char conformance, npdf_pdfa_report *out) {
  return npdf_pdfa_check_password(data, size, "", part, conformance, out);
}

int npdf_pdfa_check_password(const uint8_t *__counted_by(size) data, size_t size,
                             const char *__null_terminated password, int part,
                             char conformance, npdf_pdfa_report *out) {
  if (part < 0 || part > 4) return 0;
  if (part == 4 && conformance && conformance != 'E' && conformance != 'F') return 0;
  if (part && part < 4 &&
      (!conformance || !strchr("ABU", conformance) || (part == 1 && conformance == 'U')))
    return 0;
  npdf_document_out opened = {0};
  npdf_document_open_password(data, size, password, &opened);
  npdf_document *_Owned _Nullable doc = _Take(opened.doc);
  if (!doc) return 0;
  npdf_pdfa_report_destroy(out);
  npdf_pdfa_issue *_Owned _Nullable issues =
      (npdf_pdfa_issue *)calloc(PA_MAX_ISSUES, sizeof(npdf_pdfa_issue));
  if (!issues) {
    npdf_document_close(doc);
    return 0;
  }
  out->issue_cap = PA_MAX_ISSUES;
  out->issues = issues;
  out->issue_count = out->total = 0;
  out->locked = npdf_document_is_encrypted(doc);

  npdf_xmp xmp = {0};
  int readable = npdf_document_get_xmp(doc, &xmp);
  out->claimed_part = xmp.pdfa_part;
  out->claimed_conformance = xmp.pdfa_conformance[0];
  if (!part) {
    part = xmp.pdfa_part >= 1 && xmp.pdfa_part <= 4 ? xmp.pdfa_part : 2;
    conformance = part == 4 ? 0 : 'B';
    if (part == 4) {
      if (out->claimed_conformance == 'E' || out->claimed_conformance == 'F')
        conformance = out->claimed_conformance;
    } else if (out->claimed_conformance == 'A' || (out->claimed_conformance == 'U' && part > 1))
      conformance = out->claimed_conformance;
  }
  out->part = part;
  out->conformance = conformance;

  pa_check c = {0};
  c.doc = doc;
  c.report = out;
  c.part = part;
  c.level = conformance;
  c.page = PA_NO_PAGE;

  if (out->locked) {
    /* Anything else found in there would be about encrypted data. */
    pa_issue(&c, NPDF_PDFA_ENCRYPTED, 0, "needs a password to check the rest");
    npdf_xmp_destroy(&xmp);
    npdf_imap_destroy(&c.seen);
    npdf_document_close(doc);
    out->passed = 0;
    return 1;
  }
  pa_file(&c, data, size);
  npdf_resolved_object root;
  npdf_document_load_object(doc, npdf_document_root_object(doc), 0, &root);
  if (root.success) {
    pa_metadata(&c, &root.value, readable, &xmp);
    pa_output_intents(&c, &root.value);
    pa_catalog(&c, &root.value);
  }
  npdf_resolved_object_destroy(&root);
  npdf_xmp_destroy(&xmp);

  npdf_object_list objects = {0};
  if (npdf_document_objects(doc, &objects) && objects.keys) {
    if (objects.count > 8388607) pa_issue(&c, NPDF_PDFA_LIMIT, 0, "too many objects");
    for (size_t i = 0; i < objects.count; ++i) {
      uint32_t number = (uint32_t)(objects.keys[i] >> 32);
      npdf_resolved_object ro;
      npdf_document_load_object(doc, number, (uint16_t)objects.keys[i], &ro);
      if (ro.success) pa_walk(&c, &ro.value, number, 0);
      npdf_resolved_object_destroy(&ro);
    }
  }
  free(_Take(objects.keys));
  if (part == 3 && c.attached && !c.associated)
    pa_issue(&c, NPDF_PDFA_EMBEDDED_FILE, 0, "embedded files not associated with anything");
  uint32_t pages = npdf_document_page_count(doc);
  for (uint32_t i = 0; i < pages; ++i) pa_page(&c, i);

  npdf_imap_destroy(&c.seen);
  npdf_document_close(doc);
  out->passed = out->total == 0;
  return 1;
}
