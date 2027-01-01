/* SPDX-License-Identifier: Apache-2.0
 * npdf-jpeg.c — owned, bounds-checked baseline + progressive JPEG decoder
 * (DCTDecode), compiled by safecc in the Safe-C build.
 *
 * It follows the algorithms of stb_image's JPEG decoder (public domain /
 * MIT, Sean Barrett) so output matches the previous stb-based path: the
 * jidctint-derived integer IDCT, nanopdf's DCT-domain reduced kernels
 * (1/2, 1/4, 1/8), "fancy" chroma upsampling, fixed-point YCbCr->RGB, and
 * Adobe CMYK/YCCK handling (output is 1 or 3 channels).
 *
 * Supported: SOF0/SOF1/SOF2 with 8-bit samples, 1/3/4 components, H/V
 * sampling 1..4, restart intervals, DNL, Huffman coding. Not supported (as
 * in stb): lossless, hierarchical, arithmetic coding, 12-bit samples.
 */
#include "npdf-jpeg.h"

#include <string.h>

#include "npdf-safec.h"
#include "npdf-safemath.h"

#define JPG_MARKER_NONE 0xffu
#define JPG_FAST_BITS 9
#define JPG_MAX_DIM (1u << 24)
/* Component planes + coefficients for a corrupt header must not exhaust
 * memory: cap decoded samples (all planes) like the other image codecs. */
#define JPG_MAX_SAMPLES ((size_t)1 << 30)

/* 15 extra entries: a corrupt run can push the index past 63; like stb,
 * those writes land on coefficient 63 instead of failing the block. */
static const uint8_t kDezigzag[64 + 15] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
    63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63};

static const uint32_t kBmask[17] = {0,   1,    3,    7,    15,   31,    63,    127,  255,
                                    511, 1023, 2047, 4095, 8191, 16383, 32767, 65535};
static const int kJbias[16] = {0,    -1,   -3,    -7,    -15,   -31,   -63,    -127,
                               -255, -511, -1023, -2047, -4095, -8191, -16383, -32767};

typedef struct {
  uint8_t fast[1 << JPG_FAST_BITS];
  uint16_t code[256];
  uint8_t values[256];
  uint8_t size[257];
  uint32_t maxcode[18];
  int delta[17];
  int defined;
} jpg_huffman;

typedef struct {
  int id, h, v, tq, hd, ha, dc_pred;
  int x, y;          /* effective size in samples (full resolution) */
  int w2, h2;        /* plane size (MCU-padded, at the decode block side) */
  int coeff_w;       /* progressive: blocks per row */
  size_t plane_len;
  uint8_t *_Owned _Nullable __counted_by_or_null(plane_len) plane;
  size_t coeff_len;
  int16_t *_Owned _Nullable __counted_by_or_null(coeff_len) coeff;
} jpg_component;

typedef struct {
  size_t size;
  uint8_t *_Owned _Nullable __counted_by_or_null(size) data; /* private copy */
  size_t pos;

  uint32_t code_buffer;
  int code_bits;
  int nomore;
  unsigned marker;

  jpg_huffman huff_dc[4];
  jpg_huffman huff_ac[4];
  uint16_t dequant[4][64];

  int img_x, img_y, img_n;
  jpg_component comp[4];
  int h_max, v_max, mcu_x, mcu_y;
  int progressive;
  int reduce; /* 1, 2, 4 or 8 (progressive: always 1) */
  int frame_seen;

  int scan_n, order[4];
  int spec_start, spec_end, succ_high, succ_low;
  int eob_run, restart_interval, todo;

  int jfif, rgb, app14_color_transform;
} jpg_decoder;

static const npdf_codec_allocator kDefaultAllocator = {NULL, NULL, NULL, NULL};

static void jpg_free(const npdf_codec_allocator *_Nullable a,
                     void *_Owned _Nullable p) {
  npdf_codec_free(a ? a : &kDefaultAllocator, p);
}

__unsafe static void jpg_free_decoder(const npdf_codec_allocator *_Nullable a,
                                      jpg_decoder *_Owned _Nullable p) {
  npdf_codec_free(a ? a : &kDefaultAllocator, (void *)p);
}

__unsafe static uint8_t *_Owned _Nullable __counted_by_or_null(count)
jpg_alloc_bytes(const npdf_codec_allocator *_Nullable a, size_t count) {
  __unsafe {
    void *_Owned _Nullable __single raw = npdf_codec_alloc(a ? a : &kDefaultAllocator, count);
    if (!raw) return NULL;
    uint8_t *_Owned _Nullable __bidi_indexable p =
        (uint8_t *_Owned __counted_by(count) __bidi_indexable)
            __unsafe_forge_bidi_indexable(uint8_t *, raw, count);
    npdf_memset_bytes(p, 0, count);
    return p;
  }
}

__unsafe static int16_t *_Owned _Nullable __counted_by_or_null(count)
jpg_alloc_i16(const npdf_codec_allocator *_Nullable a, size_t count) {
  __unsafe {
    size_t bytes = count * sizeof(int16_t);
    void *_Owned _Nullable __single raw = npdf_codec_alloc(a ? a : &kDefaultAllocator, bytes);
    if (!raw) return NULL;
    int16_t *_Owned _Nullable __bidi_indexable p =
        (int16_t *_Owned __counted_by(count) __bidi_indexable)
            __unsafe_forge_bidi_indexable(int16_t *, raw, bytes);
    npdf_memset_bytes(p, 0, bytes);
    return p;
  }
}

__unsafe static jpg_decoder *_Owned _Nullable jpg_alloc_decoder(
    const npdf_codec_allocator *_Nullable a) {
  __unsafe {
    void *_Owned _Nullable __single raw = npdf_codec_alloc(a ? a : &kDefaultAllocator, sizeof(jpg_decoder));
    if (!raw) return NULL;
    jpg_decoder *_Owned _Nullable __bidi_indexable p =
        (jpg_decoder *_Owned __counted_by(1) __bidi_indexable)
            __unsafe_forge_bidi_indexable(jpg_decoder *, raw, sizeof(jpg_decoder));
    npdf_memset_bytes(p, 0, sizeof(jpg_decoder));
    return p;
  }
}

/* ---------------------------------------------------------------- input */

static unsigned jpg_get8(jpg_decoder *j) {
  if (!j->data || j->pos >= j->size) return 0;
  return j->data[j->pos++];
}

static int jpg_at_eof(const jpg_decoder *j) { return j->pos >= j->size; }

static unsigned jpg_get16(jpg_decoder *j) {
  unsigned hi = jpg_get8(j);
  return (hi << 8) | jpg_get8(j);
}

