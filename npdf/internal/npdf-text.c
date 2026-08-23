/* SPDX-License-Identifier: Apache-2.0
 * npdf-text — Pure C11 PDF text extraction
 *
 * Phase 3 foundation: a content-stream tokenizer (npdf-content.c) plus a text
 * state machine that decodes shown strings through the active font's ToUnicode
 * CMap or encoding into UTF-8, and approximates line breaks from the text
 * matrix.
 */
#include "npdf-text.h"

#include <stdlib.h>
#include <string.h>

#include "npdf-content.h"
#include "npdf-safemath.h"

/* ------------------------------------------------------------------ */
/* WinAnsi (Code Page 1252) high bytes -> UTF-8                        */
/* ------------------------------------------------------------------ */

static const char *const WINANSI_HIGH[32] = {
    "\xE2\x82\xAC", "\xE2\x80\x9A", "\xC6\x92",     "\xE2\x80\x9E",
    "\xE2\x80\xA6", "\xE2\x80\xA0", "\xE2\x80\xA1", "\xCB\x86",
    "\xE2\x80\xB0", "\xC5\xA0",     "\xE2\x80\xB9", "\xC5\x92",
    "\xC5\xBD",     "",             "",             "",
    "",             "\xE2\x80\x98", "\xE2\x80\x99", "\xE2\x80\x9C",
    "\xE2\x80\x9D", "\xE2\x80\xA2", "\xE2\x80\x93", "\xE2\x80\x94",
    "\xCB\x9C",     "\xE2\x84\xA2", "\xC5\xA1",     "\xE2\x80\xBA",
    "\xC5\x93",     "\xC5\xBE",     "\xC5\xB8",     ""};

/* Append the UTF-8 for a single-byte code (ASCII or WinAnsi high byte). */
static size_t winansi_utf8(char code, char *dst) {
  unsigned char c = (unsigned char)code;
  if (c < 0x80) {
    dst[0] = (char)c;
    return 1;
  }
  if (c >= 0xA0) {
    /* Latin-1 -> UTF-8 */
    dst[0] = (char)(0xC0 | (c >> 6));
    dst[1] = (char)(0x80 | (c & 0x3F));
    return 2;
  }
  const char *s = WINANSI_HIGH[c - 0x80];
  size_t n = strlen(s);
  memcpy(dst, s, n);
  return n;
}

