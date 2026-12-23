/* SPDX-License-Identifier: Apache-2.0
 * npdf-cff.c — minimal CFF (Compact Font Format) parser + OpenType wrapper
 * for the pure-C11 core.
 *
 * Ported from src/cff-parser.cc and src/cff-wrapper.hh. It extracts the
 * charset glyph names, number of glyphs, FontMatrix and CID-ness from a raw
 * CFF (FontFile3 /Subtype /Type1C) font program, and can synthesize a minimal
 * sfnt (OpenType-CFF, "OTTO") wrapping the CFF data so stb_truetype can
 * rasterize the embedded glyphs directly.
 */
#include <stdint.h>
#include <stdlib.h>

#include "npdf-safec.h"
#include <string.h>

#include "npdf-cff.h"

/* ------------------------------------------------------------------ */
/* data tables                                                         */
/* ------------------------------------------------------------------ */

#include "npdf-cff-data.h"
#include "npdf-glyphnames.h"
#include "npdf-safemath.h"

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

__unsafe static npdf_cff_str *__bidi_indexable npdf_cff_charset(npdf_cff_info *info) {
  return NPDF_VIEW(npdf_cff_str *, info->charset,
                                       info->charset_cap ? (size_t)info->charset_cap : 1);
}
__unsafe static npdf_cff_str *__bidi_indexable npdf_cff_strings(npdf_cff_info *info) {
  return NPDF_VIEW(npdf_cff_str *, info->strings,
                                       info->string_count ? (size_t)info->string_count : 1);
}