static void jpg_skip(jpg_decoder *j, int n) {
  if (n <= 0) return;
  if ((size_t)n > j->size - j->pos) {
    j->pos = j->size;
    return;
  }
  j->pos += (size_t)n;
}

static unsigned jpg_get_marker(jpg_decoder *j) {
  if (j->marker != JPG_MARKER_NONE) {
    unsigned x = j->marker;
    j->marker = JPG_MARKER_NONE;
    return x;
  }
  unsigned x = jpg_get8(j);
  if (x != 0xff) return JPG_MARKER_NONE;
  while (x == 0xff && !jpg_at_eof(j)) x = jpg_get8(j);
  return x;
}

/* ---------------------------------------------------------- bit reader */

static void jpg_grow(jpg_decoder *j) {
  do {
    unsigned b = j->nomore ? 0 : jpg_get8(j);
    if (b == 0xff) {
      unsigned c = jpg_get8(j);
      while (c == 0xff && !jpg_at_eof(j)) c = jpg_get8(j);
      if (c != 0) {
        j->marker = c;
        j->nomore = 1;
        return;
      }
    }
    j->code_buffer |= (uint32_t)b << (24 - j->code_bits);
    j->code_bits += 8;
  } while (j->code_bits <= 24);
}

static uint32_t jpg_lrot(uint32_t x, int n) { return (x << n) | (x >> ((32 - n) & 31)); }

static int jpg_huff_decode(jpg_decoder *j, int ac, int idx) {
  if (j->code_bits < 16) jpg_grow(j);
  const jpg_huffman *h = ac ? &j->huff_ac[idx & 3] : &j->huff_dc[idx & 3];
  int c = (int)((j->code_buffer >> (32 - JPG_FAST_BITS)) & ((1u << JPG_FAST_BITS) - 1));
  int k = h->fast[c];
  if (k < 255) {
    int s = h->size[k];
    if (s > j->code_bits) return -1;
    j->code_buffer <<= s;
    j->code_bits -= s;
    return h->values[k];
  }
  uint32_t temp = j->code_buffer >> 16;
  for (k = JPG_FAST_BITS + 1;; ++k)
    if (k == 17 || temp < h->maxcode[k]) break;
  if (k == 17) {
    j->code_bits -= 16;
    return -1;
  }
  if (k > j->code_bits) return -1;
  c = (int)((j->code_buffer >> (32 - k)) & kBmask[k]) + h->delta[k];
  if (c < 0 || c >= 256) return -1;
  j->code_bits -= k;
  j->code_buffer <<= k;
  return h->values[c];
}

static int jpg_extend_receive(jpg_decoder *j, int n) {
  if (n <= 0 || n > 16) return 0;
  if (j->code_bits < n) jpg_grow(j);
  if (j->code_bits < n) return 0;
  int sgn = (int)(j->code_buffer >> 31);
  uint32_t k = jpg_lrot(j->code_buffer, n);
  j->code_buffer = k & ~kBmask[n];
  k &= kBmask[n];
  j->code_bits -= n;
  return (int)k + (kJbias[n & 15] & (sgn - 1));
}

static int jpg_get_bits(jpg_decoder *j, int n) {
  if (n <= 0 || n > 16) return 0;
  if (j->code_bits < n) jpg_grow(j);
  if (j->code_bits < n) return 0;
  uint32_t k = jpg_lrot(j->code_buffer, n);
  j->code_buffer = k & ~kBmask[n];
  k &= kBmask[n];
  j->code_bits -= n;
  return (int)k;
}

static int jpg_get_bit(jpg_decoder *j) {
  if (j->code_bits < 1) jpg_grow(j);
  if (j->code_bits < 1) return 0;
  uint32_t k = j->code_buffer;
  j->code_buffer <<= 1;
  --j->code_bits;
  return (k & 0x80000000u) != 0;
}

static void jpg_reset(jpg_decoder *j) {
  j->code_bits = 0;
  j->code_buffer = 0;
  j->nomore = 0;
  for (int i = 0; i < 4; i++) j->comp[i].dc_pred = 0;
  j->marker = JPG_MARKER_NONE;
  j->todo = j->restart_interval ? j->restart_interval : 0x7fffffff;
  j->eob_run = 0;
}

static int jpg_build_huffman(jpg_huffman *h, const int *__counted_by(16) count) {
  int k = 0;
  for (int i = 0; i < 16; ++i)
    for (int n = 0; n < count[i]; ++n) {
      if (k >= 256) return 0;
      h->size[k++] = (uint8_t)(i + 1);
    }
  h->size[k] = 0;
  unsigned code = 0;
  k = 0;
  for (int len = 1; len <= 16; ++len) {
    h->delta[len] = k - (int)code;
    if (h->size[k] == len) {
      while (k < 256 && h->size[k] == len) h->code[k++] = (uint16_t)(code++);
      if (code - 1 >= (1u << len)) return 0;
    }
    h->maxcode[len] = code << (16 - len);
    code <<= 1;
  }
  h->maxcode[17] = 0xffffffffu;
  for (int i = 0; i < (1 << JPG_FAST_BITS); ++i) h->fast[i] = 255;
  for (int i = 0; i < k; ++i) {
    int s = h->size[i];
    if (s <= JPG_FAST_BITS) {
      int c = h->code[i] << (JPG_FAST_BITS - s);
      int m = 1 << (JPG_FAST_BITS - s);
      for (int n = 0; n < m && c + n < (1 << JPG_FAST_BITS); ++n) h->fast[c + n] = (uint8_t)i;
    }
  }
  h->defined = 1;
  return 1;
}

/* ---------------------------------------------------------------- IDCT */

static inline uint8_t jpg_clamp(int32_t x) {
  if (x < 0) return 0;
  if (x > 255) return 255;
  return (uint8_t)x;
}

/* The IDCT runs in uint32_t so corrupt coefficients wrap exactly like stb's
 * int arithmetic (bit-identical output) without signed-overflow UB; values
 * are reinterpreted as int32_t only for the arithmetic right shifts. */
