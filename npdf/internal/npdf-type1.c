/* SPDX-License-Identifier: Apache 2.0 */
/* Pure-C11 Type1 (PostScript) font program decoder + charstring interpreter.
 * Ports the algorithm from src/type1-parser.cc. */

#include "npdf-type1.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Standard Adobe encoding (positions 0..255)                          */
/* ------------------------------------------------------------------ */
static const char* kStandardEncoding[512] = {NULL,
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

static int atoi_s(const char* s, int len);

static char* t1_strdup(const char* s) {
  size_t n = strlen(s) + 1;
  char* copy = (char*)malloc(n);
  if (copy) memcpy(copy, s, n);
  return copy;
}

static void t1_crypt(uint8_t* buf, uint32_t len, uint16_t key) {
  for (uint32_t i = 0; i < len; i++) {
    uint8_t cipher = buf[i];
    uint8_t plain = (uint8_t)(cipher ^ (uint8_t)(key >> 8));
    key = (uint16_t)(((uint32_t)key + cipher) * 52845 + 22719);
    buf[i] = plain;
  }
}

/* ------------------------------------------------------------------ */
/* PFA / PFB normalization                                             */
/* ------------------------------------------------------------------ */
static uint8_t* undo_pfb(const uint8_t* data, size_t size, size_t* out_size) {
  if (size == 0) return NULL;
  if (data[0] != 0x80) { /* already PFA/ASCII */
    uint8_t* c = (uint8_t*)malloc(size);
    if (!c) return NULL;
    memcpy(c, data, size);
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
    if (data[i] != 0x80) break;
    uint8_t type = data[i + 1];
    i += 2;
    if (type == 3) break; /* EOF */
    if (type != 1 && type != 2) break;
    /* length is a 4-byte little-endian integer */
    if (i + 4 > size) break;
    uint32_t seg = (uint32_t)data[i] | ((uint32_t)data[i + 1] << 8) |
                   ((uint32_t)data[i + 2] << 16) |
                   ((uint32_t)data[i + 3] << 24);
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
    memcpy(out + len, data + i, seg);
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
  char* name;
  uint8_t* data;
  size_t len;
} t1_cs;
typedef struct {
  uint8_t* data;
  size_t len;
} t1_subr;

struct npdf_type1 {
  /* Owns the decrypted eexec program. Charstring/subroutine data fields are
   * non-owning slices into this buffer. */
  uint8_t* program;
  size_t program_capacity;
  t1_cs* cs;
  size_t ncs, capcs;
  t1_subr* subrs;
  size_t nsubrs, capsubrs;
  char* encoding[256]; /* borrowed: either standard literals or enc_alloc */
  char* enc_alloc[256];
  double font_matrix_scale;
  int default_width;
  int nominal_width;
  int lenIV;
};

static int push_cs(npdf_type1* t1, char* name, uint8_t* data, size_t len) {
  if (t1->ncs >= t1->capcs) {
    size_t nc = t1->capcs ? t1->capcs * 2 : 32;
    t1_cs* n = (t1_cs*)realloc(t1->cs, nc * sizeof(t1_cs));
    if (!n) return 0;
    t1->cs = n;
    t1->capcs = nc;
  }
  t1->cs[t1->ncs].name = name;
  t1->cs[t1->ncs].data = data;
  t1->cs[t1->ncs].len = len;
  t1->ncs++;
  return 1;
}

static int find_cs(const npdf_type1* t1, const char* name) {
  for (size_t i = 0; i < t1->ncs; i++)
    if (strcmp(t1->cs[i].name, name) == 0) return (int)i;
  return -1;
}

static int ensure_subr(npdf_type1* t1, size_t index) {
  if (index >= t1->capsubrs) {
    size_t capacity = t1->capsubrs ? t1->capsubrs : 32;
    while (capacity <= index) {
      if (capacity > SIZE_MAX / 2) return 0;
      capacity *= 2;
    }
    if (capacity > SIZE_MAX / sizeof(t1_subr)) return 0;
    t1_subr* grown = (t1_subr*)realloc(t1->subrs, capacity * sizeof(t1_subr));
    if (!grown) return 0;
    t1->subrs = grown;
    t1->capsubrs = capacity;
  }
  if (index >= t1->nsubrs) {
    size_t added = index + 1 - t1->nsubrs;
    memset(t1->subrs + t1->nsubrs, 0, added * sizeof(t1_subr));
    t1->nsubrs = index + 1;
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* Decrypt a charstring / subr body (lenIV already stripped)          */
/* ------------------------------------------------------------------ */
static uint8_t* extract_cs_in_place(uint8_t* src, int count, int lenIV,
                                    size_t* out_len) {
  if (count <= 0) {
    *out_len = 0;
    return NULL;
  }
  if (lenIV == -1) {
    *out_len = (size_t)count;
    return src;
  }
  t1_crypt(src, (uint32_t)count, kCharStringKey);
  int skip = (lenIV < count) ? lenIV : count;
  int actual = count - skip;
  if (actual <= 0) {
    *out_len = 0;
    return NULL;
  }
  *out_len = (size_t)actual;
  return src + skip;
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
static const char* find_name(const char* data, size_t size, const char* name) {
  size_t nl = strlen(name);
  if (nl == 0 || size < nl) return NULL;
  const char* limit = data + size - nl;
  const char* p = data;
  while (p <= limit) {
    /* Type1 programs are commonly hundreds of KiB.  Calling strncmp at every
     * byte made each metadata lookup scan the whole program through libc.
     * First locate the uncommon leading byte, then compare only candidates. */
    p = (const char*)memchr(p, (unsigned char)name[0], (size_t)(limit - p) + 1);
    if (!p) break;
    if (memcmp(p, name, nl) == 0) {
      char n = (p + nl < data + size) ? p[nl] : '\0';
      if (is_ps_space(n) || is_delim(n) || n == '\0') return p + nl;
    }
    p++;
  }
  return NULL;
}
static int parse_int(const char** pp, const char* end, int* out) {
  const char* p = *pp;
  while (p < end && is_ps_space(*p)) p++;
  int neg = 0;
  if (p < end && *p == '-') {
    neg = 1;
    p++;
  } else if (p < end && *p == '+') {
    p++;
  }
  if (p >= end || *p < '0' || *p > '9') return 0;
  long v = 0;
  while (p < end && *p >= '0' && *p <= '9') {
    v = v * 10 + (*p - '0');
    p++;
  }
  *out = (int)(neg ? -v : v);
  *pp = p;
  return 1;
}

static int parse_real(const char** pp, const char* end, double* out) {
  const char* p = *pp;
  while (p < end && is_ps_space(*p)) p++;
  const char* start = p;
  if (p < end && (*p == '-' || *p == '+')) p++;
  int digits = 0;
  while (p < end && *p >= '0' && *p <= '9') {
    p++;
    digits = 1;
  }
  if (p < end && *p == '.') {
    p++;
    while (p < end && *p >= '0' && *p <= '9') {
      p++;
      digits = 1;
    }
  }
  if (!digits) return 0;
  char tmp[64];
  size_t n = (size_t)(p - start);
  if (n >= sizeof(tmp)) return 0;
  memcpy(tmp, start, n);
  tmp[n] = '\0';
  *out = strtod(tmp, NULL);
  *pp = p;
  return 1;
}

/* ------------------------------------------------------------------ */
/* Charstring interpreter                                              */
/* ------------------------------------------------------------------ */
typedef struct {
  npdf_t1_point* pts;
  int num_pts, cap_pts;
  int* ends;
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
  const t1_subr* subrs;
  size_t nsubrs;
} t1_interp;

static int ob_add(t1_interp* ti, double x, double y, int on) {
  if (ti->num_pts >= ti->cap_pts) {
    int nc = ti->cap_pts ? ti->cap_pts * 2 : 64;
    npdf_t1_point* n =
        (npdf_t1_point*)realloc(ti->pts, (size_t)nc * sizeof(npdf_t1_point));
    if (!n) return -1;
    ti->pts = n;
    ti->cap_pts = nc;
  }
  ti->pts[ti->num_pts].x = (int16_t)x;
  ti->pts[ti->num_pts].y = (int16_t)y;
  ti->pts[ti->num_pts].on_curve = on;
  ti->num_pts++;
  return 0;
}
static int ob_end(t1_interp* ti) {
  if (ti->num_pts == 0) return 0;
  if (ti->num_contours >= ti->cap_contours) {
    int nc = ti->cap_contours ? ti->cap_contours * 2 : 16;
    int* n = (int*)realloc(ti->ends, (size_t)nc * sizeof(int));
    if (!n) return -1;
    ti->ends = n;
    ti->cap_contours = nc;
  }
  ti->ends[ti->num_contours++] = ti->num_pts - 1;
  return 0;
}
static void close_contour(t1_interp* ti) {
  if (ti->started && ti->num_pts > 0) ob_end(ti);
  ti->started = 0;
}

static int run_cs(t1_interp* ti, const uint8_t* cs, uint32_t len, int depth);

static int run_cs(t1_interp* ti, const uint8_t* cs, uint32_t len, int depth) {
  if (depth > 10) return -1;
  const uint8_t* end = cs + len;
  while (cs < end) {
    uint8_t b0 = *cs++;
    if (b0 >= 32) {
      double val;
      if (b0 <= 246) {
        val = (double)((int)b0 - 139);
      } else if (b0 <= 250) {
        if (cs >= end) return -1;
        val = (double)((int)b0 - 247) * 256 + *cs++ + 108;
      } else if (b0 <= 254) {
        if (cs >= end) return -1;
        val = -(double)((int)b0 - 251) * 256 - *cs++ - 108;
      } else { /* b0 == 255: 32-bit integer */
        if (cs + 3 >= end) return -1;
        int32_t v =
            (int32_t)(((uint32_t)cs[0] << 24) | ((uint32_t)cs[1] << 16) |
                      ((uint32_t)cs[2] << 8) | (uint32_t)cs[3]);
        cs += 4;
        val = (double)v;
      }
      if (ti->sp < kCSStackLimit) ti->stack[ti->sp++] = val;
      continue;
    }
    if (b0 == 28) {
      if (cs + 1 >= end) return -1;
      int16_t v = (int16_t)(((int)cs[0] << 8) | cs[1]);
      cs += 2;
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
      if (idx >= 0 && (size_t)idx < ti->nsubrs && ti->subrs[idx].data) {
        run_cs(ti, ti->subrs[idx].data, (uint32_t)ti->subrs[idx].len,
               depth + 1);
      }
    } else if (b0 == 11) { /* return */
      return 0;
    } else if (b0 == 12) { /* escape */
      if (cs >= end) return -1;
      uint8_t b1 = *cs++;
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
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Load                                                                */
/* ------------------------------------------------------------------ */
npdf_type1* npdf_type1_load(const uint8_t* data, size_t size) {
  if (!data || size == 0) return NULL;
  size_t pfa_size = 0;
  uint8_t* pfa = undo_pfb(data, size, &pfa_size);
  if (!pfa) return NULL;

  /* Find eexec and decrypt */
  const char* eexec_pos = find_name((const char*)pfa, pfa_size, "eexec");
  if (!eexec_pos) {
    free(pfa);
    return NULL;
  }

  const char* p = eexec_pos;
  const char* end = (const char*)pfa + pfa_size;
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
    const char* hp = p;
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
    memcpy(binary, p, bin_len);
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
  for (int i = 0; i < 256; i++) t1->encoding[i] = (char*)kStandardEncoding[i];

  const char* dec = (const char*)binary + decrypted_offset;
  const char* dec_end = dec + bin_len;

  /* Pass A: lenIV / defaultwidthx / nominalwidthx / FontMatrix / Encoding */
  const char* q;
  if ((q = find_name(dec, bin_len, "/lenIV"))) {
    const char* pp = q;
    int v = 0;
    if (parse_int(&pp, dec_end, &v) && v >= -1) t1->lenIV = v;
  }
  if ((q = find_name(dec, bin_len, "/defaultwidthx"))) {
    const char* pp = q;
    int v = 0;
    if (parse_int(&pp, dec_end, &v)) t1->default_width = v;
  }
  if ((q = find_name(dec, bin_len, "/nominalwidthx"))) {
    const char* pp = q;
    int v = 0;
    if (parse_int(&pp, dec_end, &v)) t1->nominal_width = v;
  }
  /* Font dictionaries normally precede eexec; private dictionaries may
   * override them. Scan both bounded regions, never the binary charstrings. */
  for (int region = 0; region < 2; ++region) {
    const char* base = region ? dec : (const char*)pfa;
    size_t length = region ? bin_len : (size_t)(eexec_pos - (const char*)pfa);
    const char* end = base + length;
    if ((q = find_name(base, length, "/FontMatrix"))) {
      while (q < end && is_ps_space(*q)) ++q;
      if (q < end && *q++ == '[') {
        double scale;
        if (parse_real(&q, end, &scale) && scale > 0)
          t1->font_matrix_scale = scale;
      }
    }
    if ((q = find_name(base, length, "/Encoding"))) {
      while (q < end && is_ps_space(*q)) ++q;
      int array = q < end && *q == '[';
      int code = 0;
      if (array) ++q;
      while (q < end) {
        while (q < end && is_ps_space(*q)) ++q;
        if (array && q < end && *q == ']') break;
        if (!array) {
          if (end - q >= 3 && !memcmp(q, "dup", 3) &&
              (end - q == 3 || is_ps_space(q[3]))) {
            q += 3;
            if (!parse_int(&q, end, &code)) continue;
            while (q < end && is_ps_space(*q)) ++q;
          } else {
            ++q;
            continue;
          }
        }
        if (q < end && *q == '/') {
          const char* name = ++q;
          while (q < end && !is_ps_space(*q) && !is_delim(*q)) ++q;
          if (code >= 0 && code < 256) {
            size_t n = (size_t)(q - name);
            char* copy = (char*)malloc(n + 1);
            if (copy) {
              memcpy(copy, name, n);
              copy[n] = 0;
              free(t1->enc_alloc[code]);
              t1->enc_alloc[code] = copy;
              t1->encoding[code] = copy;
            }
          }
          if (array) ++code;
        } else if (q < end)
          ++q;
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
            uint8_t* od =
                extract_cs_in_place((uint8_t*)dp, count, t1->lenIV, &ol);
            if (pending_name[0] && od) {
              uint8_t* entry_start = packed;
              memmove(packed, od, ol);
              uint8_t* stored_data = packed;
              packed += ol;
              size_t name_size = strlen(pending_name) + 1;
              memcpy(packed, pending_name, name_size);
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
              uint8_t* od =
                  extract_cs_in_place((uint8_t*)dp, count, t1->lenIV, &ol);
              if (od) {
                memmove(packed, od, ol);
                t1->subrs[idx].data = packed;
                t1->subrs[idx].len = ol;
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
      memcpy(pending_name, token + 1, nl);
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
      for (size_t i = 0; i < t1->ncs; ++i) {
        size_t offset = (size_t)((uintptr_t)t1->cs[i].data - old_base);
        t1->cs[i].data = smaller + offset;
        offset = (size_t)((uintptr_t)t1->cs[i].name - old_base);
        t1->cs[i].name = (char*)(smaller + offset);
      }
      for (size_t i = 0; i < t1->nsubrs; ++i) {
        if (t1->subrs[i].data) {
          size_t offset = (size_t)((uintptr_t)t1->subrs[i].data - old_base);
          t1->subrs[i].data = smaller + offset;
        }
      }
      t1->program = smaller;
      t1->program_capacity = packed_size;
    }
  }
  return t1;
}

/* atoi for fixed-length string */
static int atoi_s(const char* s, int len) {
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

void npdf_type1_destroy(npdf_type1* t1) {
  if (!t1) return;
  free(t1->cs);
  free(t1->subrs);
  free(t1->program);
  for (int i = 0; i < 256; i++) free(t1->enc_alloc[i]);
  free(t1);
}

int npdf_type1_glyph_name(const npdf_type1* t1, int code, const char** name) {
  if (!t1 || !name || code < 0 || code > 255) return 0;
  const char* n = t1->encoding[code];
  if (!n || n[0] == '\0') return 0;
  *name = n;
  return 1;
}

int npdf_type1_set_glyph_name(npdf_type1* t1, int code, const char* name) {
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

int npdf_type1_glyph_outline(const npdf_type1* t1, const char* name,
                             npdf_t1_outline* out) {
  memset(out, 0, sizeof(*out));
  if (!t1 || !name) return -1;
  int idx = find_cs(t1, name);
  if (idx < 0) return -1;
  const uint8_t* cs = t1->cs[idx].data;
  size_t len = t1->cs[idx].len;
  if (len == 0) return -1;

  t1_interp ti;
  memset(&ti, 0, sizeof(ti));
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

void npdf_t1_outline_free(npdf_t1_outline* out) {
  if (!out) return;
  free(out->pts);
  free(out->contour_ends);
  memset(out, 0, sizeof(*out));
}

/* ------------------------------------------------------------------ */
/* Rasterization (fill outline to an alpha bitmap)                     */
/* ------------------------------------------------------------------ */
typedef struct {
  double x0, y0, x1, y1;
} t1_edge;

static int add_edge(t1_edge** edges, int* n, int* cap, double x0, double y0,
                    double x1, double y1) {
  if (y0 == y1) return 1;
  if (*n >= *cap) {
    int nc = *cap ? *cap * 2 : 256;
    t1_edge* ne = (t1_edge*)realloc(*edges, (size_t)nc * sizeof(t1_edge));
    if (!ne) return 0;
    *edges = ne;
    *cap = nc;
  }
  (*edges)[*n].x0 = x0;
  (*edges)[*n].y0 = y0;
  (*edges)[*n].x1 = x1;
  (*edges)[*n].y1 = y1;
  (*n)++;
  return 1;
}

static int flatten_cubic(double x0, double y0, double x1, double y1, double x2,
                         double y2, double x3, double y3, int depth,
                         t1_edge** edges, int* n, int* cap) {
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
static int compare_crossing(const void* a, const void* b) {
  double ax = ((const t1_crossing*)a)->x;
  double bx = ((const t1_crossing*)b)->x;
  return ax < bx ? -1 : (ax > bx ? 1 : 0);
}

void npdf_t1_rasterize(const npdf_t1_outline* out, double s, int* gx0, int* gy0,
                       int* gx1, int* gy1, uint8_t* buf, int bw, int bh) {
  if (!out || out->num_pts == 0 || !gx0 || !gy0 || !gx1 || !gy1) return;
  double* sx = (double*)malloc((size_t)out->num_pts * sizeof(double));
  double* sy = (double*)malloc((size_t)out->num_pts * sizeof(double));
  if (!sx || !sy) {
    free(sx);
    free(sy);
    return;
  }
  double minx = 1e30, maxx = -1e30, miny = 1e30, maxy = -1e30;
  for (int i = 0; i < out->num_pts; i++) {
    double px = out->pts[i].x * s;
    double py = -out->pts[i].y * s; /* flip Y: font up -> bitmap down */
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
  t1_edge* edges = NULL;
  int ne = 0, cap = 0;
  for (int c = 0; c < out->num_contours; c++) {
    int start = (c == 0) ? 0 : out->contour_ends[c - 1] + 1;
    int eend = out->contour_ends[c];
    double px0 = sx[start], py0 = sy[start];
    double curx = px0, cury = py0;
    /* off-curve accumulator */
    double offx[4], offy[4];
    int noff = 0;
    for (int k = start + 1; k <= eend; k++) {
      double x = sx[k], y = sy[k];
      int on = out->pts[k].on_curve == 1;
      if (on) {
        if (noff == 0) {
          if (!add_edge(&edges, &ne, &cap, curx, cury, x, y)) goto raster_done;
        } else if (noff == 1) {
          if (!flatten_cubic(curx, cury, offx[0], offy[0], offx[0], offy[0], x,
                             y, 0, &edges, &ne, &cap))
            goto raster_done;
        } else { /* 2 (or more) off: use last two as cubic controls */
          double c1x = offx[noff - 2], c1y = offy[noff - 2];
          double c2x = offx[noff - 1], c2y = offy[noff - 1];
          if (!flatten_cubic(curx, cury, c1x, c1y, c2x, c2y, x, y, 0, &edges,
                             &ne, &cap))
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
      if (!flatten_cubic(curx, cury, c1x, c1y, c2x, c2y, px0, py0, 0, &edges,
                         &ne, &cap))
        goto raster_done;
    } else if (curx != px0 || cury != py0) {
      if (!add_edge(&edges, &ne, &cap, curx, cury, px0, py0)) goto raster_done;
    }
  }

  /* Supersampled nonzero-winding scan fill. Sorting edge intersections once
   * per subpixel row avoids testing every glyph edge for every pixel. */
  const int SS = 3; /* 3x3 = 9 coverage levels */
  t1_crossing* cross =
      ne > 0 ? (t1_crossing*)malloc((size_t)ne * sizeof(t1_crossing)) : NULL;
  uint16_t* coverage = (uint16_t*)calloc((size_t)bw, sizeof(uint16_t));
  if ((ne > 0 && !cross) || !coverage) {
    free(cross);
    free(coverage);
    goto raster_done;
  }
  for (int py = 0; py < bh; py++) {
    memset(coverage, 0, (size_t)bw * sizeof(uint16_t));
    for (int sy2 = 0; sy2 < SS; sy2++) {
      double yy = (double)(by0 + py) + (sy2 + 0.5) / SS;
      int nc = 0;
      for (int e = 0; e < ne; ++e) {
        double y0 = edges[e].y0, y1 = edges[e].y1;
        if ((y0 <= yy && yy < y1) || (y1 <= yy && yy < y0)) {
          cross[nc].x =
              edges[e].x0 + (yy - y0) / (y1 - y0) * (edges[e].x1 - edges[e].x0);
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
    for (int pxc = 0; pxc < bw; pxc++) {
      buf[(size_t)py * bw + pxc] =
          (uint8_t)((coverage[pxc] * 255 + (SS * SS) / 2) / (SS * SS));
    }
  }
  free(cross);
  free(coverage);
raster_done:
  free(edges);
  free(sx);
  free(sy);
}

size_t npdf_type1_memory_size(const npdf_type1* t1) {
  if (!t1) return 0;
  size_t bytes = sizeof(*t1) + t1->program_capacity +
                 t1->capcs * sizeof(t1_cs) + t1->capsubrs * sizeof(t1_subr);
  for (int i = 0; i < 256; i++)
    if (t1->enc_alloc[i]) bytes += strlen(t1->enc_alloc[i]) + 1;
  return bytes;
}