static uint16_t rd_u16(const uint8_t *__counted_by(2) p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd_u24(const uint8_t *__counted_by(3) p) {
  return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

static uint32_t rd_u32(const uint8_t *__counted_by(4) p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t rd_off(const uint8_t *__counted_by(4) p, int off_size) {
  switch (off_size) {
    case 1: return p[0];
    case 2: return rd_u16(p);
    case 3: return rd_u24(p);
    case 4: return rd_u32(p);
    default: return 0;
  }
}

int npdf_cff_is_raw_cff(const uint8_t *__counted_by(size) data, size_t size) {
  if (!data || size < 4) return 0;
  return data[0] == 1 && data[1] == 0;
}

/* Skip a CFF INDEX structure, returning the offset past it, or 0 on error. */
static size_t cff_skip_index(const uint8_t *__counted_by(size) data, size_t size, size_t pos) {
  if (pos + 2 > size) return 0;
  uint16_t count = rd_u16(data + pos);
  pos += 2;
  if (count == 0) return pos;
  if (pos >= size) return 0;
  uint8_t off_size = data[pos++];
  if (off_size < 1 || off_size > 4) return 0;
  size_t offsets_bytes = (size_t)(count + 1) * off_size;
  if (pos + offsets_bytes > size) return 0;
  const uint8_t *last_off_ptr = data + pos + (size_t)count * off_size;
  uint32_t last_off = rd_off(last_off_ptr, off_size);
  pos += offsets_bytes;
  if (last_off == 0) return 0;
  pos += last_off - 1;
  if (pos > size) return 0;
  return pos;
}

/* Parse a DICT, collecting operands into `out` (max 32). Returns the offset
 * just past the DICT. `out_count` receives the number of operands. */
static size_t cff_parse_dict(const uint8_t *__counted_by(size) data, size_t size, size_t pos,
                             double *__counted_by(32) out, int *out_count) {
  int n = 0;
  while (pos < size) {
    uint8_t b0 = data[pos];
    if (b0 >= 32 && b0 <= 246) {
      if (n < 32) out[n++] = (double)((int)b0 - 139);
      pos++;
    } else if (b0 >= 247 && b0 <= 250) {
      if (pos + 1 >= size) return pos;
      if (n < 32)
        out[n++] = (double)(((int)b0 - 247) * 256 + data[pos + 1] + 108);
      pos += 2;
    } else if (b0 >= 251 && b0 <= 254) {
      if (pos + 1 >= size) return pos;
      if (n < 32)
        out[n++] = (double)(-((int)b0 - 251) * 256 - data[pos + 1] - 108);
      pos += 2;
    } else if (b0 == 28) {
      if (pos + 2 >= size) return pos;
      if (n < 32)
        out[n++] = (double)(int16_t)((data[pos + 1] << 8) | data[pos + 2]);
      pos += 3;
    } else if (b0 == 29) {
      if (pos + 4 >= size) return pos;
      if (n < 32) out[n++] = (double)(int32_t)rd_u32(data + pos + 1);
      pos += 5;
    } else if (b0 == 30) {
      /* real number: parse BCD to double */
      int done = 0;
      double value = 0;
      int neg = 0;
      int places = 0, frac_on = 0;
      double exp = 0;
      int exp_neg = 0;
      int exp_on = 0;
      pos++;
      while (!done && pos < size) {
        uint8_t byte = data[pos++];
        for (int i = 0; i < 2 && !done; ++i) {
          uint8_t nibble = (i == 0) ? (byte >> 4) : (byte & 0x0F);
          switch (nibble) {
            case 0x0: case 0x1: case 0x2: case 0x3: case 0x4:
            case 0x5: case 0x6: case 0x7: case 0x8: case 0x9:
              if (exp_on) {
                if (exp < 1000) exp = exp * 10 + nibble;
              } else if (value < 1e15) {
                value = value * 10 + nibble;
                places += frac_on;
              } else {
                places -= !frac_on;
              }
              break;
            case 0xA: frac_on = 1; break;
            case 0xB: exp_on = 1; break;
            case 0xC: exp_on = 1; exp_neg = 1; break;
            case 0xE: neg = 1; break;
            case 0xF: done = 1; break;
            default: break;
          }
        }
      }
      if (n < 32) {
        int power = (exp_neg ? -(int)exp : (int)exp) - places;
        double e = 1.0;
        for (int k = 0; k < 300 && k < abs(power); ++k) e *= 10.0;
        value = power < 0 ? value / e : value * e;
        out[n++] = neg ? -value : value;
      }
    } else {
      break; /* operator */
    }
  }
  if (out_count) *out_count = n;
  return pos;
}

/* Parse the Top DICT INDEX to extract charset/encoding/charstrings offsets,
 * FontMatrix, FontBBox and CID-ness. */
__unsafe static void cff_parse_top_dict(const uint8_t *__counted_by(size) data, size_t size, size_t pos,
                               npdf_cff_info *info, size_t *_Unchecked charstrings_off,
                               size_t *_Unchecked string_index_off,
                               const uint8_t *_Unchecked _Nullable *string_data,
                               size_t *_Unchecked string_size,
                               int *_Unchecked string_count) {
  if (pos + 2 > size) return;
  uint16_t count = rd_u16(data + pos);
  if (count == 0) return;
  pos += 2;
  if (pos >= size) return;
  uint8_t off_size = data[pos++];
  if (off_size < 1 || off_size > 4) return;
  size_t offsets_bytes = (size_t)(count + 1) * off_size;
  if (pos + offsets_bytes > size) return;
  const uint8_t *off_arr = data + pos;
  uint32_t o0 = rd_off(off_arr, off_size);
  uint32_t o1 = rd_off(off_arr + off_size, off_size);
  if (o0 == 0 || o1 <= o0) return;
  size_t dict_start = pos + offsets_bytes + o0 - 1;
  size_t dict_end = pos + offsets_bytes + o1 - 1;
  if (dict_start >= dict_end || dict_end > size) return;

  size_t dpos = dict_start;
  while (dpos < dict_end) {
    uint8_t b0 = data[dpos];
    if (b0 <= 21) {
      dpos++;
      int op = b0;
      if (b0 == 12) {
        if (dpos >= dict_end) break;
        op = 0x0C00 | data[dpos++];
      }
      switch (op) {
        case 0x0C07: /* FontMatrix */
          if (info->font_matrix_count == 0) {
            for (int i = 0; i < info->n_operands && i < 6; ++i)
              info->font_matrix[i] = info->operands[i];
            info->font_matrix_count = info->n_operands < 6 ? info->n_operands : 6;
          }
          break;
        case 0x0C1E: /* ROS */
          info->is_cid = 1;
          break;
        case 15: /* charset */
          if (info->n_operands > 0)
            info->charset_offset = (size_t)(int64_t)info->operands[info->n_operands - 1];
          break;
        case 16: /* Encoding */
          if (info->n_operands > 0)
            info->encoding_offset = (size_t)(int64_t)info->operands[info->n_operands - 1];
          break;
        case 17: /* CharStrings */
          if (info->n_operands > 0)
            *charstrings_off = (size_t)(int64_t)info->operands[info->n_operands - 1];
          break;
        default:
          break;
      }
      info->n_operands = 0;
    } else {
      double ops[32];
      int n = 0;
      size_t next = cff_parse_dict(data, dict_end, dpos, ops, &n);
      if (next == dpos) break; /* cut off, or a byte with no meaning */
      dpos = next;
      info->n_operands = n;
      for (int i = 0; i < n && i < 32; ++i) info->operands[i] = ops[i];
    }
  }

  /* Parse the String INDEX (after the Global Subr INDEX) for SIDs >= 391. */
  size_t gpos = string_index_off ? *string_index_off : 0;
  if (gpos == 0) return;
  (void)string_data;
  (void)string_size;
  (void)string_count;
}

/* Standard string lookup (SID < 391). Returns pointer into static table. */
static const char *_Nullable _Static cff_std_string(int sid) {
  if (sid >= 0 && sid < npdf_cff_std_strings_count)
    return npdf_cff_std_strings[sid];
  return NULL;
}

const char *_Nullable _Static __null_terminated npdf_cff_standard_string(int sid) {
  return cff_std_string(sid);
}

int npdf_cff_predefined_sid(size_t charset, size_t glyph) {
  if (charset == 0 && glyph < (size_t)npdf_cff_ISOAdobeCharset_size)
    return npdf_cff_ISOAdobeCharset[glyph];
  if (charset == 1 && glyph < (size_t)npdf_cff_ExpertCharset_size)
    return npdf_cff_ExpertCharset[glyph];
  if (charset == 2 && glyph < (size_t)npdf_cff_ExpertSubsetCharset_size)
    return npdf_cff_ExpertSubsetCharset[glyph];
  return -1;
}

/* Look up a string by SID, consulting the static table and (if present) the
 * parsed String INDEX carried in `info`. */
__unsafe static const char *_Nullable cff_sid_string(npdf_cff_info *info, int sid) {
  const char *s = cff_std_string(sid);
  if (s) return s;
  int idx = sid - npdf_cff_std_strings_count;
  if (idx >= 0 && info && info->string_count > idx && info->strings) {
    return npdf_cff_strings((npdf_cff_info *)info)[idx].ptr;
  }
  return "";
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */

__unsafe void npdf_cff_info_init(npdf_cff_info *info) {
  npdf_memset_bytes(info, 0, sizeof(*info));
}

__unsafe void npdf_cff_info_destroy(npdf_cff_info *_Empties info) {
  if (!info) return;
  for (int i = 0; i < info->charset_count; ++i) {
    if (npdf_cff_charset((npdf_cff_info *)info)[i].own) free((void *)npdf_cff_charset((npdf_cff_info *)info)[i].ptr);
  }
  free(info->charset);
  for (int i = 0; i < info->string_count; ++i) {
    if (npdf_cff_strings((npdf_cff_info *)info)[i].own) free((void *)npdf_cff_strings((npdf_cff_info *)info)[i].ptr);
  }
  free(info->strings);
  npdf_memset_bytes(info, 0, sizeof(*info));
}

__unsafe static void charset_push(npdf_cff_info *info, const char *s, int own) {
  if (info->charset_count >= info->charset_cap) {
    size_t nc = info->charset_cap ? info->charset_cap * 2 : 64;
    npdf_cff_str *tmp = (npdf_cff_str *)realloc(info->charset, nc * sizeof(*tmp));
    if (!tmp) return;
    info->charset = tmp;
    info->charset_cap = nc;
  }
  npdf_cff_charset((npdf_cff_info *)info)[info->charset_count].ptr = s;
  npdf_cff_charset((npdf_cff_info *)info)[info->charset_count].own = own;
  info->charset_count++;
}

__unsafe static void charset_push_sid(npdf_cff_info *info, int sid) {
  const char *s = cff_sid_string(info, sid);
  charset_push(info, s, 0);
}

__unsafe int npdf_cff_parse(const uint8_t *__counted_by(size) data, size_t size, npdf_cff_info *info) {
  if (!npdf_cff_is_raw_cff(data, size)) return 0;
  if (data[2] < 4) return 0;
  size_t pos = data[2]; /* header size */

  /* Name INDEX */
  pos = cff_skip_index(data, size, pos);
  if (pos == 0) return 0;

  /* Top DICT INDEX */
  size_t top_dict_pos = pos;
  size_t cs_off_slot[1] = {0};
  size_t si_off_slot[1] = {0};
  const uint8_t *_Nullable sd_slot[1] = {NULL};
  size_t ss_slot[1] = {0};
  int sc_slot[1] = {0};
  cff_parse_top_dict(data, size, pos, info, cs_off_slot, si_off_slot,
                     sd_slot, ss_slot, sc_slot);
  size_t charstrings_off = cs_off_slot[0];
  size_t string_index_off = si_off_slot[0];
  const uint8_t *_Nullable string_data = sd_slot[0];
  size_t string_size = ss_slot[0];
  int string_count = sc_slot[0];
  (void)string_index_off;
  (void)string_data;
  (void)string_size;
  (void)string_count;

  /* After Top DICT INDEX comes String INDEX then Global Subr INDEX. We need
   * the String INDEX to resolve SIDs >= 391 (the standard table). */
  size_t spos = top_dict_pos;
  spos = cff_skip_index(data, size, spos); /* Top DICT INDEX */
  if (spos == 0) return 0;
  /* String INDEX */
  if (spos + 2 <= size) {
    uint16_t scount = rd_u16(data + spos);
    if (scount > 0) {
      size_t s2 = spos + 2;
      uint8_t soff = data[s2];
      if (soff >= 1 && soff <= 4) {
        s2++;
        size_t ob = (size_t)(scount + 1) * soff;
        if (s2 + ob <= size) {
          const uint8_t *oarr = data + s2;
          uint32_t so0 = rd_off(oarr, soff);
          uint32_t so1 = rd_off(oarr + soff, soff);
          if (so0 > 0 && so1 > so0) {
            size_t sdata_start = s2 + ob + so0 - 1;
            size_t sdata_end = s2 + ob + so1 - 1;
            if (sdata_end <= size) {
              info->strings = (npdf_cff_str *)calloc(scount, sizeof(npdf_cff_str));
              if (info->strings) {
                info->string_count = scount;
                for (int i = 0; i < scount; ++i) {
                  uint32_t oa = rd_off(oarr + (size_t)i * soff, soff);
                  uint32_t ob2 = rd_off(oarr + (size_t)(i + 1) * soff, soff);
                  if (ob2 > oa && sdata_start + ob2 - 1 <= size) {
                    size_t st = sdata_start + oa - 1;
                    size_t sl = ob2 - oa;
                    char *cp = (char *)malloc(sl + 1);
                    if (cp) {
                      npdf_memcpy_bytes(cp, data + st, sl);
                      cp[sl] = 0;
                      npdf_cff_strings((npdf_cff_info *)info)[i].ptr = cp;
                      npdf_cff_strings((npdf_cff_info *)info)[i].own = 1;
                    }
                  }
                }
              }
            }
          }
        }
      }
    }
  }

  /* CharStrings INDEX -> number of glyphs */
  if (charstrings_off > 0 && charstrings_off + 2 <= size) {
    info->num_glyphs = rd_u16(data + charstrings_off);
  }

  /* Charset */
  if (info->charset_offset == 0) {
    for (int i = 0; i < npdf_cff_ISOAdobeCharset_size; ++i)
      charset_push_sid(info, npdf_cff_ISOAdobeCharset[i]);
  } else if (info->charset_offset == 1) {
    for (int i = 0; i < npdf_cff_ExpertCharset_size; ++i)
      charset_push_sid(info, npdf_cff_ExpertCharset[i]);
  } else if (info->charset_offset == 2) {
    for (int i = 0; i < npdf_cff_ExpertSubsetCharset_size; ++i)
      charset_push_sid(info, npdf_cff_ExpertSubsetCharset[i]);
  } else if (info->charset_offset > 0 && info->charset_offset < size) {
    size_t cpos = info->charset_offset;
    uint8_t format = data[cpos++];
    /* GID 0 is always .notdef */
    charset_push(info, ".notdef", 0);
    if (info->num_glyphs > 1) {
      int remaining = info->num_glyphs - 1;
      if (format == 0) {
        for (int i = 0; i < remaining && cpos + 2 <= size; ++i) {
          int sid = rd_u16(data + cpos);
          cpos += 2;
          charset_push_sid(info, sid);
        }
      } else if (format == 1) {
        while (remaining > 0 && cpos + 3 <= size) {
          int first = rd_u16(data + cpos);
          int n_left = data[cpos + 2];
          cpos += 3;
          for (int i = 0; i <= n_left && remaining > 0; ++i, --remaining)
            charset_push_sid(info, first + i);
        }
      } else if (format == 2) {
        while (remaining > 0 && cpos + 4 <= size) {
          int first = rd_u16(data + cpos);
          int n_left = rd_u16(data + cpos + 2);
          cpos += 4;
          for (int i = 0; i <= n_left && remaining > 0; ++i, --remaining)
            charset_push_sid(info, first + i);
        }
      }
    }
  }
  return 1;
}

/* ------------------------------------------------------------------ */
/* glyph name -> Unicode                                               */
/* ------------------------------------------------------------------ */

size_t npdf_cff_cid_to_gid(const uint8_t *__counted_by(size) data, size_t size,
                           const npdf_cff_info *info,
                           uint8_t *_Nullable __counted_by_or_null(map_size) map,
                           size_t map_size) {
  size_t start = info->charset_offset;
  if (!info->is_cid || start <= 2 || start >= size) return 0;
  uint8_t format = data[start];
  if (format > 2) return 0;
  uint32_t max_cid = 0;
  /* First pass finds the largest CID, the second fills the table. */
  for (int pass = 0; pass < 2; ++pass) {
    size_t need = ((size_t)max_cid + 1) * 2;
    if (pass == 1) {
      if (!map || map_size < need) return need;
      npdf_memset_bytes(map, 0, need);
    }
    size_t pos = start + 1;
    uint32_t gid = 1, glyphs = info->num_glyphs > 0 ? (uint32_t)info->num_glyphs : 0;
    size_t record = format == 0 ? 2 : format == 1 ? 3 : 4;
    while (gid < glyphs && pos + record <= size) {
      uint32_t cid = rd_u16(data + pos);
      uint32_t left = format == 0 ? 0 : format == 1 ? data[pos + 2]
                                                    : rd_u16(data + pos + 2);
      pos += record;
      for (uint32_t i = 0; i <= left && gid < glyphs; ++i, ++gid) {
        if (cid + i > 0xffff) continue;
        if (pass == 0) {
          if (cid + i > max_cid) max_cid = cid + i;
        } else if (map) {
          map[(size_t)(cid + i) * 2] = (uint8_t)(gid >> 8);
          map[(size_t)(cid + i) * 2 + 1] = (uint8_t)gid;
        }
      }
    }
  }
  return ((size_t)max_cid + 1) * 2;
}

size_t npdf_cff_find_in_sfnt(const uint8_t *__counted_by(size) data, size_t size,
                             size_t *offset) {
  if (size < 12 || rd_u32(data) != 0x4f54544fu /* OTTO */) return 0;
  size_t tables = rd_u16(data + 4);
  for (size_t i = 0; i < tables && 12 + (i + 1) * 16 <= size; ++i) {
    const uint8_t *__bidi_indexable rec = data + 12 + i * 16;
    if (rd_u32(rec) != 0x43464620u /* 'CFF ' */) continue;
    size_t off = rd_u32(rec + 8), len = rd_u32(rec + 12);
    if (off > size || len > size - off) return 0;
    *offset = off;
    return len;
  }
  return 0;
}

uint32_t npdf_cff_glyph_name_to_unicode(const char *__null_terminated _Noescape name) {
  const char *__bidi_indexable namev = __null_terminated_to_indexable(name);
  if (!name || !namev[0]) return 0;
  size_t len = strlen(name);
  int lo = 0, hi = (int)npdf_glyph_name_table_count - 1;
  while (lo <= hi) {
    int mid = lo + (hi - lo) / 2;
    int cmp = strcmp(name, npdf_glyph_name_table[mid].name);
    if (cmp == 0) return npdf_glyph_name_table[mid].unicode;
    if (cmp < 0) hi = mid - 1;
    else lo = mid + 1;
  }
  /* uniXXXX */
  if (len == 7 && namev[0] == 'u' && namev[1] == 'n' && namev[2] == 'i') {
    uint32_t cp = 0;
    int ok = 1;
    for (int j = 3; j < 7; ++j) {
      char c = namev[j];
      cp <<= 4;
      if (c >= '0' && c <= '9') cp |= (uint32_t)(c - '0');
      else if (c >= 'a' && c <= 'f') cp |= (uint32_t)(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') cp |= (uint32_t)(c - 'A' + 10);
      else { ok = 0; break; }
    }
    if (ok && cp) return cp;
  }
  /* G<hex> / g<hex> subset convention */
  if ((len == 3 || len == 5) && (namev[0] == 'G' || namev[0] == 'g')) {
    uint32_t cp = 0;
    int ok = 1;
    for (size_t j = 1; j < len; ++j) {
      char c = namev[j];
      cp <<= 4;
      if (c >= '0' && c <= '9') cp |= (uint32_t)(c - '0');
      else if (c >= 'a' && c <= 'f') cp |= (uint32_t)(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') cp |= (uint32_t)(c - 'A' + 10);
      else { ok = 0; break; }
    }
    if (ok && cp) return cp;
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* OpenType wrapper synthesis                                          */
/* ------------------------------------------------------------------ */

static void put16(uint8_t *__counted_by(2) p, uint16_t x) {
  p[0] = (uint8_t)(x >> 8);
  p[1] = (uint8_t)(x & 0xff);
}

static void put32(uint8_t *__counted_by(4) p, uint32_t x) {
  p[0] = (uint8_t)(x >> 24);
  p[1] = (uint8_t)((x >> 16) & 0xff);
  p[2] = (uint8_t)((x >> 8) & 0xff);
  p[3] = (uint8_t)(x & 0xff);
}

/* Minimal OTF wrapper: offset table + 1 table record ("CFF ") + CFF data.
 * Used when we cannot synthesize a loadable sfnt (e.g. no mappable names). */
__unsafe uint8_t *_Nullable _Unchecked npdf_cff_wrap_opentype(const uint8_t *cff_data, size_t cff_size,
                                size_t *out_size) {
  size_t header_size = 12 + 16;
  uint8_t *_Owned _Nullable otf =
      (uint8_t *)calloc(header_size + cff_size, 1);
  if (!otf) return NULL;
  otf[0] = 'O'; otf[1] = 'T'; otf[2] = 'T'; otf[3] = 'O';
  otf[4] = 0; otf[5] = 1; /* numTables */
  otf[6] = 0; otf[7] = 16; /* searchRange */
  otf[8] = 0; otf[9] = 0; /* entrySelector */
  otf[10] = 0; otf[11] = 0; /* rangeShift */
  otf[12] = 'C'; otf[13] = 'F'; otf[14] = 'F'; otf[15] = ' ';
  put32(otf + 20, (uint32_t)header_size);
  put32(otf + 24, (uint32_t)cff_size);
  npdf_memcpy_bytes(otf + header_size, cff_data, cff_size);
  if (out_size) *out_size = header_size + cff_size;
  return otf;
}

/* Build a fully loadable OpenType-CFF sfnt for a simple (non-CID) CFF font.
 * `uni_to_gid` maps Unicode code points to glyph indices; it becomes a
 * format-12 cmap so stb_truetype's normal code->GID path resolves. */
__unsafe uint8_t *_Nullable _Unchecked npdf_cff_build_simple_opentype(const uint8_t *cff_data,
                                        size_t cff_size,
                                        const npdf_uni_gid *uni_to_gid,
                                        size_t uni_count, uint16_t num_glyphs,
                                        uint16_t units_per_em,
                                        size_t *out_size) {
  if (!cff_data || cff_size == 0 || num_glyphs == 0) return NULL;
  if (units_per_em == 0) units_per_em = 1000;
  if (uni_count == 0) return npdf_cff_wrap_opentype(cff_data, cff_size, out_size);

  /* Sort by code point; drop duplicate code points (keep first GID). */
  size_t sorted_bytes;
  if (!npdf_size_mul(uni_count, sizeof(npdf_uni_gid), &sorted_bytes)) return NULL;
  npdf_uni_gid *sorted = (npdf_uni_gid *)malloc(sorted_bytes);
  if (!sorted) return NULL;
  npdf_memcpy_bytes(sorted, uni_to_gid, sorted_bytes);
  /* insertion sort (uni_count is small; glyph tables are modest) */
  for (size_t i = 1; i < uni_count; ++i) {
    npdf_uni_gid k = sorted[i];
    size_t j = i;
    while (j > 0 && sorted[j - 1].unicode > k.unicode) {
      sorted[j] = sorted[j - 1];
      j--;
    }
    sorted[j] = k;
  }
  size_t m = 0;
  for (size_t i = 0; i < uni_count; ++i) {
    if (m > 0 && sorted[m - 1].unicode == sorted[i].unicode) continue;
    sorted[m++] = sorted[i];
  }

  /* Merge into contiguous format-12 groups. */
  struct group { uint32_t start, end, start_gid; };
  size_t group_bytes;
  if (!npdf_size_mul(m, sizeof(struct group), &group_bytes)) {
    free(sorted);
    return NULL;
  }
  struct group *groups = (struct group *)malloc(group_bytes);
  if (!groups) { free(sorted); return NULL; }
  size_t ng = 0;
  for (size_t i = 0; i < m; ++i) {
    if (ng > 0 && sorted[i].unicode == groups[ng - 1].end + 1 &&
        sorted[i].gid ==
            groups[ng - 1].start_gid + (groups[ng - 1].end - groups[ng - 1].start) + 1) {
      groups[ng - 1].end = sorted[i].unicode;
    } else {
      groups[ng].start = groups[ng].end = sorted[i].unicode;
      groups[ng].start_gid = sorted[i].gid;
      ng++;
    }
  }

  /* ---- cmap (format 12, platform 3 / encoding 10) ---- */
  size_t cmap_len = 28 + ng * 12;
  uint8_t *cmap = (uint8_t *)calloc(cmap_len, 1);
  if (!cmap) { free(groups); free(sorted); return NULL; }
  put16(cmap, 0);        /* version */
  put16(cmap + 2, 1);    /* numTables */
  put16(cmap + 4, 3);    /* platformID (Windows) */
  put16(cmap + 6, 10);   /* encodingID (UCS-4) */
  put32(cmap + 8, 12);   /* offset to subtable */
  put16(cmap + 12, 12);  /* format */
  put16(cmap + 14, 0);   /* reserved */
  put32(cmap + 16, (uint32_t)cmap_len);
  put32(cmap + 20, 0);   /* language */
  put32(cmap + 24, (uint32_t)ng);
  for (size_t i = 0; i < ng; ++i) {
    put32(cmap + 28 + i * 12, groups[i].start);
    put32(cmap + 28 + i * 12 + 4, groups[i].end);
    put32(cmap + 28 + i * 12 + 8, groups[i].start_gid);
  }

  /* ---- head (54 bytes) ---- */
  uint8_t head[54];
  npdf_memset_bytes(head, 0, sizeof(head));
  head[1] = 1;                    /* version 1.0 */
  head[12] = 0x5F; head[13] = 0x0F; head[14] = 0x3C; head[15] = 0xF5;
  put16(head + 18, units_per_em);
  head[49] = 2;                   /* fontDirectionHint */
  /* indexToLocFormat (50) and glyphDataFormat (52) stay 0 */

  /* ---- maxp (version 0.5 for CFF, 6 bytes) ---- */
  uint8_t maxp[6];
  npdf_memset_bytes(maxp, 0, sizeof(maxp));
  maxp[2] = 0x50;
  put16(maxp + 4, num_glyphs);

  /* ---- hhea (36 bytes) ---- */
  uint8_t hhea[36];
  npdf_memset_bytes(hhea, 0, sizeof(hhea));
  hhea[1] = 1;
  put16(hhea + 4, 800);  /* ascent */
  put16(hhea + 6, (uint16_t)(-200));  /* descent */
  put16(hhea + 34, num_glyphs);

  /* ---- hmtx: dummy advance 1000, lsb 0 ---- */
  uint8_t *hmtx = (uint8_t *)calloc((size_t)num_glyphs * 4, 1);
  if (!hmtx) { free(cmap); free(groups); free(sorted); return NULL; }
  for (uint32_t i = 0; i < num_glyphs; ++i) {
    put16(hmtx + (size_t)i * 4, 1000);
  }

  /* ---- assemble sfnt (tables in ascending tag order) ---- */
  struct tbl { const char *_Static tag; const uint8_t *_Unchecked data; size_t len; };
  struct tbl tbls[6];
  tbls[0].tag = "CFF "; tbls[0].data = cff_data; tbls[0].len = cff_size;
  tbls[1].tag = "cmap"; tbls[1].data = cmap; tbls[1].len = cmap_len;
  tbls[2].tag = "head"; tbls[2].data = head; tbls[2].len = 54;
  tbls[3].tag = "hhea"; tbls[3].data = hhea; tbls[3].len = 36;
  tbls[4].tag = "hmtx"; tbls[4].data = hmtx; tbls[4].len = (size_t)num_glyphs * 4;
  tbls[5].tag = "maxp"; tbls[5].data = maxp; tbls[5].len = 6;
  const int nt = 6;
  size_t header_size = 12 + (size_t)nt * 16;
  size_t offs[6], lens[6];
  size_t pos = header_size;
  for (int i = 0; i < nt; ++i) {
    offs[i] = pos;
    lens[i] = tbls[i].len;
    pos += (lens[i] + 3) & ~(size_t)3;
  }
  uint8_t *_Owned _Nullable otf = (uint8_t *)calloc(pos, 1);
  if (!otf) { free(hmtx); free(cmap); free(groups); free(sorted); return NULL; }
  otf[0] = 'O'; otf[1] = 'T'; otf[2] = 'T'; otf[3] = 'O';
  put16(otf + 4, (uint16_t)nt);
  uint16_t es = 0, sr = 16;
  while ((sr << 1) <= nt * 16) { sr <<= 1; ++es; }
  put16(otf + 6, sr);
  put16(otf + 8, es);
  put16(otf + 10, (uint16_t)(nt * 16 - sr));
  for (int i = 0; i < nt; ++i) {
    size_t rec = 12 + (size_t)i * 16;
    const char *__bidi_indexable tagv = __null_terminated_to_indexable(tbls[i].tag);
    otf[rec] = (uint8_t)tagv[0];
    otf[rec + 1] = (uint8_t)tagv[1];
    otf[rec + 2] = (uint8_t)tagv[2];
    otf[rec + 3] = (uint8_t)tagv[3];
    put32(otf + rec + 4, 0); /* checksum (unverified) */
    put32(otf + rec + 8, (uint32_t)offs[i]);
    put32(otf + rec + 12, (uint32_t)lens[i]);
    npdf_memcpy_bytes(otf + offs[i], tbls[i].data, lens[i]);
  }
  free(hmtx);
  free(cmap);
  free(groups);
  free(sorted);
  if (out_size) *out_size = pos;
  return otf;
}