#define F2F(x) ((uint32_t)(int32_t)(((x)*4096 + 0.5)))
#define FSH(x) ((x)*4096u)
#define SAR(x, n) ((int32_t)(x) >> (n))
#define IDCT_1D(s0, s1, s2, s3, s4, s5, s6, s7)                       \
  uint32_t t0, t1, t2, t3, p1, p2, p3, p4, p5, x0, x1, x2, x3;           \
  p2 = (uint32_t)(s2);                                              \
  p3 = (uint32_t)(s6);                                                          \
  p1 = (p2 + p3) * F2F(0.5411961f);                                 \
  t2 = p1 + p3 * F2F(-1.847759065f);                                \
  t3 = p1 + p2 * F2F(0.765366865f);                                 \
  p2 = (uint32_t)(s0);                                              \
  p3 = (uint32_t)(s4);                                                          \
  t0 = FSH(p2 + p3);                                                \
  t1 = FSH(p2 - p3);                                                \
  x0 = t0 + t3;                                                     \
  x3 = t0 - t3;                                                     \
  x1 = t1 + t2;                                                     \
  x2 = t1 - t2;                                                     \
  t0 = (uint32_t)(s7);                                              \
  t1 = (uint32_t)(s5);                                              \
  t2 = (uint32_t)(s3);                                              \
  t3 = (uint32_t)(s1);                                                          \
  p3 = t0 + t2;                                                     \
  p4 = t1 + t3;                                                     \
  p1 = t0 + t3;                                                     \
  p2 = t1 + t2;                                                     \
  p5 = (p3 + p4) * F2F(1.175875602f);                               \
  t0 = t0 * F2F(0.298631336f);                                      \
  t1 = t1 * F2F(2.053119869f);                                      \
  t2 = t2 * F2F(3.072711026f);                                      \
  t3 = t3 * F2F(1.501321110f);                                      \
  p1 = p5 + p1 * F2F(-0.899976223f);                                \
  p2 = p5 + p2 * F2F(-2.562915447f);                                \
  p3 = p3 * F2F(-1.961570560f);                                     \
  p4 = p4 * F2F(-0.390180644f);                                     \
  t3 += p1 + p4;                                                    \
  t2 += p2 + p3;                                                    \
  t1 += p2 + p4;                                                    \
  t0 += p1 + p3;

/* One 1-D IDCT pass over 8 independent lanes: in[k * 8 + lane] is input
 * sample k of a lane, out[k * 8 + lane] its output k. Branch-free over the
 * lanes so compilers vectorize it. (stb's all-zero-AC column shortcut is
 * the same as the full formula, (d0 * 4096 + 512) >> 10 == 4 * d0.) */
static void jpg_idct_pass(const int32_t *__counted_by(64) in, int32_t *__counted_by(64) out,
                          uint32_t bias, int shift) {
  for (int lane = 0; lane < 8; ++lane) {
    IDCT_1D(in[lane], in[8 + lane], in[16 + lane], in[24 + lane], in[32 + lane], in[40 + lane],
            in[48 + lane], in[56 + lane])
    x0 += bias;
    x1 += bias;
    x2 += bias;
    x3 += bias;
    out[0 + lane] = SAR(x0 + t3, shift);
    out[56 + lane] = SAR(x0 - t3, shift);
    out[8 + lane] = SAR(x1 + t2, shift);
    out[48 + lane] = SAR(x1 - t2, shift);
    out[16 + lane] = SAR(x2 + t1, shift);
    out[40 + lane] = SAR(x2 - t1, shift);
    out[24 + lane] = SAR(x3 + t0, shift);
    out[32 + lane] = SAR(x3 - t0, shift);
  }
}

/* Write a bs x bs block (bs = 8 / reduce) at out[off], row stride `stride`.
 * Reduced sizes keep stb's samples: 1/2 odd rows/columns, 1/4 rows/columns
 * 2 and 6, 1/8 the DC average. */
static void jpg_idct(uint8_t *__counted_by(out_len) out, size_t out_len, size_t off,
                     size_t stride, const int16_t *__counted_by(64) d, int reduce) {
  if (reduce == 8) {
    int sample = ((int)d[0] + 4) >> 3;
    if (off < out_len) out[off] = jpg_clamp(sample + 128);
    return;
  }
  int bs = 8 / reduce;
  int ac = 0;
  for (int i = 1; i < 64; ++i) ac |= d[i];
  if (!ac) {
    /* DC-only block: column pass gives 4 * d0 in column 0 and zeros
     * elsewhere, so every row-pass output is this one value (exact). */
    uint32_t x = (uint32_t)((int32_t)d[0] * 4) * 4096u + 65536u + (128u << 17);
    uint8_t v = jpg_clamp(SAR(x, 17));
    for (int r = 0; r < bs; ++r) {
      size_t row = off + (size_t)r * stride;
      if (row > out_len || out_len - row < (size_t)bs) continue;
      for (int c = 0; c < bs; ++c) out[row + (size_t)c] = v;
    }
    return;
  }
  int32_t in[64], val[64], tr[64], res[64];
  for (int i = 0; i < 64; ++i) in[i] = d[i];
  jpg_idct_pass(in, val, 512u, 10); /* columns: lanes are columns */
  for (int r = 0; r < 8; ++r)       /* transpose: lanes become rows */
    for (int c = 0; c < 8; ++c) tr[c * 8 + r] = val[r * 8 + c];
  jpg_idct_pass(tr, res, 65536u + (128u << 17), 17); /* res[c * 8 + r] */
  static const int keep2[4] = {1, 3, 5, 7};
  static const int keep4[2] = {2, 6};
  for (int r = 0; r < bs; ++r) {
    int src = reduce == 1 ? r : (reduce == 2 ? keep2[r] : keep4[r & 1]);
    size_t row = off + (size_t)r * stride;
    if (row > out_len || out_len - row < (size_t)bs) continue; /* one check per row */
    if (reduce == 1) {
      for (int c = 0; c < 8; ++c) out[row + (size_t)c] = jpg_clamp(res[c * 8 + src]);
    } else if (reduce == 2) {
      for (int c = 0; c < 4; ++c) out[row + (size_t)c] = jpg_clamp(res[keep2[c] * 8 + src]);
    } else {
      out[row] = jpg_clamp(res[2 * 8 + src]);
      out[row + 1] = jpg_clamp(res[6 * 8 + src]);
    }
  }
}

/* -------------------------------------------------------- block decode */

static int jpg_decode_block(jpg_decoder *j, int16_t *__counted_by(64) data, int b) {
  int n = b & 3;
  int hd = j->comp[n].hd & 3, ha = j->comp[n].ha & 3, tq = j->comp[n].tq & 3;
  if (!j->huff_dc[hd].defined || !j->huff_ac[ha].defined) return 0;
  uint16_t dq[64];
  for (int i = 0; i < 64; i++) dq[i] = j->dequant[tq][i];
  int t = jpg_huff_decode(j, 0, hd);
  if (t < 0 || t > 15) return 0;
  for (int i = 0; i < 64; i++) data[i] = 0;
  int diff = t ? jpg_extend_receive(j, t) : 0;
  int64_t dc64 = (int64_t)j->comp[n].dc_pred + diff;
  if (dc64 < INT32_MIN / 2 || dc64 > INT32_MAX / 2) return 0;
  int dc = (int)dc64;
  j->comp[n].dc_pred = dc;
  int64_t q = (int64_t)dc * dq[0];
  if (q < -32768 || q > 32767) return 0;
  data[0] = (int16_t)q;
  int k = 1;
  do {
    int rs = jpg_huff_decode(j, 1, ha);
    if (rs < 0) return 0;
    int s = rs & 15;
    int r = rs >> 4;
    if (s == 0) {
      if (rs != 0xf0) break;
      k += 16;
    } else {
      k += r;
      int zig = kDezigzag[k++];
      data[zig] = (int16_t)(jpg_extend_receive(j, s) * dq[zig]);
    }
  } while (k < 64);
  return 1;
}

