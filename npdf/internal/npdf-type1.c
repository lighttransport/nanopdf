/* SPDX-License-Identifier: Apache 2.0 */
/* Pure-C11 Type1 (PostScript) font program decoder + charstring interpreter.
 * Ports the algorithm from src/type1-parser.cc. */

#include "npdf-type1.h"

#include "npdf-safec.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Standard Adobe encoding (positions 0..255)                          */
/* ------------------------------------------------------------------ */
static const char* _Nullable const _Static kStandardEncoding[512] = {NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             "space",
                                             "exclam",
                                             "quotedbl",
                                             "numbersign",
                                             "dollar",
                                             "percent",
                                             "ampersand",
                                             "quoteright",
                                             "parenleft",
                                             "parenright",
                                             "asterisk",
                                             "plus",
                                             "comma",
                                             "hyphen",
                                             "period",
                                             "slash",
                                             "zero",
                                             "one",
                                             "two",
                                             "three",
                                             "four",
                                             "five",
                                             "six",
                                             "seven",
                                             "eight",
                                             "nine",
                                             "colon",
                                             "semicolon",
                                             "less",
                                             "equal",
                                             "greater",
                                             "question",
                                             "at",
                                             "A",
                                             "B",
                                             "C",
                                             "D",
                                             "E",
                                             "F",
                                             "G",
                                             "H",
                                             "I",
                                             "J",
                                             "K",
                                             "L",
                                             "M",
                                             "N",
                                             "O",
                                             "P",
                                             "Q",
                                             "R",
                                             "S",
                                             "T",
                                             "U",
                                             "V",
                                             "W",
                                             "X",
                                             "Y",
                                             "Z",
                                             "bracketleft",
                                             "backslash",
                                             "bracketright",
                                             "asciicircum",
                                             "underscore",
                                             "quoteleft",
                                             "a",
                                             "b",
                                             "c",
                                             "d",
                                             "e",
                                             "f",
                                             "g",
                                             "h",
                                             "i",
                                             "j",
                                             "k",
                                             "l",
                                             "m",
                                             "n",
                                             "o",
                                             "p",
                                             "q",
                                             "r",
                                             "s",
                                             "t",
                                             "u",
                                             "v",
                                             "w",
                                             "x",
                                             "y",
                                             "z",
                                             "braceleft",
                                             "bar",
                                             "braceright",
                                             "asciitilde",
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             "exclamdown",
                                             "cent",
                                             "sterling",
                                             "fraction",
                                             "yen",
                                             "florin",
                                             "section",
                                             "currency",
                                             "quotesingle",
                                             "quotedblleft",
                                             "guillemotleft",
                                             "guilsinglleft",
                                             "guilsinglright",
                                             "fi",
                                             "fl",
                                             NULL,
                                             "endash",
                                             "dagger",
                                             "daggerdbl",
                                             "periodcentered",
                                             NULL,
                                             "paragraph",
                                             "bullet",
                                             "quotesinglbase",
                                             "quotedblbase",
                                             "quotedblright",
                                             "guillemotright",
                                             "ellipsis",
                                             "perthousand",
                                             NULL,
                                             "questiondown",
                                             NULL,
                                             "grave",
                                             "acute",
                                             "circumflex",
                                             "tilde",
                                             "macron",
                                             "breve",
                                             "dotaccent",
                                             "dieresis",
                                             NULL,
                                             "ring",
                                             "cedilla",
                                             NULL,
                                             "hungarumlaut",
                                             "ogonek",
                                             "caron",
                                             "emdash",
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             "AE",
                                             NULL,
                                             "ordfeminine",
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             "Lslash",
                                             "Oslash",
                                             "OE",
                                             "ordmasculine",
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             "ae",
                                             NULL,
                                             NULL,
                                             "dotlessi",
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             "lslash",
                                             "oslash",
                                             "oe",
                                             "germandbls",
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL,
                                             NULL};

/* ------------------------------------------------------------------ */
/* Decryption (Adobe Type 1 XOR-with-feedback cipher)                  */
/* ------------------------------------------------------------------ */
#define kEexecKey ((uint16_t)55665)
#define kCharStringKey ((uint16_t)4330)
#define kCSStackLimit 48

__unsafe static int atoi_s(const void* _Unchecked s, int len);

__unsafe static char* _Nullable _Owned t1_strdup(const char* s) {
  const char *__bidi_indexable sv =
      __unsafe_null_terminated_to_indexable(s);
  size_t n = strlen(s) + 1;
  char* _Owned _Nullable copy = (char*)malloc(n);
  if (copy) {
    char *__bidi_indexable d = NPDF_VIEW(char *, copy, n);
    for (size_t i = 0; i < n; i++) d[i] = sv[i];
  }
  return copy;
}

/* strlen for a terminated string (unchecked view). */
static size_t t1_strlen(const char* s) {
  return strlen(s);
}

__unsafe static void t1_crypt(uint8_t* _Unchecked buf, uint32_t len,
                              uint16_t key) {
  uint8_t *__bidi_indexable b =
      NPDF_VIEW(uint8_t *, buf, len > 0 ? (size_t)len : 1);
  for (uint32_t i = 0; i < len; i++) {
    uint8_t cipher = b[i];
    uint8_t plain = (uint8_t)(cipher ^ (uint8_t)(key >> 8));
    key = (uint16_t)(((uint32_t)key + cipher) * 52845 + 22719);
    b[i] = plain;
  }
}

/* ------------------------------------------------------------------ */
/* PFA / PFB normalization                                             */
/* ------------------------------------------------------------------ */
__unsafe static uint8_t* _Unchecked _Nullable undo_pfb(
    const uint8_t* _Unchecked data, size_t size, size_t* out_size) {
  const uint8_t* _Unchecked src = data;
  if (size == 0) return NULL;
  if (src[0] != 0x80) { /* already PFA/ASCII */
    uint8_t* c = (uint8_t*)malloc(size);
    if (!c) return NULL;
    npdf_memcpy_bytes(c, src, size);
    *out_size = size;
    return c;
  }
  /* PFB: segments prefixed by 0x80 <type>; type 1 = ASCII, 2 = binary,
   * 3 = EOF. Concatenate payloads. */
  size_t cap = size, len = 0;
  uint8_t* out = (uint8_t*)malloc(cap ? cap : 1);
  if (!out) return NULL;
  size_t i = 0;
  while (i + 1 < size) {
    if (src[i] != 0x80) break;
    uint8_t type = src[i + 1];
    i += 2;
    if (type == 3) break; /* EOF */
    if (type != 1 && type != 2) break;
    /* length is a 4-byte little-endian integer */
    if (i + 4 > size) break;
    uint32_t seg = (uint32_t)src[i] | ((uint32_t)src[i + 1] << 8) |
                   ((uint32_t)src[i + 2] << 16) |
                   ((uint32_t)src[i + 3] << 24);
    i += 4;
    if (i + seg > size) seg = (uint32_t)(size - i);
    if (len + seg > cap) {
      size_t ncap = (len + seg) * 2;
      uint8_t* n = (uint8_t*)realloc(out, ncap);
      if (!n) {
        free(out);
        return NULL;
      }
      out = n;
      cap = ncap;
    }
    npdf_memcpy_bytes(out + len, src + i, seg);
    len += seg;
    i += seg;
  }
  *out_size = len;
  return out;
}