/* Unicode code point -> UTF-8. */
static size_t codepoint_utf8(uint32_t cp, char *dst) {
  if (cp < 0x80) {
    dst[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800) {
    dst[0] = (char)(0xC0 | (cp >> 6));
    dst[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    dst[0] = (char)(0xE0 | (cp >> 12));
    dst[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    dst[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  dst[0] = (char)(0xF0 | (cp >> 18));
  dst[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  dst[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  dst[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}

/* ------------------------------------------------------------------ */
/* ToUnicode CMap                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
  uint32_t code; /* byte string as a big-endian integer */
  int code_len;  /* number of bytes (1 or 2) */
  uint32_t dst;  /* Unicode code point */
} npdf_cmap_entry;

typedef struct {
  npdf_cmap_entry *entries;
  size_t count;
  size_t cap;
} npdf_cmap;

static int npdf_hexnib(uint8_t c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return 0;
}

static uint32_t npdf_hex_to_uint(const uint8_t *s, size_t hexlen) {
  uint32_t v = 0;
  for (size_t i = 0; i < hexlen; i += 2) {
    v = (v << 8) | (uint32_t)((npdf_hexnib(s[i]) << 4) | npdf_hexnib(s[i + 1]));
  }
  return v;
}

static int npdf_cmap_add(npdf_cmap *cm, uint32_t code, int code_len,
                         uint32_t dst) {
  if (cm->count >= cm->cap) {
    size_t nc = cm->cap ? cm->cap * 2 : 64;
    size_t bytes;
    if (nc < cm->cap || !npdf_size_mul(nc, sizeof(npdf_cmap_entry), &bytes)) {
      return 0;
    }
    npdf_cmap_entry *ne = (npdf_cmap_entry *)realloc(cm->entries, bytes);
    if (!ne) return 0;
    cm->entries = ne;
    cm->cap = nc;
  }
  cm->entries[cm->count].code = code;
  cm->entries[cm->count].code_len = code_len;
  cm->entries[cm->count].dst = dst;
  cm->count++;
  return 1;
}

static void npdf_cmap_destroy(npdf_cmap *cm) {
  free(cm->entries);
  memset(cm, 0, sizeof(*cm));
}

static uint32_t npdf_cmap_lookup(const npdf_cmap *cm, uint32_t code,
                                 int code_len) {
  for (size_t i = 0; i < cm->count; ++i) {
    if (cm->entries[i].code_len == code_len && cm->entries[i].code == code) {
      return cm->entries[i].dst;
    }
  }
  return 0xFFFD;
}

static int npdf_cmap_parse(npdf_cmap *cm, const uint8_t *data, size_t size) {
  memset(cm, 0, sizeof(*cm));
  const uint8_t *p = data;
  const uint8_t *end = data + size;

  const char *bfchar_kw = "beginbfchar";
  const char *bfrange_kw = "beginbfrange";
  const char *endchar_kw = "endbfchar";
  const char *endrange_kw = "endbfrange";

  int in_bfchar = 0;
  int in_bfrange = 0;

  while (p < end) {
    const char *kw = NULL;
    size_t kw_len = 0;
    int found = 0;
    for (size_t i = 0; i + 12 <= (size_t)(end - p); ++i) {
      if (memcmp(p + i, bfchar_kw, 11) == 0) {
        kw = bfchar_kw; kw_len = 11; in_bfchar = 1; found = 1; break;
      }
      if (memcmp(p + i, bfrange_kw, 12) == 0) {
        kw = bfrange_kw; kw_len = 12; in_bfrange = 1; found = 1; break;
      }
      if (memcmp(p + i, endchar_kw, 9) == 0) {
        in_bfchar = 0; found = 1; break;
      }
      if (memcmp(p + i, endrange_kw, 10) == 0) {
        in_bfrange = 0; found = 1; break;
      }
    }
    if (!found || !kw) {
      break;
    }
    p += kw_len;

    while (in_bfchar || in_bfrange) {
      /* scan to the next '<' or end keyword */
      int is_end = 0;
      while (p < end && *p != '<') {
        if (in_bfchar && p + 9 <= end && memcmp(p, endchar_kw, 9) == 0) {
          p += 9; in_bfchar = 0; is_end = 1; break;
        }
        if (in_bfrange && p + 10 <= end && memcmp(p, endrange_kw, 10) == 0) {
          p += 10; in_bfrange = 0; is_end = 1; break;
        }
        p++;
      }
      if (is_end || p >= end) {
        break;
      }

      /* parse <hex> */
      p++; /* '<' */
      const uint8_t *hs = p;
      while (p < end && *p != '>') p++;
      if (p >= end) break;
      size_t h1 = (size_t)(p - hs);
      p++; /* '>' */
      if (h1 < 2 || h1 % 2 != 0) continue;
      size_t blen = h1 / 2;
      if (blen > 2) continue;
      uint32_t v1 = npdf_hex_to_uint(hs, h1);

      /* skip ws */
      while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
      if (p >= end || *p != '<') continue;
      p++;
      const uint8_t *hs2 = p;
      while (p < end && *p != '>') p++;
      if (p >= end) break;
      size_t h2 = (size_t)(p - hs2);
      p++;
      if (h2 < 2 || h2 % 2 != 0) continue;
      uint32_t v2 = npdf_hex_to_uint(hs2, h2);

      while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;

      if (in_bfchar) {
        /* <src> <dst> */
        if (h2 < 4 || h2 % 4 != 0) continue;
        uint32_t cp = npdf_hex_to_uint(hs2, 4);
        npdf_cmap_add(cm, v1, (int)blen, cp);
      } else if (in_bfrange) {
        /* <lo> <hi> <dst> or <lo> <hi> [<d1> <d2> ...] */
        if (p >= end) break;
        /* Guard against 32-bit wrap (hi == UINT32_MAX), huge ranges, and
         * malformed lo > hi (which would make (hi - lo + 1) wrap huge). */
        size_t range;
        if (v2 < v1 ||
            !npdf_size_add((size_t)v2 - (size_t)v1, 1, &range) ||
            range > 0x10000) {
          continue;
        }
        if (*p == '[') {
          p++;
          size_t bytes;
          if (!npdf_size_mul(range, sizeof(uint32_t), &bytes)) continue;
          uint32_t *dsts = (uint32_t *)malloc(bytes);
          if (!dsts) return 0;
          size_t ndst = 0;
          size_t dst_cap = range;
          while (p < end && *p != ']') {
            while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
            if (p >= end) break;
            if (*p != '<') { p++; continue; }
            p++;
            const uint8_t *ds = p;
            while (p < end && *p != '>') p++;
            if (p >= end) break;
            size_t dhex = (size_t)(p - ds);
            p++;
            if (dhex >= 4 && ndst < dst_cap) {
              dsts[ndst++] = npdf_hex_to_uint(ds, 4);
            }
          }
          while (p < end && *p != ']') p++;
          if (p < end) p++;
          for (uint64_t c = v1; c <= (uint64_t)v2 && (c - v1) < ndst; ++c) {
            npdf_cmap_add(cm, (uint32_t)c, (int)blen, dsts[c - v1]);
          }
          free(dsts);
        } else if (*p == '<') {
          p++;
          const uint8_t *ds = p;
          while (p < end && *p != '>') p++;
          if (p >= end) break;
          size_t dhex = (size_t)(p - ds);
          p++;
          if (dhex < 4) continue;
          uint32_t base = npdf_hex_to_uint(ds, 4);
          for (uint64_t c = v1; c <= (uint64_t)v2; ++c) {
            npdf_cmap_add(cm, (uint32_t)c, (int)blen, base + (uint32_t)(c - v1));
          }
        }
      }
    }
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* font resolution                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
  int has_to_unicode;
  npdf_cmap cmap;
  int use_winansi;
  int is_vertical;
} npdf_text_font;

static int npdf_cmap_data_is_vertical(const uint8_t *data, size_t size) {
  static const char key[] = "/WMode";
  size_t i;
  if (!data || size < sizeof(key)) return 0;
  for (i = 0; i + sizeof(key) - 1 < size; ++i) {
    size_t p;
    if (memcmp(data + i, key, sizeof(key) - 1) != 0) continue;
    p = i + sizeof(key) - 1;
    while (p < size && (data[p] == ' ' || data[p] == '\t' ||
                        data[p] == '\r' || data[p] == '\n')) {
      ++p;
    }
    if (p < size && data[p] == '1') return 1;
  }
  return 0;
}

static int npdf_cmap_name_is_vertical(const char *name) {
  size_t len;
  if (!name) return 0;
  len = strlen(name);
  return len >= 2 && name[len - 2] == '-' && name[len - 1] == 'V';
}

static void npdf_text_font_init(npdf_text_font *f) {
  memset(f, 0, sizeof(*f));
}

static void npdf_text_font_destroy(npdf_text_font *f) {
  npdf_cmap_destroy(&f->cmap);
  memset(f, 0, sizeof(*f));
}

static int npdf_resolve_font(npdf_document *doc, const npdf_value *resources,
                             const char *name, npdf_text_font *out) {
  npdf_text_font_init(out);

  if (!resources || resources->kind != NPDF_VALUE_DICT) {
    return 1;
  }
  const npdf_value *font_dict_v = npdf_value_dict_get_const(resources, "Font");
  if (!font_dict_v || font_dict_v->kind != NPDF_VALUE_DICT) {
    return 1;
  }
  const npdf_value *font_ref = npdf_value_dict_get_const(font_dict_v, name);
  if (!font_ref) {
    return 1;
  }

  npdf_value font_obj;
  npdf_value_init(&font_obj);
  if (font_ref->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro = npdf_document_load_object(
        doc, font_ref->as.ref.object_number, font_ref->as.ref.generation);
    if (!ro.success) {
      npdf_resolved_object_destroy(&ro);
      return 1;
    }
    npdf_value_move(&font_obj, &ro.value);
  } else {
    npdf_value_copy(&font_obj, font_ref);
  }

  if (font_obj.kind != NPDF_VALUE_DICT) {
    npdf_value_destroy(&font_obj);
    return 1;
  }

  const npdf_value *to_unicode = npdf_value_dict_get_const(&font_obj, "ToUnicode");
  if (to_unicode && to_unicode->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object tu = npdf_document_load_object(
        doc, to_unicode->as.ref.object_number, to_unicode->as.ref.generation);
    if (tu.success && tu.value.kind == NPDF_VALUE_STREAM) {
      npdf_decoded_stream dec = npdf_document_decode_stream(
          doc, &tu.value, to_unicode->as.ref.object_number,
          to_unicode->as.ref.generation);
      if (dec.success && dec.size > 0) {
        if (npdf_cmap_parse(&out->cmap, dec.data, dec.size)) {
          out->has_to_unicode = 1;
        }
      }
      npdf_decoded_stream_destroy(&dec);
    }
    npdf_resolved_object_destroy(&tu);
  }

  out->use_winansi = !out->has_to_unicode;
  {
    const npdf_value *encoding = npdf_value_dict_get_const(&font_obj, "Encoding");
    if (encoding && encoding->kind == NPDF_VALUE_NAME) {
      const char *ename = npdf_value_name(encoding);
      out->is_vertical = npdf_cmap_name_is_vertical(ename);
      if (strcmp(ename, "Identity-H") == 0 ||
          strcmp(ename, "Identity-V") == 0) {
        out->use_winansi = 0;
      } else if (!out->has_to_unicode) {
        out->use_winansi = strcmp(ename, "WinAnsiEncoding") == 0;
      }
    } else if (encoding && encoding->kind == NPDF_VALUE_REFERENCE) {
      npdf_resolved_object enc = npdf_document_load_object(
          doc, encoding->as.ref.object_number, encoding->as.ref.generation);
      if (enc.success && enc.value.kind == NPDF_VALUE_STREAM) {
        npdf_decoded_stream dec = npdf_document_decode_stream(
            doc, &enc.value, encoding->as.ref.object_number,
            encoding->as.ref.generation);
        if (dec.success) {
          out->is_vertical = npdf_cmap_data_is_vertical(dec.data, dec.size);
          out->use_winansi = 0;
        }
        npdf_decoded_stream_destroy(&dec);
      }
      npdf_resolved_object_destroy(&enc);
    }
  }

  npdf_value_destroy(&font_obj);
  return 1;
}

/* ------------------------------------------------------------------ */
/* text state machine                                                  */
/* ------------------------------------------------------------------ */

typedef struct {
  npdf_document *doc;
  const npdf_value *resources; /* page resources (borrowed) */
  npdf_text_font font;
  double font_size;
  double last_y;
  int have_y;
  int depth;
  char *out;
  size_t out_len;
  size_t out_cap;
  /* position-aware runs */
  npdf_text_run *runs;
  uint32_t run_count;
  uint32_t run_cap;
  double cur_x;
  double cur_y;
  int have_pos;
} npdf_text_state;

static int npdf_text_append(npdf_text_state *st, const char *s, size_t n) {
  size_t need;
  if (!npdf_size_add(st->out_len, n, &need) || !npdf_size_add(need, 1, &need)) {
    return 0;
  }
  if (need > st->out_cap) {
    size_t nc = st->out_cap ? st->out_cap : 256;
    while (nc < need) {
      size_t d;
      if (!npdf_size_mul(nc, 2, &d)) {
        return 0;
      }
      nc = d;
    }
    char *tmp = (char *)realloc(st->out, nc);
    if (!tmp) return 0;
    st->out = tmp;
    st->out_cap = nc;
  }
  memcpy(st->out + st->out_len, s, n);
  st->out_len += n;
  st->out[st->out_len] = '\0';
  return 1;
}

static int npdf_text_show(npdf_text_state *st, const uint8_t *str, size_t len) {
  size_t start_len = st->out_len;
  size_t i = 0;
  while (i < len) {
    char buf[8];
    if (st->font.has_to_unicode) {
      if (i + 1 < len) {
        uint32_t code = ((uint32_t)str[i] << 8) | str[i + 1];
        uint32_t cp = npdf_cmap_lookup(&st->font.cmap, code, 2);
        if (cp != 0xFFFD) {
          size_t n = codepoint_utf8(cp, buf);
          npdf_text_append(st, buf, n);
          i += 2;
          continue;
        }
      }
      uint32_t cp = npdf_cmap_lookup(&st->font.cmap, str[i], 1);
      if (cp != 0xFFFD) {
        size_t n = codepoint_utf8(cp, buf);
        npdf_text_append(st, buf, n);
      } else {
        size_t n = codepoint_utf8(str[i], buf);
        npdf_text_append(st, buf, n);
      }
      i += 1;
    } else if (st->font.use_winansi) {
      size_t n = winansi_utf8((char)str[i], buf);
      npdf_text_append(st, buf, n);
      i += 1;
    } else {
      size_t n = codepoint_utf8(str[i], buf);
      npdf_text_append(st, buf, n);
      i += 1;
    }
  }
  /* record a position-aware run if any text was produced */
  if (st->out_len > start_len) {
    if (st->run_count >= st->run_cap) {
      size_t nc = st->run_cap ? st->run_cap * 2 : 32;
      size_t bytes;
      if (nc < st->run_cap || nc > UINT32_MAX ||
          !npdf_size_mul(nc, sizeof(npdf_text_run), &bytes)) {
        return 0;
      }
      npdf_text_run *tmp = (npdf_text_run *)realloc(st->runs, bytes);
      if (tmp) {
        st->runs = tmp;
        st->run_cap = nc;
      }
    }
    if (st->run_count < st->run_cap) {
      npdf_text_run *run = &st->runs[st->run_count];
      memset(run, 0, sizeof(*run));
      size_t n = st->out_len - start_len;
      run->text = (char *)malloc(n + 1);
      if (run->text) {
        memcpy(run->text, st->out + start_len, n);
        run->text[n] = '\0';
      }
      run->x = st->cur_x;
      run->y = st->cur_y;
      run->size = st->font_size;
      run->writing_mode = st->font.is_vertical
          ? NPDF_TEXT_WRITING_VERTICAL
          : NPDF_TEXT_WRITING_HORIZONTAL;
      st->run_count++;
    }
  }
  return 1;
}

static int npdf_text_move(npdf_text_state *st, double ty) {
  if (st->have_y) {
    double dy = ty - st->last_y;
    if (dy < -0.5 || dy > 0.5) {
      if (st->out_len > 0 && st->out[st->out_len - 1] != '\n') {
        npdf_text_append(st, "\n", 1);
      }
    }
  }
  st->last_y = ty;
  st->have_y = 1;
  return 1;
}

static int npdf_text_process(npdf_text_state *st, const uint8_t *data,
                             size_t size) {
  npdf_parser p;
  npdf_parser_init(&p, data, size);

  double tlm[6] = {1, 0, 0, 1, 0, 0};
  double pending_num[8];
  int pending_count = 0;
  char pending_font[64] = "";
  char pending_xobj[64] = "";
  for (;;) {
    npdf_content_token tok;
    if (!npdf_content_next(&p, &tok)) {
      return 1;
    }
    if (tok.kind == NPDF_CTOK_EOF) {
      break;
    }

    if (tok.kind == NPDF_CTOK_NUMBER) {
      if (pending_count < 8) {
        pending_num[pending_count] = tok.number;
        pending_count++;
      }
      npdf_content_token_destroy(&tok);
      continue;
    }

    if (tok.kind == NPDF_CTOK_NAME) {
      if (tok.name) {
        strncpy(pending_font, tok.name, sizeof(pending_font) - 1);
        pending_font[sizeof(pending_font) - 1] = '\0';
        strncpy(pending_xobj, tok.name, sizeof(pending_xobj) - 1);
        pending_xobj[sizeof(pending_xobj) - 1] = '\0';
      }
      npdf_content_token_destroy(&tok);
      continue;
    }

    if (tok.kind == NPDF_CTOK_STRING) {
      /* a string followed by an operator (Tj, ', ") shows text */
      uint8_t *str = tok.str;
      size_t len = tok.str_len;
      /* peek the next token: if it's Tj/'/" show it */
      npdf_parser save = p;
      npdf_content_token op;
      memset(&op, 0, sizeof(op));
      if (npdf_content_next(&p, &op) && op.kind == NPDF_CTOK_OPERATOR) {
        if ((op.op_len == 2 && memcmp(op.op, "Tj", 2) == 0) ||
            (op.op_len == 1 && op.op[0] == '\'') ||
            (op.op_len == 1 && op.op[0] == '"')) {
          npdf_text_show(st, str, len);
        }
      } else {
        p = save; /* not a text-showing string; keep it */
      }
      npdf_content_token_destroy(&op);
      npdf_content_token_destroy(&tok);
      continue;
    }

    if (tok.kind == NPDF_CTOK_ARRAY) {
      /* likely a TJ array */
      npdf_parser save = p;
      npdf_content_token op;
      memset(&op, 0, sizeof(op));
      if (npdf_content_next(&p, &op) && op.kind == NPDF_CTOK_OPERATOR &&
          op.op_len == 2 && memcmp(op.op, "TJ", 2) == 0) {
        for (size_t i = 0; i < tok.elem_count; ++i) {
          if (tok.elements[i].kind == NPDF_CTOK_STRING) {
            npdf_text_show(st, tok.elements[i].str,
                           tok.elements[i].str_len);
          } else if (tok.elements[i].kind == NPDF_CTOK_NUMBER) {
            /* A large negative adjustment (in thousandths of text units) is a
             * word gap. */
            if (tok.elements[i].number < -100.0) {
              if (st->out_len > 0 && st->out[st->out_len - 1] != ' ' &&
                  st->out[st->out_len - 1] != '\n') {
                npdf_text_append(st, " ", 1);
              }
            }
          }
        }
      } else {
        p = save;
      }
      npdf_content_token_destroy(&op);
      npdf_content_token_destroy(&tok);
      continue;
    }

    if (tok.kind == NPDF_CTOK_DICT) {
      /* marked-content properties: ignore */
      npdf_content_token_destroy(&tok);
      continue;
    }

    /* operator */
    const char *op = tok.op;
    size_t oplen = tok.op_len;
    if (oplen == 2 && memcmp(op, "Do", 2) == 0) {
      /* Draw a Form XObject: recurse into its content stream. */
      if (pending_xobj[0] && st->resources && st->depth < 8) {
        const npdf_value *xo_v = npdf_value_dict_get_const(st->resources, "XObject");
        const npdf_value *form_ref = NULL;
        if (xo_v && xo_v->kind == NPDF_VALUE_DICT) {
          form_ref = npdf_value_dict_get_const(xo_v, pending_xobj);
        }
        if (form_ref) {
          npdf_value form_obj;
          npdf_value_init(&form_obj);
          if (form_ref->kind == NPDF_VALUE_REFERENCE) {
            npdf_resolved_object ro = npdf_document_load_object(
                st->doc, form_ref->as.ref.object_number,
                form_ref->as.ref.generation);
            if (ro.success) npdf_value_move(&form_obj, &ro.value);
            npdf_resolved_object_destroy(&ro);
          } else {
            npdf_value_copy(&form_obj, form_ref);
          }
          if (form_obj.kind == NPDF_VALUE_STREAM) {
            npdf_value *fd = npdf_value_stream_dict(&form_obj);
            const npdf_value *subtype = npdf_value_dict_get_const(fd, "Subtype");
            if (!subtype || (subtype->kind == NPDF_VALUE_NAME &&
                             strcmp(npdf_value_name(subtype), "Form") == 0)) {
              npdf_decoded_stream dec = npdf_document_decode_stream(
                  st->doc, &form_obj, 0, 0);
              if (dec.success && dec.size > 0) {
                const npdf_value *saved_resources = st->resources;
                const npdf_value *form_res = npdf_value_dict_get_const(fd, "Resources");
                if (form_res && form_res->kind == NPDF_VALUE_DICT) {
                  st->resources = form_res;
                }
                st->depth++;
                npdf_text_process(st, dec.data, dec.size);
                st->depth--;
                st->resources = saved_resources;
              }
              npdf_decoded_stream_destroy(&dec);
            }
          }
          npdf_value_destroy(&form_obj);
        }
      }
    } else if (oplen == 2 && memcmp(op, "BT", 2) == 0) {
      tlm[0] = 1; tlm[1] = 0; tlm[2] = 0; tlm[3] = 1; tlm[4] = 0; tlm[5] = 0;
      st->cur_x = 0; st->cur_y = 0; st->have_pos = 1;
    } else if (oplen == 2 && memcmp(op, "ET", 2) == 0) {
      /* end of text: next BT resets; do not emit stray newlines */
    } else if (oplen == 2 && memcmp(op, "Tf", 2) == 0) {
      /* two args: font name (pending_font) and size */
      if (pending_count >= 1) {
        st->font_size = pending_num[pending_count - 1];
      }
      if (pending_font[0]) {
        npdf_text_font_destroy(&st->font);
        npdf_resolve_font(st->doc, st->resources, pending_font, &st->font);
      }
    } else if ((oplen == 2 && memcmp(op, "Td", 2) == 0) ||
               (oplen == 2 && memcmp(op, "TD", 2) == 0)) {
      if (pending_count >= 2) {
        tlm[4] += pending_num[pending_count - 2];
        tlm[5] += pending_num[pending_count - 1];
        st->cur_x = tlm[4];
        st->cur_y = tlm[5];
        st->have_pos = 1;
        npdf_text_move(st, tlm[5]);
      }
    } else if (oplen == 2 && memcmp(op, "Tm", 2) == 0) {
      if (pending_count >= 6) {
        tlm[0] = pending_num[pending_count - 6];
        tlm[1] = pending_num[pending_count - 5];
        tlm[2] = pending_num[pending_count - 4];
        tlm[3] = pending_num[pending_count - 3];
        tlm[4] = pending_num[pending_count - 2];
        tlm[5] = pending_num[pending_count - 1];
        st->cur_x = tlm[4];
        st->cur_y = tlm[5];
        st->have_pos = 1;
        npdf_text_move(st, tlm[5]);
      }
    } else if (oplen == 2 && memcmp(op, "T*", 2) == 0) {
      tlm[5] -= 1.0 * (st->font_size > 0 ? st->font_size : 12);
      st->cur_x = tlm[4];
      st->cur_y = tlm[5];
      npdf_text_move(st, tlm[5]);
    } else if (oplen == 1 && op[0] == '"') {
      /* " aw ac string : line break + show */
      tlm[5] -= 1.0 * (st->font_size > 0 ? st->font_size : 12);
      st->cur_x = tlm[4];
      st->cur_y = tlm[5];
      npdf_text_move(st, tlm[5]);
    }

    pending_count = 0;
    npdf_content_token_destroy(&tok);
  }
  return 1;
}

int npdf_page_extract_text(npdf_document *doc, const npdf_value *page_dict,
                           char **out_text, size_t *out_len) {
  *out_text = NULL;
  *out_len = 0;

  if (!page_dict || page_dict->kind != NPDF_VALUE_DICT) {
    return 0;
  }

  npdf_text_state st;
  memset(&st, 0, sizeof(st));
  npdf_text_font_init(&st.font);
  st.font_size = 12;
  st.doc = doc;
  st.resources = npdf_value_dict_get_const(page_dict, "Resources");

  const npdf_value *contents = npdf_value_dict_get_const(page_dict, "Contents");
  if (!contents) {
    npdf_text_font_destroy(&st.font);
    *out_text = (char *)calloc(1, 1);
    return 1;
  }

  if (contents->kind == NPDF_VALUE_STREAM) {
    npdf_decoded_stream dec =
        npdf_document_decode_stream(doc, contents, 0, 0);
    if (dec.success && dec.size > 0) {
      npdf_text_process(&st, dec.data, dec.size);
    }
    npdf_decoded_stream_destroy(&dec);
  } else if (contents->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object co = npdf_document_load_object(
        doc, contents->as.ref.object_number, contents->as.ref.generation);
    if (co.success && co.value.kind == NPDF_VALUE_STREAM) {
      npdf_decoded_stream dec = npdf_document_decode_stream(
          doc, &co.value, contents->as.ref.object_number,
          contents->as.ref.generation);
      if (dec.success && dec.size > 0) {
        npdf_text_process(&st, dec.data, dec.size);
      }
      npdf_decoded_stream_destroy(&dec);
    }
    npdf_resolved_object_destroy(&co);
  } else if (contents->kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(contents);
    for (size_t i = 0; i < n; ++i) {
      const npdf_value *item = npdf_value_array_get((npdf_value *)contents, i);
      if (!item || item->kind != NPDF_VALUE_REFERENCE) continue;
      npdf_resolved_object co = npdf_document_load_object(
          doc, item->as.ref.object_number, item->as.ref.generation);
      if (co.success && co.value.kind == NPDF_VALUE_STREAM) {
        npdf_decoded_stream dec = npdf_document_decode_stream(
            doc, &co.value, item->as.ref.object_number,
            item->as.ref.generation);
        if (dec.success && dec.size > 0) {
          npdf_text_process(&st, dec.data, dec.size);
        }
        npdf_decoded_stream_destroy(&dec);
      }
      npdf_resolved_object_destroy(&co);
    }
  }

  npdf_text_font_destroy(&st.font);
  /* Plain-text extraction shares the parser with positioned-run extraction,
   * so npdf_text_show() also populated st.runs.  The caller only takes st.out;
   * release every run and the backing array here instead of leaking them once
   * per text-show operation. */
  for (uint32_t i = 0; i < st.run_count; ++i) {
    free(st.runs[i].text);
  }
  free(st.runs);
  if (!st.out) {
    st.out = (char *)calloc(1, 1);
  }
  *out_text = st.out;
  *out_len = st.out_len;
  return 1;
}

int npdf_document_extract_page_text(npdf_document *doc, uint32_t index,
                                    char **out_text, size_t *out_len) {
  *out_text = NULL;
  *out_len = 0;
  npdf_value page;
  npdf_value_init(&page);
  if (!npdf_document_get_page(doc, index, &page)) {
    npdf_value_destroy(&page);
    return 0;
  }
  int ok = npdf_page_extract_text(doc, &page, out_text, out_len);
  npdf_value_destroy(&page);
  return ok;
}

void npdf_text_run_destroy(npdf_text_run *run) {
  if (!run) {
    return;
  }
  free(run->text);
  memset(run, 0, sizeof(*run));
}

int npdf_page_extract_text_runs(npdf_document *doc, const npdf_value *page_dict,
                                npdf_text_run **out, uint32_t *count) {
  *out = NULL;
  *count = 0;
  if (!page_dict || page_dict->kind != NPDF_VALUE_DICT) {
    return 0;
  }
  npdf_text_state st;
  memset(&st, 0, sizeof(st));
  npdf_text_font_init(&st.font);
  st.font_size = 12;
  st.doc = doc;
  st.resources = npdf_value_dict_get_const(page_dict, "Resources");

  const npdf_value *contents = npdf_value_dict_get_const(page_dict, "Contents");
  if (contents && contents->kind == NPDF_VALUE_STREAM) {
    npdf_decoded_stream dec = npdf_document_decode_stream(doc, contents, 0, 0);
    if (dec.success && dec.size > 0) {
      npdf_text_process(&st, dec.data, dec.size);
    }
    npdf_decoded_stream_destroy(&dec);
  } else if (contents && contents->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object co = npdf_document_load_object(
        doc, contents->as.ref.object_number, contents->as.ref.generation);
    if (co.success && co.value.kind == NPDF_VALUE_STREAM) {
      npdf_decoded_stream dec = npdf_document_decode_stream(
          doc, &co.value, contents->as.ref.object_number,
          contents->as.ref.generation);
      if (dec.success && dec.size > 0) {
        npdf_text_process(&st, dec.data, dec.size);
      }
      npdf_decoded_stream_destroy(&dec);
    }
    npdf_resolved_object_destroy(&co);
  } else if (contents && contents->kind == NPDF_VALUE_ARRAY) {
    size_t n = npdf_value_array_length(contents);
    for (size_t i = 0; i < n; ++i) {
      const npdf_value *item = npdf_value_array_get((npdf_value *)contents, i);
      if (!item || item->kind != NPDF_VALUE_REFERENCE) continue;
      npdf_resolved_object co = npdf_document_load_object(
          doc, item->as.ref.object_number, item->as.ref.generation);
      if (co.success && co.value.kind == NPDF_VALUE_STREAM) {
        npdf_decoded_stream dec = npdf_document_decode_stream(
            doc, &co.value, item->as.ref.object_number,
            item->as.ref.generation);
        if (dec.success && dec.size > 0) {
          npdf_text_process(&st, dec.data, dec.size);
        }
        npdf_decoded_stream_destroy(&dec);
      }
      npdf_resolved_object_destroy(&co);
    }
  }

  /* keep only runs that produced text */
  uint32_t keep = 0;
  for (uint32_t i = 0; i < st.run_count; ++i) {
    if (st.runs[i].text && st.runs[i].text[0]) {
      if (keep != i) st.runs[keep] = st.runs[i];
      keep++;
    } else {
      npdf_text_run_destroy(&st.runs[i]);
    }
  }
  free(st.out);
  npdf_text_font_destroy(&st.font);
  *out = st.runs;
  *count = keep;
  return 1;
}