static int jpg_decode_block_prog_dc(jpg_decoder *j, int16_t *__counted_by(64) data, int b) {
  if (j->spec_end != 0) return 0;
  int n = b & 3;
  if (j->succ_high == 0) {
    int hd = j->comp[n].hd & 3;
    if (!j->huff_dc[hd].defined) return 0;
    for (int i = 0; i < 64; i++) data[i] = 0;
    int t = jpg_huff_decode(j, 0, hd);
    if (t < 0 || t > 15) return 0;
    int diff = t ? jpg_extend_receive(j, t) : 0;
    int64_t dc64 = (int64_t)j->comp[n].dc_pred + diff;
    if (dc64 < INT32_MIN / 2 || dc64 > INT32_MAX / 2) return 0;
    j->comp[n].dc_pred = (int)dc64;
    int64_t v = dc64 * ((int64_t)1 << j->succ_low);
    if (v < -32768 || v > 32767) return 0;
    data[0] = (int16_t)v;
  } else {
    if (jpg_get_bit(j)) data[0] = (int16_t)(data[0] + (1 << j->succ_low));
  }
  return 1;
}

static void jpg_refine(jpg_decoder *j, int16_t *__counted_by(64) data, int zig, int bit) {
  int16_t p = data[zig];
  if (p != 0 && jpg_get_bit(j) && (p & bit) == 0) data[zig] = (int16_t)(p > 0 ? p + bit : p - bit);
}

static int jpg_decode_block_prog_ac(jpg_decoder *j, int16_t *__counted_by(64) data, int b) {
  if (j->spec_start == 0) return 0;
  int ha = j->comp[b & 3].ha & 3;
  if (!j->huff_ac[ha].defined) return 0;
  if (j->succ_high == 0) {
    int shift = j->succ_low;
    if (j->eob_run) {
      --j->eob_run;
      return 1;
    }
    int k = j->spec_start;
    do {
      int rs = jpg_huff_decode(j, 1, ha);
      if (rs < 0) return 0;
      int s = rs & 15;
      int r = rs >> 4;
      if (s == 0) {
        if (r < 15) {
          j->eob_run = (1 << r);
          if (r) j->eob_run += jpg_get_bits(j, r);
          --j->eob_run;
          break;
        }
        k += 16;
      } else {
        k += r;
        int zig = kDezigzag[k++];
        data[zig] = (int16_t)(jpg_extend_receive(j, s) * (1 << shift));
      }
    } while (k <= j->spec_end);
  } else {
    int bit = 1 << j->succ_low;
    if (j->eob_run) {
      --j->eob_run;
      for (int k = j->spec_start; k <= j->spec_end && k < 64; ++k)
        jpg_refine(j, data, kDezigzag[k], bit);
    } else {
      int k = j->spec_start;
      do {
        int rs = jpg_huff_decode(j, 1, ha);
        if (rs < 0) return 0;
        int s = rs & 15;
        int r = rs >> 4;
        if (s == 0) {
          if (r < 15) {
            j->eob_run = (1 << r) - 1;
            if (r) j->eob_run += jpg_get_bits(j, r);
            r = 64; /* force end of block */
          }
        } else {
          if (s != 1) return 0;
          s = jpg_get_bit(j) ? bit : -bit;
        }
        while (k <= j->spec_end && k < 64) {
          int zig = kDezigzag[k++];
          if (data[zig] != 0) {
            jpg_refine(j, data, zig, bit);
          } else {
            if (r == 0) {
              data[zig] = (int16_t)s;
              break;
            }
            --r;
          }
        }
      } while (k <= j->spec_end);
    }
  }
  return 1;
}

/* ------------------------------------------------------- scan decoding */

/* After each MCU: count down the restart interval. Returns 0 when the scan
 * ends early (a non-RST marker), 1 to continue. */
static int jpg_mcu_done(jpg_decoder *j) {
  if (--j->todo <= 0) {
    if (j->code_bits < 24) jpg_grow(j);
    if (!(j->marker >= 0xd0 && j->marker <= 0xd7)) return 0;
    jpg_reset(j);
  }
  return 1;
}

static int jpg_baseline_block(jpg_decoder *j, int n, int bx, int by) {
  int16_t data[64];
  if (!jpg_decode_block(j, data, n)) return 0;
  int bs = 8 / j->reduce;
  int c = n & 3;
  if (j->comp[c].plane) {
    size_t off = (size_t)j->comp[c].w2 * (size_t)(by * bs) + (size_t)(bx * bs);
    jpg_idct(j->comp[c].plane, j->comp[c].plane_len, off, (size_t)j->comp[c].w2, data, j->reduce);
  }
  return 1;
}

/* The coefficient block (bx, by) of component n, as an offset (or SIZE_MAX). */
static size_t jpg_coeff_off(const jpg_component *cp, int bx, int by) {
  size_t off = ((size_t)by * (size_t)cp->coeff_w + (size_t)bx) * 64u;
  if (!cp->coeff || off + 64u > cp->coeff_len) return SIZE_MAX;
  return off;
}

static int jpg_prog_block(jpg_decoder *j, int n, int bx, int by, int dc_only) {
  int c = n & 3;
  size_t off = jpg_coeff_off(&j->comp[c], bx, by);
  if (off == SIZE_MAX || !j->comp[c].coeff) return 0;
  int16_t data[64];
  for (int i = 0; i < 64; i++) data[i] = j->comp[c].coeff[off + (size_t)i];
  int ok = (dc_only || j->spec_start == 0) ? jpg_decode_block_prog_dc(j, data, n)
                                           : jpg_decode_block_prog_ac(j, data, n);
  if (j->comp[c].coeff && off + 64u <= j->comp[c].coeff_len)
    for (int i = 0; i < 64; i++) j->comp[c].coeff[off + (size_t)i] = data[i];
  return ok;
}