/* ------------------------------------------------------------------ */
/* CharString storage                                                  */
/* ------------------------------------------------------------------ */
typedef struct {
  char* _Unchecked name;   /* borrowed slice into t1->program */
  uint8_t* _Unchecked data; /* borrowed slice into t1->program */
  size_t len;
} t1_cs;
typedef struct {
  uint8_t* _Unchecked data; /* borrowed slice into t1->program */
  size_t len;
} t1_subr;

struct npdf_type1 {
  /* Owns the decrypted eexec program. Charstring/subroutine data fields are
   * non-owning slices into this buffer. */
  uint8_t* _Owned _Nullable program;
  size_t program_capacity;
  t1_cs* _Owned _Nullable cs;
  size_t ncs, capcs;
  t1_subr* _Owned _Nullable subrs;
  size_t nsubrs, capsubrs;
  char* _Unchecked encoding[256]; /* borrowed: standard literals or enc_alloc */
  char* _Owned _Nullable _Unchecked enc_alloc[256];
  double font_matrix_scale;
  int default_width;
  int nominal_width;
  int lenIV;
};

__unsafe static int push_cs(npdf_type1* t1, char* _Unchecked name,
                            uint8_t* _Unchecked data, size_t len) {
  if (t1->ncs >= t1->capcs) {
    size_t nc = t1->capcs ? t1->capcs * 2 : 32;
    /* t1_cs holds borrowed slice pointers: grow with calloc and move, not
     * realloc (Safe-C rejects realloc that would leave garbage pointers). */
    t1_cs* _Unchecked n = (t1_cs*)calloc(nc, sizeof(t1_cs));
    if (!n) return 0;
    if (t1->ncs && t1->cs) {
      t1_cs *__bidi_indexable old =
          NPDF_VIEW(t1_cs *, t1->cs, t1->capcs ? t1->capcs : 1);
      for (size_t i = 0; i < t1->ncs && i < t1->capcs; ++i) n[i] = old[i];
    }
    free(t1->cs);
    t1->cs = n;
    t1->capcs = nc;
  }
  t1_cs *__bidi_indexable arr =
      NPDF_VIEW(t1_cs *, t1->cs, t1->capcs ? t1->capcs : 1);
  arr[t1->ncs].name = name;
  arr[t1->ncs].data = data;
  arr[t1->ncs].len = len;
  t1->ncs++;
  return 1;
}

__unsafe static int find_cs(const npdf_type1* t1, const char* _Nullable _Unchecked name) {
  if (!t1->ncs || !t1->cs || !name) return -1;
  t1_cs *__bidi_indexable arr =
      NPDF_VIEW(t1_cs *, t1->cs, t1->capcs ? t1->capcs : t1->ncs);
  const char *__bidi_indexable nm =
      __unsafe_null_terminated_to_indexable(
          __unsafe_forge_null_terminated(const char *, name));
  for (size_t i = 0; i < t1->ncs; i++) {
    const char *__bidi_indexable an =
        __unsafe_null_terminated_to_indexable(
            __unsafe_forge_null_terminated(const char *, arr[i].name));
    size_t k = 0;
    while (nm[k] && nm[k] == an[k]) k++;
    if (nm[k] == an[k]) return (int)i;
  }
  return -1;
}