static int jpg_parse_entropy(jpg_decoder *j) {
  jpg_reset(j);
  if (j->scan_n == 1) {
    int n = j->order[0];
    int w = (j->comp[n & 3].x + 7) >> 3;
    int h = (j->comp[n & 3].y + 7) >> 3;
    for (int by = 0; by < h; ++by)
      for (int bx = 0; bx < w; ++bx) {
        int ok = j->progressive ? jpg_prog_block(j, n, bx, by, 0) : jpg_baseline_block(j, n, bx, by);
        if (!ok) return 0;
        if (!jpg_mcu_done(j)) return 1;
      }
    return 1;
  }
  for (int my = 0; my < j->mcu_y; ++my)
    for (int mx = 0; mx < j->mcu_x; ++mx) {
      for (int k = 0; k < j->scan_n && k < 4; ++k) {
        int n = j->order[k];
        int ch = j->comp[n & 3].h, cv = j->comp[n & 3].v;
        for (int y = 0; y < cv; ++y)
          for (int x = 0; x < ch; ++x) {
            int bx = mx * ch + x;
            int by = my * cv + y;
            int ok = j->progressive ? jpg_prog_block(j, n, bx, by, 1)
                                    : jpg_baseline_block(j, n, bx, by);
            if (!ok) return 0;
          }
      }
      if (!jpg_mcu_done(j)) return 1;
    }
  return 1;
}

static void jpg_finish_progressive(jpg_decoder *j) {
  for (int n = 0; n < j->img_n; ++n) {
    jpg_component *cp = &j->comp[n];
    if (!cp->plane || !cp->coeff) continue;
    const uint16_t *__counted_by(64) dq = j->dequant[cp->tq & 3];
    int w = (cp->x + 7) >> 3;
    int h = (cp->y + 7) >> 3;
    for (int by = 0; by < h; ++by)
      for (int bx = 0; bx < w; ++bx) {
        size_t off = jpg_coeff_off(cp, bx, by);
        if (off == SIZE_MAX || !cp->coeff) continue;
        int16_t data[64];
        for (int i = 0; i < 64; ++i)
          data[i] = (int16_t)(cp->coeff[off + (size_t)i] * dq[i]);
        size_t poff = (size_t)cp->w2 * (size_t)(by * 8) + (size_t)(bx * 8);
        if (cp->plane) jpg_idct(cp->plane, cp->plane_len, poff, (size_t)cp->w2, data, 1);
      }
  }
}

/* ------------------------------------------------------------- headers */

static int jpg_process_marker(jpg_decoder *j, unsigned m) {
  int L;
  if (m == JPG_MARKER_NONE) return 0;
  if (m == 0xdd) { /* DRI */
    if (jpg_get16(j) != 4) return 0;
    j->restart_interval = (int)jpg_get16(j);
    return 1;
  }
  if (m == 0xdb) { /* DQT */
    L = (int)jpg_get16(j) - 2;
    while (L > 0) {
      unsigned q = jpg_get8(j);
      unsigned p = q >> 4, t = q & 15;
      if ((p != 0 && p != 1) || t > 3) return 0;
      for (int i = 0; i < 64; ++i)
        j->dequant[t][kDezigzag[i]] = (uint16_t)(p ? jpg_get16(j) : jpg_get8(j));
      L -= p ? 129 : 65;
    }
    return L == 0;
  }
  if (m == 0xc4) { /* DHT */
    L = (int)jpg_get16(j) - 2;
    while (L > 0) {
      int sizes[16];
      int n = 0;
      unsigned q = jpg_get8(j);
      unsigned tc = q >> 4, th = q & 15;
      if (tc > 1 || th > 3) return 0;
      for (int i = 0; i < 16; ++i) {
        sizes[i] = (int)jpg_get8(j);
        n += sizes[i];
      }
      if (n > 256) return 0;
      L -= 17;
      uint8_t vals[256];
      for (int i = 0; i < n; ++i) vals[i] = (uint8_t)jpg_get8(j);
      jpg_huffman *h = tc == 0 ? &j->huff_dc[th] : &j->huff_ac[th];
      if (!jpg_build_huffman(h, sizes)) return 0;
      for (int i = 0; i < n; ++i) h->values[i] = vals[i];
      L -= n;
    }
    return L == 0;
  }
  if ((m >= 0xe0 && m <= 0xef) || m == 0xfe) {
    L = (int)jpg_get16(j);
    if (L < 2) return 0;
    L -= 2;
    if (m == 0xe0 && L >= 5) {
      static const uint8_t tag[5] = {'J', 'F', 'I', 'F', 0};
      int ok = 1;
      for (int i = 0; i < 5; ++i)
        if (jpg_get8(j) != tag[i]) ok = 0;
      L -= 5;
      if (ok) j->jfif = 1;
    } else if (m == 0xee && L >= 12) {
      static const uint8_t tag[6] = {'A', 'd', 'o', 'b', 'e', 0};
      int ok = 1;
      for (int i = 0; i < 6; ++i)
        if (jpg_get8(j) != tag[i]) ok = 0;
      L -= 6;
      if (ok) {
        jpg_get8(j);  /* version */
        jpg_get16(j); /* flags0 */
        jpg_get16(j); /* flags1 */
        j->app14_color_transform = (int)jpg_get8(j);
        L -= 6;
      }
    }
    jpg_skip(j, L);
    return 1;
  }
  return 0;
}

static int jpg_alloc_component(const npdf_codec_allocator *_Nullable a, jpg_component *cp,
                               int progressive) {
  size_t plane = 0;
  if (!npdf_size_mul((size_t)cp->w2, (size_t)cp->h2, &plane) || plane == 0) return 0;
  uint8_t *_Owned _Nullable p = jpg_alloc_bytes(a, plane);
  if (!p) return 0;
  if (cp->plane) jpg_free(a, _Take(cp->plane));
  cp->plane_len = plane;
  cp->plane = p;
  if (progressive) {
    size_t blocks = 0, n = 0;
    int ch = cp->h2 / 8;
    if (!npdf_size_mul((size_t)cp->coeff_w, (size_t)ch, &blocks) ||
        !npdf_size_mul(blocks, 64u, &n) || n == 0)
      return 0;
    int16_t *_Owned _Nullable c = jpg_alloc_i16(a, n);
    if (!c) return 0;
    if (cp->coeff) jpg_free(a, _Take(cp->coeff));
    cp->coeff_len = n;
    cp->coeff = c;
  }
  return 1;
}

static int jpg_frame_header(jpg_decoder *j, const npdf_codec_allocator *_Nullable a) {
  if (j->frame_seen) return 0;
  j->frame_seen = 1;
  int Lf = (int)jpg_get16(j);
  if (Lf < 11) return 0;
  if (jpg_get8(j) != 8) return 0;
  j->img_y = (int)jpg_get16(j);
  j->img_x = (int)jpg_get16(j);
  if (j->img_y == 0 || j->img_x == 0) return 0;
  if ((unsigned)j->img_x > JPG_MAX_DIM || (unsigned)j->img_y > JPG_MAX_DIM) return 0;
  int c = (int)jpg_get8(j);
  if (c != 1 && c != 3 && c != 4) return 0;
  j->img_n = c;
  if (Lf != 8 + 3 * c) return 0;
  j->rgb = 0;
  static const uint8_t rgb[3] = {'R', 'G', 'B'};
  for (int i = 0; i < c; ++i) {
    int id = (int)jpg_get8(j);
    unsigned q = jpg_get8(j);
    int tq = (int)jpg_get8(j);
    if (c == 3 && id == rgb[i % 3]) ++j->rgb;
    j->comp[i].id = id;
    j->comp[i].h = (int)(q >> 4);
    j->comp[i].v = (int)(q & 15);
    j->comp[i].tq = tq;
    if (!j->comp[i].h || j->comp[i].h > 4 || !j->comp[i].v || j->comp[i].v > 4 || tq > 3)
      return 0;
  }
  size_t total = 0;
  if (!npdf_size_mul3((size_t)j->img_x, (size_t)j->img_y, (size_t)c, &total) ||
      total > JPG_MAX_SAMPLES)
    return 0;

  if (j->progressive) j->reduce = 1; /* as before: full-resolution path */
  int bs = 8 / j->reduce;
  j->h_max = 1;
  j->v_max = 1;
  for (int i = 0; i < c; ++i) {
    if (j->comp[i].h > j->h_max) j->h_max = j->comp[i].h;
    if (j->comp[i].v > j->v_max) j->v_max = j->comp[i].v;
  }
  for (int i = 0; i < c; ++i)
    if (j->h_max % j->comp[i].h != 0 || j->v_max % j->comp[i].v != 0) return 0;
  int mcu_w = j->h_max * 8, mcu_h = j->v_max * 8;
  j->mcu_x = (j->img_x + mcu_w - 1) / mcu_w;
  j->mcu_y = (j->img_y + mcu_h - 1) / mcu_h;
  /* Every block needs at least one bit of entropy-coded data (its DC
   * code). A header claiming far more blocks than the input could hold is
   * a decompression bomb (a 1 KB file declaring 62M samples); allow 64x
   * slack so truncated-but-real images still decode their first part. */
  uint64_t blocks = 0;
  for (int i = 0; i < c; ++i)
    blocks += (uint64_t)j->mcu_x * (uint64_t)j->comp[i].h * (uint64_t)j->mcu_y *
              (uint64_t)j->comp[i].v;
  if (blocks > (uint64_t)j->size * 8u * 64u) return 0;
  for (int i = 0; i < c; ++i) {
    jpg_component *cp = &j->comp[i];
    cp->x = (j->img_x * cp->h + j->h_max - 1) / j->h_max;
    cp->y = (j->img_y * cp->v + j->v_max - 1) / j->v_max;
    cp->w2 = j->mcu_x * cp->h * bs;
    cp->h2 = j->mcu_y * cp->v * bs;
    cp->coeff_w = j->mcu_x * cp->h;
    if (!jpg_alloc_component(a, cp, j->progressive)) return 0;
  }
  return 1;
}

static int jpg_scan_header(jpg_decoder *j) {
  int Ls = (int)jpg_get16(j);
  j->scan_n = (int)jpg_get8(j);
  if (j->scan_n < 1 || j->scan_n > 4 || j->scan_n > j->img_n) return 0;
  if (Ls != 6 + 2 * j->scan_n) return 0;
  for (int i = 0; i < j->scan_n; ++i) {
    int id = (int)jpg_get8(j);
    unsigned q = jpg_get8(j);
    int which = 0;
    while (which < j->img_n && j->comp[which].id != id) which++;
    if (which == j->img_n) return 0;
    j->comp[which].hd = (int)(q >> 4);
    j->comp[which].ha = (int)(q & 15);
    if (j->comp[which].hd > 3 || j->comp[which].ha > 3) return 0;
    j->order[i] = which;
  }
  j->spec_start = (int)jpg_get8(j);
  j->spec_end = (int)jpg_get8(j);
  unsigned aa = jpg_get8(j);
  j->succ_high = (int)(aa >> 4);
  j->succ_low = (int)(aa & 15);
  if (j->progressive) {
    if (j->spec_start > 63 || j->spec_end > 63 || j->spec_start > j->spec_end ||
        j->succ_high > 13 || j->succ_low > 13)
      return 0;
  } else {
    if (j->spec_start != 0 || j->succ_high != 0 || j->succ_low != 0) return 0;
    j->spec_end = 63;
  }
  return 1;
}

static unsigned jpg_skip_junk(jpg_decoder *j) {
  while (!jpg_at_eof(j)) {
    unsigned x = jpg_get8(j);
    while (x == 0xff) {
      if (jpg_at_eof(j)) return JPG_MARKER_NONE;
      x = jpg_get8(j);
      if (x != 0x00 && x != 0xff) return x;
    }
  }
  return JPG_MARKER_NONE;
}

static int jpg_is_sof(unsigned m) { return m == 0xc0 || m == 0xc1 || m == 0xc2; }

static int jpg_decode_image(jpg_decoder *j, const npdf_codec_allocator *_Nullable a) {
  j->jfif = 0;
  j->app14_color_transform = -1;
  j->marker = JPG_MARKER_NONE;
  j->restart_interval = 0;
  if (jpg_get_marker(j) != 0xd8) return 0; /* SOI */
  unsigned m = jpg_get_marker(j);
  while (!jpg_is_sof(m)) {
    if (!jpg_process_marker(j, m)) return 0;
    m = jpg_get_marker(j);
    while (m == JPG_MARKER_NONE) {
      if (jpg_at_eof(j)) return 0;
      m = jpg_get_marker(j);
    }
  }
  j->progressive = m == 0xc2;
  if (!jpg_frame_header(j, a)) return 0;
  m = jpg_get_marker(j);
  while (m != 0xd9) { /* EOI */
    if (m == 0xda) {
      if (!jpg_scan_header(j)) return 0;
      if (!jpg_parse_entropy(j)) return 0;
      if (j->marker == JPG_MARKER_NONE) j->marker = jpg_skip_junk(j);
      m = jpg_get_marker(j);
      if (m >= 0xd0 && m <= 0xd7) m = jpg_get_marker(j);
    } else if (m == 0xdc) { /* DNL */
      int Ld = (int)jpg_get16(j);
      int NL = (int)jpg_get16(j);
      if (Ld != 4 || NL != j->img_y) return 0;
      m = jpg_get_marker(j);
    } else {
      if (!jpg_process_marker(j, m)) break; /* as stb: keep what we have */
      m = jpg_get_marker(j);
    }
    if (m == JPG_MARKER_NONE && jpg_at_eof(j)) break;
  }
  if (j->progressive) jpg_finish_progressive(j);
  return 1;
}