__unsafe static int ensure_subr(npdf_type1* t1, size_t index) {
  if (index >= t1->capsubrs) {
    size_t capacity = t1->capsubrs ? t1->capsubrs : 32;
    while (capacity <= index) {
      if (capacity > SIZE_MAX / 2) return 0;
      capacity *= 2;
    }
    if (capacity > SIZE_MAX / sizeof(t1_subr)) return 0;
    t1_subr* _Unchecked grown = (t1_subr*)calloc(capacity, sizeof(t1_subr));
    if (!grown) return 0;
    if (t1->nsubrs && t1->subrs) {
      t1_subr *__bidi_indexable old =
          NPDF_VIEW(t1_subr *, t1->subrs, t1->capsubrs ? t1->capsubrs : 1);
      for (size_t i = 0; i < t1->nsubrs && i < t1->capsubrs; ++i)
        grown[i] = old[i];
    }
    free(t1->subrs);
    t1->subrs = grown;
    t1->capsubrs = capacity;
  }
  if (index >= t1->nsubrs) {
    size_t added = index + 1 - t1->nsubrs;
    t1_subr *__bidi_indexable arr =
        NPDF_VIEW(t1_subr *, t1->subrs, t1->capsubrs ? t1->capsubrs : 1);
    for (size_t i = 0; i < added; i++)
      arr[t1->nsubrs + i] = (t1_subr){NULL, 0};
    t1->nsubrs = index + 1;
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* Decrypt a charstring / subr body (lenIV already stripped)          */
/* ------------------------------------------------------------------ */
__unsafe static void extract_cs_in_place(uint8_t* _Unchecked src, int count,
                                         int lenIV, size_t* out_len,
                                         uint8_t* _Unchecked _Nullable *out) {
  uint8_t* _Unchecked s =
      NPDF_VIEW(uint8_t*, src,
                                    count > 0 ? (size_t)count : 1);
  *out = NULL;
  *out_len = 0;
  if (count <= 0) return;
  if (lenIV == -1) {
    *out_len = (size_t)count;
    *out = s;
    return;
  }
  t1_crypt(s, (uint32_t)count, kCharStringKey);
  int skip = (lenIV < count) ? lenIV : count;
  int actual = count - skip;
  if (actual <= 0) return;
  *out_len = (size_t)actual;
  *out = s + skip;
}

/* ------------------------------------------------------------------ */
/* Small scanner helpers                                               */
/* ------------------------------------------------------------------ */
static int is_ps_space(char c) {
  unsigned char u = (unsigned char)c;
  return u == ' ' || u == '\t' || u == '\n' || u == '\r' || u == '\f' ||
         u == '\0';
}
static int is_delim(char c) {
  return c == '/' || c == '(' || c == ')' || c == '<' || c == '>' || c == '[' ||
         c == ']' || c == '{' || c == '}';
}
/* Find `name` as a delimited token in the raw program buffer. Returns the
 * byte offset just past the match, or -1. (An offset keeps the Safe-C checker
 * from inferring string attributes on the returned pointer.) */
__unsafe static long find_name(const void* _Unchecked data_v, size_t size,
                               const char* name) {
  const char* data = (const char*)data_v;
  size_t nl = strlen(name);
  if (nl == 0 || size < nl) return -1;
  const char *__bidi_indexable dv = NPDF_VIEW(const char *, data, size);
  const char *__bidi_indexable nv = __null_terminated_to_indexable(name);
  for (size_t pos = 0; pos + nl <= size; pos++) {
    if ((unsigned char)dv[pos] != (unsigned char)nv[0]) continue;
    int same = 1;
    for (size_t k = 0; k < nl; k++) {
      if (dv[pos + k] != nv[k]) {
        same = 0;
        break;
      }
    }
    if (!same) continue;
    char n = (pos + nl < size) ? dv[pos + nl] : '\0';
    if (is_ps_space(n) || is_delim(n) || n == '\0')
      return (long)(pos + nl);
  }
  return -1;
}
static long parse_int(const char *__bidi_indexable s, size_t len, int* out) {
  size_t pos = 0;
  while (pos < len && is_ps_space(s[pos])) pos++;
  int neg = 0;
  if (pos < len && s[pos] == '-') {
    neg = 1;
    pos++;
  } else if (pos < len && s[pos] == '+') {
    pos++;
  }
  if (pos >= len || s[pos] < '0' || s[pos] > '9') return -1;
  long v = 0;
  while (pos < len && s[pos] >= '0' && s[pos] <= '9') {
    v = v * 10 + (s[pos] - '0');
    pos++;
  }
  *out = (int)(neg ? -v : v);
  return (long)pos;
}
static long parse_real(const char *__bidi_indexable s, size_t len, double* out) {
  size_t pos = 0;
  while (pos < len && is_ps_space(s[pos])) pos++;
  size_t start = pos;
  if (pos < len && (s[pos] == '-' || s[pos] == '+')) pos++;
  int digits = 0;
  while (pos < len && s[pos] >= '0' && s[pos] <= '9') {
    pos++;
    digits = 1;
  }
  if (pos < len && s[pos] == '.') {
    pos++;
    while (pos < len && s[pos] >= '0' && s[pos] <= '9') {
      pos++;
      digits = 1;
    }
  }
  if (!digits) return -1;
  char tmp[64];
  size_t n = pos - start;
  if (n >= sizeof(tmp)) return -1;
  for (size_t i = 0; i < n; i++) tmp[i] = s[start + i];
  tmp[n] = '\0';
  *out = strtod(tmp, NULL);
  return (long)pos;
}

/* ------------------------------------------------------------------ */
/* Charstring interpreter                                              */
/* ------------------------------------------------------------------ */
typedef struct {
  npdf_t1_point* _Owned _Nullable pts;
  int num_pts, cap_pts;
  int* _Owned _Nullable ends;
  int num_contours, cap_contours;
  double stack[kCSStackLimit];
  int sp;
  double x, y;
  int started;
  int width_set;
  int width;
  int flex_active;
  double flex_x[7], flex_y[7];
  int flex_on[7];
  int flex_count;
  double other_results[24];
  int other_sp;
  const t1_subr* _Unchecked subrs;
  size_t nsubrs;
} t1_interp;

__unsafe static int ob_add(t1_interp* ti, double x, double y, int on) {
  if (ti->num_pts >= ti->cap_pts) {
    int nc = ti->cap_pts ? ti->cap_pts * 2 : 64;
    npdf_t1_point* _Unchecked n =
        (npdf_t1_point*)calloc((size_t)nc, sizeof(npdf_t1_point));
    if (!n) return -1;
    if (ti->num_pts > 0 && ti->pts) {
      npdf_t1_point *__bidi_indexable old =
          NPDF_VIEW(npdf_t1_point *, ti->pts,
                    ti->cap_pts ? (size_t)ti->cap_pts : 1);
      for (int i = 0; i < ti->num_pts && i < ti->cap_pts; ++i) n[i] = old[i];
    }
    free(ti->pts);
    ti->pts = n;
    ti->cap_pts = nc;
  }
  npdf_t1_point *__bidi_indexable pts =
      NPDF_VIEW(npdf_t1_point *, ti->pts,
                ti->cap_pts ? (size_t)ti->cap_pts : 1);
  pts[ti->num_pts].x = (int16_t)x;
  pts[ti->num_pts].y = (int16_t)y;
  pts[ti->num_pts].on_curve = on;
  ti->num_pts++;
  return 0;
}
__unsafe static int ob_end(t1_interp* ti) {
  if (ti->num_pts == 0) return 0;
  if (ti->num_contours >= ti->cap_contours) {
    int nc = ti->cap_contours ? ti->cap_contours * 2 : 16;
    int* _Unchecked n = (int*)calloc((size_t)nc, sizeof(int));
    if (!n) return -1;
    if (ti->num_contours > 0 && ti->ends) {
      int *__bidi_indexable old =
          NPDF_VIEW(int *, ti->ends,
                    ti->cap_contours ? (size_t)ti->cap_contours : 1);
      for (int i = 0; i < ti->num_contours && i < ti->cap_contours; ++i)
        n[i] = old[i];
    }
    free(ti->ends);
    ti->ends = n;
    ti->cap_contours = nc;
  }
  int *__bidi_indexable ends =
      NPDF_VIEW(int *, ti->ends,
                ti->cap_contours ? (size_t)ti->cap_contours : 1);
  ends[ti->num_contours++] = ti->num_pts - 1;
  return 0;
}
static void close_contour(t1_interp* ti) {
  if (ti->started && ti->num_pts > 0) ob_end(ti);
  ti->started = 0;
}

static int run_cs(t1_interp* ti, const uint8_t* cs, uint32_t len,
                  int depth);

__unsafe static int run_cs(t1_interp* ti, const uint8_t* cs, uint32_t len,
                           int depth) {
  if (depth > 10) return -1;
  __unsafe {
  const uint8_t* _Unchecked c =
      NPDF_VIEW(const uint8_t*, cs, len ? len : 1);
  const uint8_t* _Unchecked end = c + len;
  while (c < end) {
    uint8_t b0 = *c++;
    if (b0 >= 32) {
      double val;
      if (b0 <= 246) {
        val = (double)((int)b0 - 139);
      } else if (b0 <= 250) {
        if (c >= end) return -1;
        val = (double)((int)b0 - 247) * 256 + *c++ + 108;
      } else if (b0 <= 254) {
        if (c >= end) return -1;
        val = -(double)((int)b0 - 251) * 256 - *c++ - 108;
      } else { /* b0 == 255: 32-bit integer */
        if (c + 3 >= end) return -1;
        int32_t v =
            (int32_t)(((uint32_t)c[0] << 24) | ((uint32_t)c[1] << 16) |
                      ((uint32_t)c[2] << 8) | (uint32_t)c[3]);
        c += 4;
        val = (double)v;
      }
      if (ti->sp < kCSStackLimit) ti->stack[ti->sp++] = val;
      continue;
    }
    if (b0 == 28) {
      if (c + 1 >= end) return -1;
      int16_t v = (int16_t)(((int)c[0] << 8) | c[1]);
      c += 2;
      if (ti->sp < kCSStackLimit) ti->stack[ti->sp++] = (double)v;
      continue;
    }

    if (b0 == 1 || b0 == 3) { /* hstem / vstem */
      ti->width_set = (ti->width_set || (ti->sp & 1)) ? 1 : ti->width_set;
      ti->sp = 0;
    } else if (b0 == 4) { /* vmoveto */
      if (!ti->width_set && ti->sp > 1) ti->width_set = 1;
      double dy = (ti->sp > 0) ? ti->stack[ti->sp - 1] : 0;
      ti->y += dy;
      if (!ti->flex_active) {
        close_contour(ti);
        ob_add(ti, ti->x, ti->y, 1);
        ti->started = 1;
      }
      ti->sp = 0;
    } else if (b0 == 5) { /* rlineto */
      for (int i = 0; i + 1 < ti->sp; i += 2) {
        ti->x += ti->stack[i];
        ti->y += ti->stack[i + 1];
        ob_add(ti, ti->x, ti->y, 1);
      }
      ti->sp = 0;
    } else if (b0 == 6) { /* hlineto */
      int horiz = 1;
      for (int i = 0; i < ti->sp; i++) {
        if (horiz)
          ti->x += ti->stack[i];
        else
          ti->y += ti->stack[i];
        ob_add(ti, ti->x, ti->y, 1);
        horiz = !horiz;
      }
      ti->sp = 0;
    } else if (b0 == 7) { /* vlineto */
      int horiz = 0;
      for (int i = 0; i < ti->sp; i++) {
        if (horiz)
          ti->x += ti->stack[i];
        else
          ti->y += ti->stack[i];
        ob_add(ti, ti->x, ti->y, 1);
        horiz = !horiz;
      }
      ti->sp = 0;
    } else if (b0 == 8) { /* rrcurveto */
      for (int i = 0; i + 5 < ti->sp; i += 6) {
        double x1 = ti->x + ti->stack[i];
        double y1 = ti->y + ti->stack[i + 1];
        double x2 = x1 + ti->stack[i + 2];
        double y2 = y1 + ti->stack[i + 3];
        ti->x = x2 + ti->stack[i + 4];
        ti->y = y2 + ti->stack[i + 5];
        ob_add(ti, x1, y1, 2);
        ob_add(ti, x2, y2, 2);
        ob_add(ti, ti->x, ti->y, 1);
      }
      ti->sp = 0;
    } else if (b0 == 9) { /* closepath */
      close_contour(ti);
      ti->sp = 0;
    } else if (b0 == 10) { /* callsubr */
      if (ti->sp < 1) break;
      int idx = (int)ti->stack[--ti->sp];
      const t1_subr* _Unchecked subs =
          NPDF_VIEW(const t1_subr*, ti->subrs,
                                        ti->nsubrs ? ti->nsubrs : 1);
      if (idx >= 0 && (size_t)idx < ti->nsubrs && subs[idx].data) {
        run_cs(ti, subs[idx].data, (uint32_t)subs[idx].len, depth + 1);
      }
    } else if (b0 == 11) { /* return */
      return 0;
    } else if (b0 == 12) { /* escape */
      if (c >= end) return -1;
      uint8_t b1 = *c++;
      if (b1 == 0) { /* dotsection */
        ti->sp = 0;
      } else if (b1 == 1 || b1 == 2) { /* vstem3 / hstem3 */
        ti->width_set = (ti->width_set || (ti->sp & 1)) ? 1 : ti->width_set;
        ti->sp = 0;
      } else if (b1 == 6) { /* seac */
        ti->sp = 0;
      } else if (b1 == 7) { /* sbw */
        if (ti->sp >= 4) {
          ti->x = ti->stack[ti->sp - 4];
          ti->y = ti->stack[ti->sp - 3];
          ti->width = (int)ti->stack[ti->sp - 2];
          ti->width_set = 1;
        }
        ti->sp = 0;
      } else if (b1 == 16) { /* callothersubr */
        if (ti->sp < 2) {
          ti->sp = 0;
          break;
        }
        int os = (int)ti->stack[ti->sp - 1];
        int nargs = (int)ti->stack[ti->sp - 2];
        if (nargs < 0) nargs = 0;
        int arg_start = ti->sp - 2 - nargs;
        if (arg_start < 0) {
          ti->sp = 0;
          break;
        }
        ti->sp = arg_start;
        ti->other_sp = 0;
        if (os == 1) {
          ti->flex_active = 1;
          ti->flex_count = 0;
          ti->flex_x[0] = ti->x;
          ti->flex_y[0] = ti->y;
          ti->flex_on[0] = 1;
          ti->flex_count = 1;
        } else if (os == 2) {
          if (ti->flex_active && ti->flex_count < 7) {
            int n = ti->flex_count;
            ti->flex_x[n] = ti->x;
            ti->flex_y[n] = ti->y;
            ti->flex_on[n] = (n == 3 || n == 6) ? 1 : 2;
            ti->flex_count++;
          }
        } else if (os == 3) {
          for (int i = 0; i < nargs && ti->other_sp < 24; ++i)
            ti->other_results[ti->other_sp++] = ti->stack[arg_start + i];
        } else if (os == 0) {
          if (ti->flex_active && ti->flex_count >= 7) {
            if (!ti->started) {
              if (ob_add(ti, ti->flex_x[0], ti->flex_y[0], 1) != 0) return -1;
              ti->started = 1;
            }
            for (int i = 1; i < 7; ++i)
              if (ob_add(ti, ti->flex_x[i], ti->flex_y[i], ti->flex_on[i]) != 0)
                return -1;
          }
          ti->flex_active = 0;
          ti->flex_count = 0;
          if (ti->other_sp < 24) ti->other_results[ti->other_sp++] = ti->y;
          if (ti->other_sp < 24) ti->other_results[ti->other_sp++] = ti->x;
        }
      } else if (b1 == 17) { /* pop */
        if (ti->other_sp > 0 && ti->sp < kCSStackLimit)
          ti->stack[ti->sp++] = ti->other_results[--ti->other_sp];
      } else if (b1 == 33) { /* setcurrentpoint */
        if (ti->sp >= 2) {
          ti->x = ti->stack[ti->sp - 2];
          ti->y = ti->stack[ti->sp - 1];
        }
        ti->sp = 0;
      } else if (b1 == 12) { /* div */
        if (ti->sp >= 2) {
          double d = ti->stack[ti->sp - 1], n = ti->stack[ti->sp - 2];
          ti->sp -= 2;
          ti->stack[ti->sp++] = (d != 0.0) ? n / d : 0.0;
        }
      } else {
        ti->sp = 0;
      }
    } else if (b0 == 13) { /* hsbw */
      if (ti->sp >= 2) {
        ti->x = ti->stack[ti->sp - 2];
        ti->y = 0;
        ti->width = (int)ti->stack[ti->sp - 1];
        ti->width_set = 1;
      }
      ti->sp = 0;
    } else if (b0 == 14) { /* endchar */
      close_contour(ti);
      ti->sp = 0;
      return 0;
    } else if (b0 == 21) { /* rmoveto */
      if (!ti->width_set && ti->sp > 2) ti->width_set = 1;
      double dx = (ti->sp >= 2) ? ti->stack[ti->sp - 2] : 0;
      double dy = (ti->sp >= 1) ? ti->stack[ti->sp - 1] : 0;
      ti->x += dx;
      ti->y += dy;
      if (!ti->flex_active) {
        close_contour(ti);
        ob_add(ti, ti->x, ti->y, 1);
        ti->started = 1;
      }
      ti->sp = 0;
    } else if (b0 == 22) { /* hmoveto */
      if (!ti->width_set && ti->sp > 1) ti->width_set = 1;
      double dx = (ti->sp >= 1) ? ti->stack[ti->sp - 1] : 0;
      ti->x += dx;
      if (!ti->flex_active) {
        close_contour(ti);
        ob_add(ti, ti->x, ti->y, 1);
        ti->started = 1;
      }
      ti->sp = 0;
    } else if (b0 == 30) { /* vhcurveto */
      int i = 0;
      while (i + 3 < ti->sp) {
        double x1 = ti->x;
        double y1 = ti->y + ti->stack[i];
        double x2 = x1 + ti->stack[i + 1];
        double y2 = y1 + ti->stack[i + 2];
        ti->x = x2 + ti->stack[i + 3];
        ti->y = y2;
        ob_add(ti, x1, y1, 2);
        ob_add(ti, x2, y2, 2);
        ob_add(ti, ti->x, ti->y, 1);
        i += 4;
      }
      ti->sp = 0;
    } else if (b0 == 31) { /* hvcurveto */
      int i = 0;
      while (i + 3 < ti->sp) {
        double x1 = ti->x + ti->stack[i];
        double y1 = ti->y;
        double x2 = x1 + ti->stack[i + 1];
        double y2 = y1 + ti->stack[i + 2];
        ti->x = x2;
        ti->y = y2 + ti->stack[i + 3];
        ob_add(ti, x1, y1, 2);
        ob_add(ti, x2, y2, 2);
        ob_add(ti, ti->x, ti->y, 1);
        i += 4;
      }
      ti->sp = 0;
    } else {
      ti->sp = 0;
    }

  } /* __unsafe run_cs */
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Load                                                                */
/* ------------------------------------------------------------------ */
__unsafe npdf_type1* _Nullable _Owned npdf_type1_load(const uint8_t* data,
                                                      size_t size) {
  if (!data || size == 0) return NULL;
  size_t pfa_size = 0;
  uint8_t* _Unchecked pfa = undo_pfb(data, size, &pfa_size);
  if (!pfa) return NULL;

  /* Find eexec and decrypt */
  long eexec_off = find_name((const void* _Unchecked)pfa, pfa_size, "eexec");
  if (eexec_off < 0) {
    free(pfa);
    return NULL;
  }

  const char *__bidi_indexable pfa_v =
      NPDF_VIEW(const char *, pfa, pfa_size ? pfa_size : 1);
  const char *__bidi_indexable p = pfa_v + (size_t)eexec_off;
  const char *__bidi_indexable end = pfa_v + pfa_size;
  while (p < end && is_ps_space(*p)) p++;
  if (p >= end) {
    free(pfa);
    return NULL;
  }

  /* hex (PFA) vs binary (PFB) */
  int is_hex = 1;
  size_t hex_digits = 0;
  for (size_t i = 0; i < (size_t)(end - p) && i < 256; i++) {
    unsigned char c = (unsigned char)p[i];
    if (is_ps_space((char)c)) continue;
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
        (c >= 'A' && c <= 'F')) {
      hex_digits++;
      continue;
    }
    is_hex = 0;
    break;
  }
  if (hex_digits < 16) is_hex = 0;

  uint8_t* binary;
  size_t bin_len, binary_capacity;
  if (is_hex) {
    size_t cap = (end - p) / 2 + 1;
    binary = (uint8_t*)malloc(cap ? cap : 1);
    if (!binary) {
      free(pfa);
      return NULL;
    }
    bin_len = 0;
    const char *__bidi_indexable hp = p;
    while (hp < end) {
      while (hp < end && is_ps_space(*hp)) hp++;
      if (hp >= end) break;
      char hi = *hp++;
      while (hp < end && is_ps_space(*hp)) hp++;
      if (hp >= end) break;
      char lo = *hp++;
      int h = 0, l = 0;
      if (hi >= '0' && hi <= '9')
        h = hi - '0';
      else if (hi >= 'a' && hi <= 'f')
        h = hi - 'a' + 10;
      else if (hi >= 'A' && hi <= 'F')
        h = hi - 'A' + 10;
      if (lo >= '0' && lo <= '9')
        l = lo - '0';
      else if (lo >= 'a' && lo <= 'f')
        l = lo - 'a' + 10;
      else if (lo >= 'A' && lo <= 'F')
        l = lo - 'A' + 10;
      else
        break;
      if (bin_len + 1 > cap) {
        cap *= 2;
        uint8_t* n = (uint8_t*)realloc(binary, cap);
        if (!n) {
          free(binary);
          free(pfa);
          return NULL;
        }
        binary = n;
      }
      binary[bin_len++] = (uint8_t)((h << 4) | l);
    }
    binary_capacity = cap;
  } else {
    bin_len = (size_t)(end - p);
    binary = (uint8_t*)malloc(bin_len ? bin_len : 1);
    if (!binary) {
      free(pfa);
      return NULL;
    }
    npdf_memcpy_bytes(binary, p, bin_len);
    binary_capacity = bin_len ? bin_len : 1;
  }

  t1_crypt(binary, (uint32_t)bin_len, kEexecKey);
  size_t decrypted_offset = 0;
  if (bin_len > 4) {
    /* The first four eexec bytes are random cipher warm-up. Parsing can start
     * after them directly; shifting the entire decrypted font was a needless
     * large copy and a visible WASM startup cost for embedded Type1 fonts. */
    decrypted_offset = 4;
    bin_len -= 4;
  }

  npdf_type1* t1 = (npdf_type1*)calloc(1, sizeof(npdf_type1));
  if (!t1) {
    free(binary);
    free(pfa);
    return NULL;
  }
  t1->program = binary;
  t1->program_capacity = binary_capacity;
  t1->default_width = 0;
  t1->nominal_width = 0;
  t1->lenIV = 4;
  t1->font_matrix_scale = 0.001;
  for (int i = 0; i < 256; i++) {
    const char *enc_name = kStandardEncoding[i];
    t1->encoding[i] =
        enc_name
            ? (char *_Unchecked)__unsafe_forge_single(char *, enc_name)
            : NULL;
  }

  const char* _Unchecked dec =
      (const char* _Unchecked)binary + decrypted_offset;
  const char* _Unchecked dec_end = dec + bin_len;
  const char *__bidi_indexable bin_v =
      NPDF_VIEW(const char *, binary, binary_capacity ? binary_capacity : 1);
  const char *__bidi_indexable dec_v = bin_v + decrypted_offset;

  /* Pass A: lenIV / defaultwidthx / nominalwidthx / FontMatrix / Encoding */
  const char* _Unchecked q;
  long q_off;
  if ((q_off = find_name(dec, bin_len, "/lenIV")) >= 0 &&
      (size_t)q_off < bin_len) {
    int v = 0;
    long noff = parse_int(dec_v + (size_t)q_off, bin_len - (size_t)q_off, &v);
    if (noff >= 0 && v >= -1) t1->lenIV = v;
  }
  if ((q_off = find_name(dec, bin_len, "/defaultwidthx")) >= 0 &&
      (size_t)q_off < bin_len) {
    int v = 0;
    long noff = parse_int(dec_v + (size_t)q_off, bin_len - (size_t)q_off, &v);
    if (noff >= 0) t1->default_width = v;
  }
  if ((q_off = find_name(dec, bin_len, "/nominalwidthx")) >= 0 &&
      (size_t)q_off < bin_len) {
    int v = 0;
    long noff = parse_int(dec_v + (size_t)q_off, bin_len - (size_t)q_off, &v);
    if (noff >= 0) t1->nominal_width = v;
  }
  /* Font dictionaries normally precede eexec; private dictionaries may
   * override them. Scan both bounded regions, never the binary charstrings. */
  for (int region = 0; region < 2; ++region) {
    const char *__bidi_indexable base_v = region ? dec_v : pfa_v;
    const char *base = region ? dec : (const char *)pfa;
    size_t length =
        region ? bin_len : (size_t)eexec_off;
    if ((q_off = find_name(base, length, "/FontMatrix")) >= 0) {
      size_t qi = (size_t)q_off;
      while (qi < length && is_ps_space(base_v[qi])) ++qi;
      if (qi < length && base_v[qi] == '[') {
        ++qi;
        double scale;
        long roff = parse_real(base_v + qi, length - qi, &scale);
        if (roff >= 0 && scale > 0)
          t1->font_matrix_scale = scale;
      }
    }
    if ((q_off = find_name(base, length, "/Encoding")) >= 0) {
      size_t qi = (size_t)q_off;
      while (qi < length && is_ps_space(base_v[qi])) ++qi;
      int array = qi < length && base_v[qi] == '[';
      int code = 0;
      if (array) ++qi;
      while (qi < length) {
        while (qi < length && is_ps_space(base_v[qi])) ++qi;
        if (array && qi < length && base_v[qi] == ']') break;
        if (!array) {
          if (length - qi >= 3 &&
              !npdf_memcmp_bytes(base_v + qi, "dup", 3) &&
              (length - qi == 3 || is_ps_space(base_v[qi + 3]))) {
            qi += 3;
            long noff = parse_int(base_v + qi, length - qi, &code);
            if (noff < 0) continue;
            qi += (size_t)noff;
            while (qi < length && is_ps_space(base_v[qi])) ++qi;
          } else {
            ++qi;
            continue;
          }
        }
        if (qi < length && base_v[qi] == '/') {
          size_t name_start = qi + 1;
          size_t qend = name_start;
          while (qend < length && !is_ps_space(base_v[qend]) &&
                 !is_delim(base_v[qend])) ++qend;
          if (code >= 0 && code < 256) {
            size_t n = qend - name_start;
            char* copy = (char*)malloc(n + 1);
            if (copy) {
              npdf_memcpy_bytes(copy, base_v + name_start, n);
              copy[n] = 0;
              free(t1->enc_alloc[code]);
              t1->enc_alloc[code] = copy;
              t1->encoding[code] = copy;
            }
          }
          qi = qend;
          if (array) ++code;
        } else if (qi < length)
          ++qi;
      }
    }
  }

  /* Pass B: Subrs + CharStrings via RD/-| binary extraction */
  int in_cs = 0, in_sub = 0;
  char pending_name[256];
  pending_name[0] = '\0';
  int pending_count = -1, pending_sub = -1;
  enum { kNormal, kWantRD } state = kNormal;
  int paren = 0;
  const char* dp = dec;
  uint8_t* packed = binary;
  while (dp < dec_end) {
    while (dp < dec_end && is_ps_space(*dp)) dp++;
    if (dp >= dec_end) break;
    if (*dp == '(') {
      paren++;
      dp++;
      while (dp < dec_end && paren > 0) {
        if (*dp == '\\' && dp + 1 < dec_end) {
          dp += 2;
          continue;
        }
        if (*dp == '(')
          paren++;
        else if (*dp == ')')
          paren--;
        dp++;
      }
      continue;
    }
    char token[64];
    size_t tl = 0;
    token[0] = '\0';
    if (*dp == '/') {
      token[tl++] = *dp++;
      while (dp < dec_end && !is_ps_space(*dp) && !is_delim(*dp) && tl < 63)
        token[tl++] = *dp++;
    } else if (*dp == '<' || *dp == '>' || *dp == '[' || *dp == ']' ||
               *dp == '{' || *dp == '}') {
      token[tl++] = *dp++;
      if (tl == 1 && token[0] == '<' && dp < dec_end && *dp == '<') {
        token[tl++] = *dp++;
      } else if (tl == 1 && token[0] == '>' && dp < dec_end && *dp == '>') {
        token[tl++] = *dp++;
      }
    } else {
      while (dp < dec_end && !is_ps_space(*dp) && !is_delim(*dp) && tl < 63)
        token[tl++] = *dp++;
    }
    token[tl] = '\0';
    if (tl == 0) {
      dp++;
      continue;
    }

    if (state == kWantRD && pending_count >= 0) {
      if (strcmp(token, "RD") == 0 || strcmp(token, "-|") == 0) {
        if (dp < dec_end && is_ps_space(*dp)) dp++;
        int count = pending_count;
        if (dp + count <= dec_end) {
          if (in_cs && pending_name[0]) { /* glyph */
            size_t ol;
            uint8_t* _Unchecked od = NULL;
            uint8_t* _Unchecked _Nullable od_slot[1] = {NULL};
            extract_cs_in_place((uint8_t*)dp, count, t1->lenIV, &ol, od_slot);
            od = od_slot[0];
            if (pending_name[0] && od) {
              uint8_t* entry_start = packed;
              npdf_memmove_bytes(packed, od, ol);
              uint8_t* stored_data = packed;
              packed += ol;
              size_t name_size = strlen(pending_name) + 1;
              npdf_memcpy_bytes(packed, pending_name, name_size);
              char* stored_name = (char*)packed;
              packed += name_size;
              if (!push_cs(t1, stored_name, stored_data, ol)) {
                packed = entry_start;
              }
            }
          } else if (in_sub && pending_sub >= 0) {
            size_t idx = (size_t)pending_sub;
            if (ensure_subr(t1, idx)) {
              size_t ol;
              uint8_t* _Unchecked od = NULL;
              uint8_t* _Unchecked _Nullable od_slot[1] = {NULL};
              extract_cs_in_place((uint8_t*)dp, count, t1->lenIV, &ol, od_slot);
              od = od_slot[0];
              if (od) {
                npdf_memmove_bytes(packed, od, ol);
                t1_subr *__bidi_indexable subs =
                    NPDF_VIEW(t1_subr *, t1->subrs,
                              t1->capsubrs ? t1->capsubrs : 1);
                subs[idx].data = packed;
                subs[idx].len = ol;
                packed += ol;
              }
            }
          }
        }
        if (dp + pending_count <= dec_end)
          dp += pending_count;
        else
          dp = dec_end;
        pending_count = -1;
        pending_name[0] = '\0';
        pending_sub = -1;
        state = kNormal;
        continue;
      }
      state = kNormal;
      pending_count = -1;
      pending_name[0] = '\0';
      pending_sub = -1;
    }

    if (strcmp(token, "/CharStrings") == 0) {
      in_cs = 1;
      in_sub = 0;
    } else if (strcmp(token, "/Subrs") == 0) {
      in_sub = 1;
      in_cs = 0;
    } else if (strcmp(token, "end") == 0) {
      in_cs = 0;
      in_sub = 0;
    } else if (strcmp(token, "dup") == 0 && in_sub) {
      pending_sub = -1;
      while (dp < dec_end && is_ps_space(*dp)) dp++;
      if (dp < dec_end && *dp >= '0' && *dp <= '9') {
        const char* ns = dp;
        while (dp < dec_end && *dp >= '0' && *dp <= '9') dp++;
        pending_sub = atoi_s(ns, (int)(dp - ns));
      }
    } else if (token[0] == '/' && in_cs) {
      size_t nl = tl - 1;
      if (nl >= sizeof(pending_name)) nl = sizeof(pending_name) - 1;
      npdf_memcpy_bytes(pending_name, token + 1, nl);
      pending_name[nl] = '\0';
      pending_count = -1;
      pending_sub = -1;
      state = kNormal;
    } else {
      int is_int = 1;
      for (size_t k = 0; k < tl; k++) {
        if (token[k] < '0' || token[k] > '9') {
          is_int = 0;
          break;
        }
      }
      if (is_int && (in_cs || in_sub)) {
        pending_count = atoi_s(token, (int)tl);
        state = kWantRD;
      }
    }
  }

  free(pfa);
  if (t1->ncs == 0) {
    npdf_type1_destroy(t1);
    return NULL;
  }

  /* Discard decrypted PostScript syntax and padding. All retained programs
   * were packed at the front, so a shrink leaves just the bytecode actually
   * needed for glyph interpretation. Adjust slice pointers if realloc moves. */
  size_t packed_size = (size_t)(packed - binary);
  if (packed_size > 0) {
    uintptr_t old_base = (uintptr_t)binary;
    uint8_t* smaller = (uint8_t*)realloc(binary, packed_size);
    if (smaller) {
      t1_cs *__bidi_indexable cs_arr =
          NPDF_VIEW(t1_cs *, t1->cs, t1->ncs ? t1->ncs : 1);
      t1_subr *__bidi_indexable sub_arr =
          NPDF_VIEW(t1_subr *, t1->subrs, t1->nsubrs ? t1->nsubrs : 1);
      for (size_t i = 0; i < t1->ncs; ++i) {
        size_t offset = (size_t)((uintptr_t)cs_arr[i].data - old_base);
        cs_arr[i].data = smaller + offset;
        offset = (size_t)((uintptr_t)cs_arr[i].name - old_base);
        cs_arr[i].name = (char*)(smaller + offset);
      }
      for (size_t i = 0; i < t1->nsubrs; ++i) {
        if (sub_arr[i].data) {
          size_t offset = (size_t)((uintptr_t)sub_arr[i].data - old_base);
          sub_arr[i].data = smaller + offset;
        }
      }
      t1->program = smaller;
      t1->program_capacity = packed_size;
    }
  }
  return t1;
}

/* atoi for fixed-length string */
__unsafe static int atoi_s(const void* _Unchecked sv, int len) {
  if (len <= 0) return 0;
  const char *__bidi_indexable s = NPDF_VIEW(const char *, sv, (size_t)len);
  int v = 0, neg = 0;
  int i = 0;
  if (i < len && s[i] == '-') {
    neg = 1;
    i++;
  }
  for (; i < len; i++) {
    if (s[i] >= '0' && s[i] <= '9') v = v * 10 + (s[i] - '0');
  }
  return neg ? -v : v;
}

__unsafe void npdf_type1_destroy(npdf_type1* t1) {
  if (!t1) return;
  free(_Take(t1->cs));
  free(_Take(t1->subrs));
  free(_Take(t1->program));
  for (int i = 0; i < 256; i++) free(_Take(t1->enc_alloc[i]));
  free(t1);
}

__unsafe static const char* _Unchecked t1_encoding_at(const npdf_type1* t1,
                                                      int code) {
  return __unsafe_forge_single(const char*, t1->encoding[code]);
}

int npdf_type1_glyph_name(const npdf_type1* t1, int code,
                          const char* _Unchecked *name) {
  int ok = 0;
  __unsafe {
    const char* _Unchecked n = t1_encoding_at(t1, code);
    if (n && n[0] != '\0') {
      *name = n;
      ok = 1;
    }
  }
  return ok;
}

__unsafe int npdf_type1_set_glyph_name(npdf_type1* t1, int code,
                                       const char* name) {
  if (!t1 || code < 0 || code > 255 || !name || !name[0]) return 0;
  char* copy = t1_strdup(name);
  if (!copy) return 0;
  free(t1->enc_alloc[code]);
  t1->enc_alloc[code] = copy;
  t1->encoding[code] = copy;
  return 1;
}

double npdf_type1_font_scale(const npdf_type1* t1) {
  return (t1 && t1->font_matrix_scale != 0.0) ? fabs(t1->font_matrix_scale)
                                              : 0.001;
}

int npdf_type1_glyph_outline_for_code(const npdf_type1* t1,
                                      int code,
                                      npdf_t1_outline* out) {
  if (!t1 || code < 0 || code > 255) return -1;
  const char *_Unchecked raw = t1_encoding_at(t1, code);
  if (!raw) return -1;
  return npdf_type1_glyph_outline(t1, raw, out);
}

__unsafe int npdf_type1_glyph_outline(const npdf_type1* t1,
                                      const char *_Nullable _Unchecked name,
                                      npdf_t1_outline* out) {
  npdf_memset_bytes(out, 0, sizeof(*out));
  if (!t1 || !name) return -1;
  int idx = find_cs(t1, name);
  if (idx < 0) return -1;
  t1_cs *__bidi_indexable cs_arr =
      NPDF_VIEW(t1_cs *, t1->cs, t1->capcs ? t1->capcs : t1->ncs);
  const uint8_t* _Unchecked cs = cs_arr[idx].data;
  size_t len = cs_arr[idx].len;
  if (len == 0) return -1;

  t1_interp ti;
  npdf_memset_bytes(&ti, 0, sizeof(ti));
  ti.subrs = t1->subrs;
  ti.nsubrs = t1->nsubrs;
  ti.width = t1->default_width;

  if (run_cs(&ti, cs, (uint32_t)len, 0) != 0) {
    free(ti.pts);
    free(ti.ends);
    return -1;
  }
  close_contour(&ti);
  if (ti.num_pts == 0) {
    free(ti.pts);
    free(ti.ends);
    return -1;
  }

  out->pts = ti.pts;
  out->num_pts = ti.num_pts;
  out->contour_ends = ti.ends;
  out->num_contours = ti.num_contours;
  out->advance = ti.width;
  return 0;
}

__unsafe void npdf_t1_outline_free(npdf_t1_outline* out) {
  if (!out) return;
  free(_Take(out->pts));
  free(_Take(out->contour_ends));
  npdf_memset_bytes(out, 0, sizeof(*out));
}

/* ------------------------------------------------------------------ */
/* Rasterization (fill outline to an alpha bitmap)                     */
/* ------------------------------------------------------------------ */
typedef struct {
  double x0, y0, x1, y1;
} t1_edge;

__unsafe static int add_edge(t1_edge* _Unchecked _Nullable *edges, int* n,
                             int* cap, double x0, double y0, double x1,
                             double y1) {
  if (y0 == y1) return 1;
  if (*n >= *cap) {
    int nc = *cap ? *cap * 2 : 256;
    t1_edge* _Unchecked ne = (t1_edge*)calloc((size_t)nc, sizeof(t1_edge));
    if (!ne) return 0;
    if (*n > 0 && *edges) {
      t1_edge *__bidi_indexable old =
          NPDF_VIEW(t1_edge *, *edges, *cap > 0 ? (size_t)*cap : 1);
      for (int i = 0; i < *n && i < *cap; ++i) ne[i] = old[i];
    }
    free(*edges);
    *edges = ne;
    *cap = nc;
  }
  t1_edge *__bidi_indexable arr =
      NPDF_VIEW(t1_edge *, *edges, *cap > 0 ? (size_t)*cap : 1);
  arr[*n].x0 = x0;
  arr[*n].y0 = y0;
  arr[*n].x1 = x1;
  arr[*n].y1 = y1;
  (*n)++;
  return 1;
}

static int flatten_cubic(double x0, double y0, double x1, double y1, double x2,
                         double y2, double x3, double y3, int depth,
                         t1_edge* _Unchecked _Nullable *edges, int* n, int* cap) {
  /* recursive subdivision until flat */
  double mx = (x0 + x1) * 0.5, my = (y0 + y1) * 0.5;
  double mmx = (x1 + x2) * 0.5, mmy = (y1 + y2) * 0.5;
  double mx2 = (x2 + x3) * 0.5, my2 = (y2 + y3) * 0.5;
  double cx = (mx + mmx) * 0.5, cy = (my + mmy) * 0.5;
  double cx2 = (mmx + mx2) * 0.5, cy2 = (mmy + my2) * 0.5;
  double ex = (cx + cx2) * 0.5, ey = (cy + cy2) * 0.5;
  double dx = fabs(x0 - ex) + fabs(x1 - cx) + fabs(x2 - cx2) + fabs(x3 - ex);
  double dy = fabs(y0 - ey) + fabs(y1 - cy) + fabs(y2 - cy2) + fabs(y3 - ey);
  if (dx + dy < 1.0 || depth >= 16) {
    return add_edge(edges, n, cap, x0, y0, x3, y3);
  }
  return flatten_cubic(x0, y0, mx, my, cx, cy, ex, ey, depth + 1, edges, n,
                       cap) &&
         flatten_cubic(ex, ey, cx2, cy2, mx2, my2, x3, y3, depth + 1, edges, n,
                       cap);
}

typedef struct {
  double x;
  int dir;
} t1_crossing;
__unsafe static int compare_crossing(const void* a, const void* b) {
  double ax = ((const t1_crossing* _Unchecked)a)->x;
  double bx = ((const t1_crossing* _Unchecked)b)->x;
  return ax < bx ? -1 : (ax > bx ? 1 : 0);
}

__unsafe void npdf_t1_rasterize(const npdf_t1_outline* out, double s,
                                int* gx0, int* gy0, int* gx1, int* gy1,
                                uint8_t* _Unchecked buf, int bw, int bh) {
  uint8_t* _Unchecked bu = buf;
  if (!out || out->num_pts == 0 || !gx0 || !gy0 || !gx1 || !gy1) return;
  npdf_t1_point *__bidi_indexable opts =
      NPDF_VIEW(npdf_t1_point *, out->pts, (size_t)out->num_pts);
  int *__bidi_indexable oends =
      NPDF_VIEW(int *, out->contour_ends,
                out->num_contours > 0 ? (size_t)out->num_contours : 1);
  double* sx = (double*)malloc((size_t)out->num_pts * sizeof(double));
  double* sy = (double*)malloc((size_t)out->num_pts * sizeof(double));
  if (!sx || !sy) {
    free(sx);
    free(sy);
    return;
  }
  double minx = 1e30, maxx = -1e30, miny = 1e30, maxy = -1e30;
  for (int i = 0; i < out->num_pts; i++) {
    double px = opts[i].x * s;
    double py = -opts[i].y * s; /* flip Y: font up -> bitmap down */
    sx[i] = px;
    sy[i] = py;
    if (px < minx) minx = px;
    if (px > maxx) maxx = px;
    if (py < miny) miny = py;
    if (py > maxy) maxy = py;
  }

  int bx0 = (int)floor(minx), by0 = (int)floor(miny);
  int bx1 = (int)ceil(maxx), by1 = (int)ceil(maxy);
  *gx0 = bx0;
  *gy0 = by0;
  *gx1 = bx1;
  *gy1 = by1;
  if (!buf || bw <= 0 || bh <= 0) {
    free(sx);
    free(sy);
    return;
  }

  /* Flatten all contours into edges (pixel space, Y down) */
  t1_edge* edges_slot[1] = {NULL};
  int ne_slot[1] = {0};
  int cap_slot[1] = {0};
  for (int c = 0; c < out->num_contours; c++) {
    int start = (c == 0) ? 0 : oends[c - 1] + 1;
    int eend = oends[c];
    double px0 = sx[start], py0 = sy[start];
    double curx = px0, cury = py0;
    /* off-curve accumulator */
    double offx[4], offy[4];
    int noff = 0;
    for (int k = start + 1; k <= eend; k++) {
      double x = sx[k], y = sy[k];
      int on = opts[k].on_curve == 1;
      if (on) {
        if (noff == 0) {
          if (!add_edge(edges_slot, ne_slot, cap_slot, curx, cury, x, y)) goto raster_done;
        } else if (noff == 1) {
          if (!flatten_cubic(curx, cury, offx[0], offy[0], offx[0], offy[0], x,
                             y, 0, edges_slot, ne_slot, cap_slot))
            goto raster_done;
        } else { /* 2 (or more) off: use last two as cubic controls */
          double c1x = offx[noff - 2], c1y = offy[noff - 2];
          double c2x = offx[noff - 1], c2y = offy[noff - 1];
          if (!flatten_cubic(curx, cury, c1x, c1y, c2x, c2y, x, y, 0,
                             edges_slot, ne_slot, cap_slot))
            goto raster_done;
        }
        curx = x;
        cury = y;
        noff = 0;
      } else {
        offx[noff] = x;
        offy[noff] = y;
        noff++;
        if (noff > 3) noff = 3;
      }
    }
    /* trailing off-curve points: close to start */
    if (noff > 0) {
      double c1x, c1y, c2x, c2y;
      if (noff == 1) {
        c1x = curx;
        c1y = cury;
        c2x = offx[0];
        c2y = offy[0];
      } else {
        c1x = offx[noff - 2];
        c1y = offy[noff - 2];
        c2x = offx[noff - 1];
        c2y = offy[noff - 1];
      }
      if (!flatten_cubic(curx, cury, c1x, c1y, c2x, c2y, px0, py0, 0,
                         edges_slot, ne_slot, cap_slot))
        goto raster_done;
    } else if (curx != px0 || cury != py0) {
      if (!add_edge(edges_slot, ne_slot, cap_slot, curx, cury, px0, py0)) goto raster_done;
    }
  }

  /* Supersampled nonzero-winding scan fill. Sorting edge intersections once
   * per subpixel row avoids testing every glyph edge for every pixel. */
  const int SS = 3; /* 3x3 = 9 coverage levels */
  t1_crossing* cross =
      ne_slot[0] > 0
          ? (t1_crossing*)malloc((size_t)ne_slot[0] * sizeof(t1_crossing))
          : NULL;
  uint16_t* coverage = (uint16_t*)calloc((size_t)bw, sizeof(uint16_t));
  if ((ne_slot[0] > 0 && !cross) || !coverage) {
    free(cross);
    free(coverage);
    goto raster_done;
  }
  for (int py = 0; py < bh; py++) {
    npdf_memset_bytes(coverage, 0, (size_t)bw * sizeof(uint16_t));
    for (int sy2 = 0; sy2 < SS; sy2++) {
      double yy = (double)(by0 + py) + (sy2 + 0.5) / SS;
      int nc = 0;
      t1_edge* _Unchecked edges = edges_slot[0];
      int ne = ne_slot[0];
      const t1_edge *__bidi_indexable edges_v =
          NPDF_VIEW(const t1_edge *, edges, ne > 0 ? (size_t)ne : 1);
      for (int e = 0; e < ne; ++e) {
        double y0 = edges_v[e].y0, y1 = edges_v[e].y1;
        if ((y0 <= yy && yy < y1) || (y1 <= yy && yy < y0)) {
          cross[nc].x = edges_v[e].x0 +
                        (yy - y0) / (y1 - y0) *
                            (edges_v[e].x1 - edges_v[e].x0);
          cross[nc].dir = y1 > y0 ? 1 : -1;
          nc++;
        }
      }
      qsort(cross, (size_t)nc, sizeof(t1_crossing), compare_crossing);
      int ci = 0, wind = 0;
      for (int pxc = 0; pxc < bw; pxc++) {
        for (int sx2 = 0; sx2 < SS; sx2++) {
          double xx = (double)(bx0 + pxc) + (sx2 + 0.5) / SS;
          while (ci < nc && cross[ci].x <= xx) wind += cross[ci++].dir;
          if (wind != 0) coverage[pxc]++;
        }
      }
    }
    uint8_t *__bidi_indexable buf_v =
        NPDF_VIEW(uint8_t *, buf, (size_t)bw * (size_t)bh);
    for (int pxc = 0; pxc < bw; pxc++) {
      buf_v[(size_t)py * (size_t)bw + (size_t)pxc] =
          (uint8_t)((coverage[pxc] * 255 + (SS * SS) / 2) / (SS * SS));
    }
  }
  free(cross);
  free(coverage);
raster_done:
  free(edges_slot[0]);
  free(sx);
  free(sy);
}

__unsafe size_t npdf_type1_memory_size(const npdf_type1* t1) {
  if (!t1) return 0;
  size_t bytes = sizeof(*t1) + t1->program_capacity +
                 t1->capcs * sizeof(t1_cs) + t1->capsubrs * sizeof(t1_subr);
  for (int i = 0; i < 256; i++)
    if (t1->enc_alloc[i])
      bytes +=
          strlen((const char* _Unchecked)__unsafe_forge_single(
                     const char*, t1->enc_alloc[i])) + 1;
  return bytes;
}