/* ------------------------------------------------ resampling + output */

typedef struct {
  int hs, vs, ystep, ypos, w_lores;
  size_t line0, line1; /* row offsets into the component plane */
} jpg_resample;

static uint8_t jpg_div4(int x) { return (uint8_t)(x >> 2); }
static uint8_t jpg_div16(int x) { return (uint8_t)(x >> 4); }

/* One output row of component cp into lb (length lb_len). */
static void jpg_resample_row(const jpg_component *cp, const jpg_resample *r, int y_bot,
                             uint8_t *__counted_by(lb_len) lb, size_t lb_len) {
  if (!cp->plane) return;
  const uint8_t *pl = cp->plane;
  size_t plen = cp->plane_len;
  size_t nr = y_bot ? r->line1 : r->line0; /* near */
  size_t fr = y_bot ? r->line0 : r->line1; /* far */
  int w = r->w_lores;
  if (w <= 0) return;
  if (nr + (size_t)w > plen || fr + (size_t)w > plen) return;
  if (r->hs == 1 && r->vs == 1) {
    for (int i = 0; i < w && (size_t)i < lb_len; ++i) lb[i] = pl[nr + (size_t)i];
  } else if (r->hs == 1 && r->vs == 2) {
    for (int i = 0; i < w && (size_t)i < lb_len; ++i)
      lb[i] = jpg_div4(3 * pl[nr + (size_t)i] + pl[fr + (size_t)i] + 2);
  } else if (r->hs == 2 && r->vs == 1) {
    if ((size_t)(2 * w) > lb_len) return;
    if (w == 1) {
      lb[0] = lb[1] = pl[nr];
      return;
    }
    lb[0] = pl[nr];
    lb[1] = jpg_div4(pl[nr] * 3 + pl[nr + 1] + 2);
    int i;
    for (i = 1; i < w - 1; ++i) {
      int n = 3 * pl[nr + (size_t)i] + 2;
      lb[i * 2] = jpg_div4(n + pl[nr + (size_t)i - 1]);
      lb[i * 2 + 1] = jpg_div4(n + pl[nr + (size_t)i + 1]);
    }
    lb[i * 2] = jpg_div4(pl[nr + (size_t)w - 2] * 3 + pl[nr + (size_t)w - 1] + 2);
    lb[i * 2 + 1] = pl[nr + (size_t)w - 1];
  } else if (r->hs == 2 && r->vs == 2) {
    if ((size_t)(2 * w) > lb_len) return;
    if (w == 1) {
      lb[0] = lb[1] = jpg_div4(3 * pl[nr] + pl[fr] + 2);
      return;
    }
    int t1 = 3 * pl[nr] + pl[fr];
    lb[0] = jpg_div4(t1 + 2);
    for (int i = 1; i < w; ++i) {
      int t0 = t1;
      t1 = 3 * pl[nr + (size_t)i] + pl[fr + (size_t)i];
      lb[i * 2 - 1] = jpg_div16(3 * t0 + t1 + 8);
      lb[i * 2] = jpg_div16(3 * t1 + t0 + 8);
    }
    lb[w * 2 - 1] = jpg_div4(t1 + 2);
  } else {
    for (int i = 0; i < w; ++i)
      for (int k = 0; k < r->hs; ++k) {
        size_t o = (size_t)i * (size_t)r->hs + (size_t)k;
        if (o < lb_len) lb[o] = pl[nr + (size_t)i];
      }
  }
}

#define FLOAT2FIXED(x) (((int)((x)*4096.0f + 0.5f)) * 256)

static inline void jpg_ycc_to_rgb(int y, int cb, int cr, uint8_t *__counted_by(3) out) {
  int y_fixed = (y << 20) + (1 << 19);
  cr -= 128;
  cb -= 128;
  int r = y_fixed + cr * FLOAT2FIXED(1.40200f);
  int g = y_fixed + (cr * -FLOAT2FIXED(0.71414f)) +
          ((int)((unsigned)(cb * -FLOAT2FIXED(0.34414f)) & 0xffff0000u));
  int b = y_fixed + cb * FLOAT2FIXED(1.77200f);
  out[0] = jpg_clamp(r >> 20);
  out[1] = jpg_clamp(g >> 20);
  out[2] = jpg_clamp(b >> 20);
}

/* Line buffers for the (at most 4) components. */
typedef struct {
  size_t len;
  uint8_t *_Owned _Nullable __counted_by_or_null(len) b0;
  uint8_t *_Owned _Nullable __counted_by_or_null(len) b1;
  uint8_t *_Owned _Nullable __counted_by_or_null(len) b2;
  uint8_t *_Owned _Nullable __counted_by_or_null(len) b3;
} jpg_lines;

static void jpg_line_fill(jpg_lines *l, int k, const jpg_component *cp, const jpg_resample *r,
                          int y_bot) {
  if (k == 0 && l->b0) jpg_resample_row(cp, r, y_bot, l->b0, l->len);
  if (k == 1 && l->b1) jpg_resample_row(cp, r, y_bot, l->b1, l->len);
  if (k == 2 && l->b2) jpg_resample_row(cp, r, y_bot, l->b2, l->len);
  if (k == 3 && l->b3) jpg_resample_row(cp, r, y_bot, l->b3, l->len);
}

static void jpg_lines_free(const npdf_codec_allocator *_Nullable a, jpg_lines *_Empties l) {
  if (l->b0) jpg_free(a, _Take(l->b0));
  if (l->b1) jpg_free(a, _Take(l->b1));
  if (l->b2) jpg_free(a, _Take(l->b2));
  if (l->b3) jpg_free(a, _Take(l->b3));
}

static int jpg_lines_alloc(const npdf_codec_allocator *_Nullable a, jpg_lines *l, size_t len) {
  uint8_t *_Owned _Nullable a0 = jpg_alloc_bytes(a, len);
  uint8_t *_Owned _Nullable a1 = jpg_alloc_bytes(a, len);
  uint8_t *_Owned _Nullable a2 = jpg_alloc_bytes(a, len);
  uint8_t *_Owned _Nullable a3 = jpg_alloc_bytes(a, len);
  jpg_lines_free(a, l);
  l->len = len;
  l->b0 = a0;
  l->b1 = a1;
  l->b2 = a2;
  l->b3 = a3;
  return l->b0 && l->b1 && l->b2 && l->b3;
}

static uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
    jpg_output(jpg_decoder *j, const npdf_codec_allocator *_Nullable a, size_t *out_size,
               int *ow, int *oh, int *on) {
  *out_size = 0;
  int reduce = j->reduce;
  int output_x = (j->img_x + reduce - 1) / reduce;
  int output_y = (j->img_y + reduce - 1) / reduce;
  int n = j->img_n >= 3 ? j->img_n : 1;
  int is_rgb = j->img_n == 3 && (j->rgb == 3 || (j->app14_color_transform == 0 && !j->jfif));
  int decode_n = j->img_n;
  size_t total = 0;
  if (!npdf_size_mul3((size_t)output_x, (size_t)output_y, (size_t)n, &total) || total == 0)
    return NULL;

  jpg_resample res[4];
  for (int k = 0; k < decode_n; ++k) {
    jpg_resample *r = &res[k];
    r->hs = j->h_max / j->comp[k].h;
    r->vs = j->v_max / j->comp[k].v;
    r->ystep = r->vs >> 1;
    r->w_lores = (output_x + r->hs - 1) / r->hs;
    r->ypos = 0;
    r->line0 = r->line1 = 0;
  }
  jpg_lines lines = {0};
  int ok = jpg_lines_alloc(a, &lines, (size_t)output_x + 3);
  if (!ok) {
    jpg_lines_free(a, &lines);
    return NULL;
  }
  uint8_t *_Owned _Nullable output = jpg_alloc_bytes(a, total);
  if (!output) {
    jpg_lines_free(a, &lines);
    return NULL;
  }
  for (int y = 0; y < output_y; ++y) {
    for (int k = 0; k < decode_n; ++k) {
      jpg_resample *r = &res[k];
      int y_bot = r->ystep >= (r->vs >> 1);
      jpg_line_fill(&lines, k, &j->comp[k], r, y_bot);
      if (++r->ystep >= r->vs) {
        r->ystep = 0;
        r->line0 = r->line1;
        if (++r->ypos < (j->comp[k].y + reduce - 1) / reduce) r->line1 += (size_t)j->comp[k].w2;
      }
    }
    size_t row = (size_t)y * (size_t)output_x * (size_t)n;
    if (row > total || total - row < (size_t)output_x * (size_t)n) break;
    if (!lines.b0 || !lines.b1 || !lines.b2 || !lines.b3) break;
    if (lines.len < (size_t)output_x) break;
    const uint8_t *l0 = lines.b0;
    const uint8_t *l1 = lines.b1;
    const uint8_t *l2 = lines.b2;
    const uint8_t *l3 = lines.b3;
    if (n == 1) {
      for (int x = 0; x < output_x; ++x) output[row + (size_t)x] = l0[x];
      continue;
    }
    if (n == 4) { /* the inks as they are stored */
      for (int x = 0; x < output_x; ++x) {
        size_t o = row + (size_t)x * 4u;
        uint8_t px[3] = {l0[x], l1[x], l2[x]};
        if (j->app14_color_transform == 2) { /* YCCK */
          jpg_ycc_to_rgb(l0[x], l1[x], l2[x], px);
          for (int k = 0; k < 3; ++k) px[k] = (uint8_t)(255 - px[k]);
        }
        output[o] = px[0];
        output[o + 1] = px[1];
        output[o + 2] = px[2];
        output[o + 3] = l3[x];
      }
      continue;
    }
    for (int x = 0; x < output_x; ++x) {
      size_t o = row + (size_t)x * 3u;
      uint8_t px[3];
      if (is_rgb) {
        px[0] = l0[x];
        px[1] = l1[x];
        px[2] = l2[x];
      } else {
        jpg_ycc_to_rgb(l0[x], l1[x], l2[x], px);
      }
      output[o] = px[0];
      output[o + 1] = px[1];
      output[o + 2] = px[2];
    }
  }
  jpg_lines_free(a, &lines);
  *out_size = total;
  *ow = output_x;
  *oh = output_y;
  *on = n;
  return output;
}

/* ---------------------------------------------------------------- API */

static void jpg_destroy(jpg_decoder *_Empties j, const npdf_codec_allocator *_Nullable a) {
  for (int i = 0; i < 4; ++i) {
    if (j->comp[i].plane) jpg_free(a, _Take(j->comp[i].plane));
    if (j->comp[i].coeff) jpg_free(a, _Take(j->comp[i].coeff));
  }
  if (j->data) jpg_free(a, _Take(j->data));
}

static uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
    npdf_jpeg_decode_impl(const npdf_codec_allocator *_Nullable allocator,
                          const uint8_t *__counted_by(size) data, size_t size, int reduction,
                          size_t *out_size, int *width, int *height, int *channels) {
  *out_size = 0;
  *width = 0;
  *height = 0;
  *channels = 0;
  if (size == 0 || size > 0x7fffffff) return NULL;
  jpg_decoder *_Owned _Nullable j = jpg_alloc_decoder(allocator);
  if (!j) return NULL;
  uint8_t *_Owned _Nullable copy = jpg_alloc_bytes(allocator, size);
  if (!copy) {
    jpg_free_decoder(allocator, _Take(j));
    return NULL;
  }
  for (size_t i = 0; i < size; ++i) copy[i] = data[i];
  j->size = size;
  j->data = copy;
  j->marker = JPG_MARKER_NONE;
  j->reduce = (reduction == 2 || reduction == 4 || reduction == 8) ? reduction : 1;

  uint8_t *_Owned _Nullable out = NULL;
  size_t n = 0;
  int w = 0, h = 0, c = 0;
  if (jpg_decode_image(j, allocator) && j->img_n > 0)
    out = jpg_output(j, allocator, &n, &w, &h, &c);
  jpg_destroy(j, allocator);
  jpg_free_decoder(allocator, _Take(j));
  if (!out) return NULL;
  *out_size = n;
  *width = w;
  *height = h;
  *channels = c;
  return out;
}

uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
    npdf_jpeg_decode_alloc(const npdf_codec_allocator *_Nullable allocator,
                           const uint8_t *__counted_by(size) data, size_t size, int reduction,
                           size_t *out_size, int *width, int *height, int *channels) {
  return npdf_jpeg_decode_impl(allocator, data, size, reduction, out_size, width, height,
                               channels);
}

uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
    npdf_jpeg_decode(const uint8_t *__counted_by(size) data, size_t size, int reduction,
                     size_t *out_size, int *width, int *height, int *channels) {
  return npdf_jpeg_decode_impl(NULL, data, size, reduction, out_size, width, height, channels);
}
