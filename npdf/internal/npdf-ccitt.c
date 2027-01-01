/* SPDX-License-Identifier: BSD-3-Clause AND Apache-2.0
 * npdf-ccitt — Pure C11 CCITT Fax decoder
 *
 * Ported from src/ccitt-decoder.hh (PDFium faxmodule.cpp, BSD-3-Clause,
 * Copyright 2014 The PDFium Authors / Foxit Software Inc.) to C11.
 */
#include "npdf-ccitt.h"

#include <string.h>

#define CCITT_MAX_IMAGE_DIMENSION 65535

static const npdf_codec_allocator kDefaultAllocator = {NULL, NULL, NULL, NULL};

static void ccitt_free(const npdf_codec_allocator *_Nullable a,
                       void *_Owned _Nullable p) {
  if (p) npdf_codec_free(a ? a : &kDefaultAllocator, p);
}

__unsafe static uint8_t *_Owned _Nullable __counted_by_or_null(count)
ccitt_alloc_bytes(const npdf_codec_allocator *_Nullable a, size_t count) {
  __unsafe {
    void *_Owned _Nullable __single raw =
        npdf_codec_alloc(a ? a : &kDefaultAllocator, count);
    if (!raw) return NULL;
    uint8_t *_Owned _Nullable __bidi_indexable p =
        (uint8_t *_Owned __counted_by(count) __bidi_indexable)
            __unsafe_forge_bidi_indexable(uint8_t *, raw, count);
    npdf_memset_bytes(p, 0, count);
    return p;
  }
}

static const uint8_t kOneLeadPos[256] = {
    8, 7, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4, 4, 3, 3, 3, 3, 3, 3, 3, 3,
    3, 3, 3, 3, 3, 3, 3, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static const uint8_t kFaxBlackRunIns[] = {
    0,          2,          0x02,       3,          0,          0x03,
    2,          0,          2,          0x02,       1,          0,
    0x03,       4,          0,          2,          0x02,       6,
    0,          0x03,       5,          0,          1,          0x03,
    7,          0,          2,          0x04,       9,          0,
    0x05,       8,          0,          3,          0x04,       10,
    0,          0x05,       11,         0,          0x07,       12,
    0,          2,          0x04,       13,         0,          0x07,
    14,         0,          1,          0x18,       15,         0,
    5,          0x08,       18,         0,          0x0f,       64,
    0,          0x17,       16,         0,          0x18,       17,
    0,          0x37,       0,          0,          10,         0x08,
    0x00,       0x07,       0x0c,       0x40,       0x07,       0x0d,
    0x80,       0x07,       0x17,       24,         0,          0x18,
    25,         0,          0x28,       23,         0,          0x37,
    22,         0,          0x67,       19,         0,          0x68,
    20,         0,          0x6c,       21,         0,          54,
    0x12,       1984 % 256, 1984 / 256, 0x13,       2048 % 256, 2048 / 256,
    0x14,       2112 % 256, 2112 / 256, 0x15,       2176 % 256, 2176 / 256,
    0x16,       2240 % 256, 2240 / 256, 0x17,       2304 % 256, 2304 / 256,
    0x1c,       2368 % 256, 2368 / 256, 0x1d,       2432 % 256, 2432 / 256,
    0x1e,       2496 % 256, 2496 / 256, 0x1f,       2560 % 256, 2560 / 256,
    0x24,       52,         0,          0x27,       55,         0,
    0x28,       56,         0,          0x2b,       59,         0,
    0x2c,       60,         0,          0x33,       320 % 256,  320 / 256,
    0x34,       384 % 256,  384 / 256,  0x35,       448 % 256,  448 / 256,
    0x37,       53,         0,          0x38,       54,         0,
    0x52,       50,         0,          0x53,       51,         0,
    0x54,       44,         0,          0x55,       45,         0,
    0x56,       46,         0,          0x57,       47,         0,
    0x58,       57,         0,          0x59,       58,         0,
    0x5a,       61,         0,          0x5b,       256 % 256,  256 / 256,
    0x64,       48,         0,          0x65,       49,         0,
    0x66,       62,         0,          0x67,       63,         0,
    0x68,       30,         0,          0x69,       31,         0,
    0x6a,       32,         0,          0x6b,       33,         0,
    0x6c,       40,         0,          0x6d,       41,         0,
    0xc8,       128,        0,          0xc9,       192,        0,
    0xca,       26,         0,          0xcb,       27,         0,
    0xcc,       28,         0,          0xcd,       29,         0,
    0xd2,       34,         0,          0xd3,       35,         0,
    0xd4,       36,         0,          0xd5,       37,         0,
    0xd6,       38,         0,          0xd7,       39,         0,
    0xda,       42,         0,          0xdb,       43,         0,
    20,         0x4a,       640 % 256,  640 / 256,  0x4b,       704 % 256,
    704 / 256,  0x4c,       768 % 256,  768 / 256,  0x4d,       832 % 256,
    832 / 256,  0x52,       1280 % 256, 1280 / 256, 0x53,       1344 % 256,
    1344 / 256, 0x54,       1408 % 256, 1408 / 256, 0x55,       1472 % 256,
    1472 / 256, 0x5a,       1536 % 256, 1536 / 256, 0x5b,       1600 % 256,
    1600 / 256, 0x64,       1664 % 256, 1664 / 256, 0x65,       1728 % 256,
    1728 / 256, 0x6c,       512 % 256,  512 / 256,  0x6d,       576 % 256,
    576 / 256,  0x72,       896 % 256,  896 / 256,  0x73,       960 % 256,
    960 / 256,  0x74,       1024 % 256, 1024 / 256, 0x75,       1088 % 256,
    1088 / 256, 0x76,       1152 % 256, 1152 / 256, 0x77,       1216 % 256,
    1216 / 256, 0xff};

static const uint8_t kFaxWhiteRunIns[] = {
    0,          0,          0,          6,          0x07,       2,
    0,          0x08,       3,          0,          0x0B,       4,
    0,          0x0C,       5,          0,          0x0E,       6,
    0,          0x0F,       7,          0,          6,          0x07,
    10,         0,          0x08,       11,         0,          0x12,
    128,        0,          0x13,       8,          0,          0x14,
    9,          0,          0x1b,       64,         0,          9,
    0x03,       13,         0,          0x07,       1,          0,
    0x08,       12,         0,          0x17,       192,        0,
    0x18,       1664 % 256, 1664 / 256, 0x2a,       16,         0,
    0x2B,       17,         0,          0x34,       14,         0,
    0x35,       15,         0,          12,         0x03,       22,
    0,          0x04,       23,         0,          0x08,       20,
    0,          0x0c,       19,         0,          0x13,       26,
    0,          0x17,       21,         0,          0x18,       28,
    0,          0x24,       27,         0,          0x27,       18,
    0,          0x28,       24,         0,          0x2B,       25,
    0,          0x37,       256 % 256,  256 / 256,  42,         0x02,
    29,         0,          0x03,       30,         0,          0x04,
    45,         0,          0x05,       46,         0,          0x0a,
    47,         0,          0x0b,       48,         0,          0x12,
    33,         0,          0x13,       34,         0,          0x14,
    35,         0,          0x15,       36,         0,          0x16,
    37,         0,          0x17,       38,         0,          0x1a,
    31,         0,          0x1b,       32,         0,          0x24,
    53,         0,          0x25,       54,         0,          0x28,
    39,         0,          0x29,       40,         0,          0x2a,
    41,         0,          0x2b,       42,         0,          0x2c,
    43,         0,          0x2d,       44,         0,          0x32,
    61,         0,          0x33,       62,         0,          0x34,
    63,         0,          0x35,       0,          0,          0x36,
    320 % 256,  320 / 256,  0x37,       384 % 256,  384 / 256,  0x4a,
    59,         0,          0x4b,       60,         0,          0x52,
    49,         0,          0x53,       50,         0,          0x54,
    51,         0,          0x55,       52,         0,          0x58,
    55,         0,          0x59,       56,         0,          0x5a,
    57,         0,          0x5b,       58,         0,          0x64,
    448 % 256,  448 / 256,  0x65,       512 % 256,  512 / 256,  0x67,
    640 % 256,  640 / 256,  0x68,       576 % 256,  576 / 256,  16,
    0x98,       1472 % 256, 1472 / 256, 0x99,       1536 % 256, 1536 / 256,
    0x9a,       1600 % 256, 1600 / 256, 0x9b,       1728 % 256, 1728 / 256,
    0xcc,       704 % 256,  704 / 256,  0xcd,       768 % 256,  768 / 256,
    0xd2,       832 % 256,  832 / 256,  0xd3,       896 % 256,  896 / 256,
    0xd4,       960 % 256,  960 / 256,  0xd5,       1024 % 256, 1024 / 256,
    0xd6,       1088 % 256, 1088 / 256, 0xd7,       1152 % 256, 1152 / 256,
    0xd8,       1216 % 256, 1216 / 256, 0xd9,       1280 % 256, 1280 / 256,
    0xda,       1344 % 256, 1344 / 256, 0xdb,       1408 % 256, 1408 / 256,
    0,          3,          0x08,       1792 % 256, 1792 / 256, 0x0c,
    1856 % 256, 1856 / 256, 0x0d,       1920 % 256, 1920 / 256, 10,
    0x12,       1984 % 256, 1984 / 256, 0x13,       2048 % 256, 2048 / 256,
    0x14,       2112 % 256, 2112 / 256, 0x15,       2176 % 256, 2176 / 256,
    0x16,       2240 % 256, 2240 / 256, 0x17,       2304 % 256, 2304 / 256,
    0x1c,       2368 % 256, 2368 / 256, 0x1d,       2432 % 256, 2432 / 256,
    0x1e,       2496 % 256, 2496 / 256, 0x1f,       2560 % 256, 2560 / 256,
    0xff,
};

static uint32_t ccitt_next_bit(const uint8_t *__counted_by(src_size) src, size_t src_size,
                               uint32_t *bitpos) {
  if (*bitpos / 8 >= src_size) {
    return 0;
  }
  uint32_t pos = (*bitpos)++;
  return !!(src[pos / 8] & (1 << (7 - pos % 8)));
}

static int ccitt_find_bit(const uint8_t *__counted_by(data_size) data, size_t data_size, int max_pos,
                          int start_pos, int bit) {
  if (start_pos < 0) start_pos = 0;
  if (start_pos >= max_pos) return max_pos;

  uint8_t bit_xor = bit ? 0x00 : 0xff;
  int bit_offset = start_pos % 8;
  if (bit_offset) {
    int byte_pos = start_pos / 8;
    if ((size_t)byte_pos >= data_size) return max_pos;
    uint8_t d = (uint8_t)((data[byte_pos] ^ bit_xor) & (0xff >> bit_offset));
    if (d) {
      int result = byte_pos * 8 + kOneLeadPos[d];
      return result < max_pos ? result : max_pos;
    }
    start_pos += 7;
  }

  int max_byte = (max_pos + 7) / 8;
  int byte_pos = start_pos / 8;

  static const int kBulkReadSize = 8;
  if (max_byte >= kBulkReadSize && byte_pos < max_byte - kBulkReadSize) {
    uint8_t skip_block[8];
    for (int _b = 0; _b < 8; ++_b) skip_block[_b] = bit ? 0 : 0xff;
    while (byte_pos < max_byte - kBulkReadSize &&
           (size_t)(byte_pos + kBulkReadSize) <= data_size &&
           npdf_memcmp_bytes(data + byte_pos, skip_block, kBulkReadSize) == 0) {
      byte_pos += kBulkReadSize;
    }
  }

  while (byte_pos < max_byte && (size_t)byte_pos < data_size) {
    uint8_t d = (uint8_t)(data[byte_pos] ^ bit_xor);
    if (d) {
      int result = byte_pos * 8 + kOneLeadPos[d];
      return result < max_pos ? result : max_pos;
    }
    ++byte_pos;
  }
  return max_pos;
}

static void ccitt_g4_find_b1b2(const uint8_t *__counted_by(ref_size) ref, size_t ref_size, int columns,
                               int a0, int a0color, int *b1, int *b2) {
  int first_bit = (a0 < 0) ? 1
                  : ((size_t)(a0 / 8) < ref_size &&
                     (ref[a0 / 8] & (1 << (7 - a0 % 8))) != 0);
  *b1 = ccitt_find_bit(ref, ref_size, columns, a0 + 1, !first_bit);
  if (*b1 >= columns) {
    *b1 = *b2 = columns;
    return;
  }
  if (first_bit == !a0color) {
    *b1 = ccitt_find_bit(ref, ref_size, columns, *b1 + 1, first_bit);
    first_bit = !first_bit;
  }
  if (*b1 >= columns) {
    *b1 = *b2 = columns;
    return;
  }
  *b2 = ccitt_find_bit(ref, ref_size, columns, *b1 + 1, first_bit);
}

static void ccitt_fill_bits(uint8_t *__counted_by(dest_size) dest, size_t dest_size, int columns,
                            int startpos, int endpos) {
  if (startpos < 0) startpos = 0;
  if (endpos > columns) endpos = columns;
  if (endpos < 0) endpos = 0;
  if (startpos >= endpos) return;

  uint32_t first_byte = (uint32_t)(startpos / 8);
  uint32_t last_byte = (uint32_t)((endpos - 1) / 8);

  if (first_byte >= dest_size) return;
  if (last_byte >= dest_size) last_byte = (uint32_t)(dest_size - 1);

  if (first_byte == last_byte) {
    for (int i = startpos % 8; i <= (endpos - 1) % 8; ++i) {
      dest[first_byte] = (uint8_t)(dest[first_byte] - (1 << (7 - i)));
    }
    return;
  }
  for (int i = startpos % 8; i < 8; ++i) {
    dest[first_byte] = (uint8_t)(dest[first_byte] - (1 << (7 - i)));
  }
  for (int i = 0; i <= (endpos - 1) % 8; ++i) {
    dest[last_byte] = (uint8_t)(dest[last_byte] - (1 << (7 - i)));
  }
  if (last_byte > first_byte + 1) {
    npdf_memset_bytes(dest + first_byte + 1, 0, last_byte - first_byte - 1);
  }
}

static int ccitt_get_run(const uint8_t *__counted_by(ins_size) ins_array,
                         const uint8_t *__counted_by(src_size) src,
                         size_t src_size, size_t ins_size, uint32_t *bitpos) {
  (void)ins_size; /* bounds the __counted_by view only */
  uint32_t bitsize = (uint32_t)(src_size * 8);
  uint32_t code = 0;
  int ins_off = 0;
  for (;;) {
    uint8_t ins = ins_array[ins_off++];
    if (ins == 0xff) return -1;
    if (*bitpos >= bitsize) return -1;

    code <<= 1;
    if (src[*bitpos / 8] & (1 << (7 - *bitpos % 8))) ++code;
    ++(*bitpos);

    int next_off = ins_off + ins * 3;
    for (; ins_off < next_off; ins_off += 3) {
      if (ins_array[ins_off] == code) {
        return ins_array[ins_off + 1] + ins_array[ins_off + 2] * 256;
      }
    }
  }
}

static void ccitt_g4_get_row(const uint8_t *__counted_by(src_size) src, size_t src_size,
                             uint32_t *bitpos, uint8_t *__counted_by(dest_size) dest, size_t dest_size,
                             const uint8_t *__counted_by(ref_size) ref, size_t ref_size, int columns) {
  int a0 = -1;
  int a0color = 1;
  uint32_t bitsize = (uint32_t)(src_size * 8);

  for (;;) {
    if (*bitpos >= bitsize) return;

    int a1 = 0, a2 = 0, b1 = 0, b2 = 0;
    ccitt_g4_find_b1b2(ref, ref_size, columns, a0, a0color, &b1, &b2);

    int v_delta = 0;
    if (!ccitt_next_bit(src, src_size, bitpos)) {
      if (*bitpos >= bitsize) return;

      int bit1 = ccitt_next_bit(src, src_size, bitpos);
      if (*bitpos >= bitsize) return;

      int bit2 = ccitt_next_bit(src, src_size, bitpos);
      if (bit1) {
        v_delta = bit2 ? 1 : -1;
      } else if (bit2) {
        int run_len1 = 0;
        for (;;) {
          int run = ccitt_get_run(a0color ? kFaxWhiteRunIns : kFaxBlackRunIns,
                                  src, src_size,
                                  a0color ? sizeof(kFaxWhiteRunIns) : sizeof(kFaxBlackRunIns),
                                  bitpos);
          if (run < 0) break;
          run_len1 += run;
          if (run < 64) break;
        }
        if (a0 < 0) ++run_len1;
        if (run_len1 < 0) return;

        a1 = a0 + run_len1;
        if (!a0color) {
          ccitt_fill_bits(dest, dest_size, columns, a0, a1);
        }

        int run_len2 = 0;
        for (;;) {
          int run = ccitt_get_run(a0color ? kFaxBlackRunIns : kFaxWhiteRunIns,
                                  src, src_size,
                                  a0color ? sizeof(kFaxBlackRunIns) : sizeof(kFaxWhiteRunIns),
                                  bitpos);
          if (run < 0) break;
          run_len2 += run;
          if (run < 64) break;
        }
        if (run_len2 < 0) return;

        a2 = a1 + run_len2;
        if (a0color) {
          ccitt_fill_bits(dest, dest_size, columns, a1, a2);
        }

        a0 = a2;
        if (a0 < columns) continue;
        return;
      } else {
        if (*bitpos >= bitsize) return;

        if (ccitt_next_bit(src, src_size, bitpos)) {
          /* Pass mode */
          if (!a0color) {
            ccitt_fill_bits(dest, dest_size, columns, a0, b2);
          }
          if (b2 >= columns) return;
          a0 = b2;
          continue;
        }

        if (*bitpos >= bitsize) return;

        int nb1 = ccitt_next_bit(src, src_size, bitpos);
        if (*bitpos >= bitsize) return;

        int nb2 = ccitt_next_bit(src, src_size, bitpos);
        if (nb1) {
          v_delta = nb2 ? 2 : -2;
        } else if (nb2) {
          if (*bitpos >= bitsize) return;
          v_delta = ccitt_next_bit(src, src_size, bitpos) ? 3 : -3;
        } else {
          if (*bitpos >= bitsize) return;
          if (ccitt_next_bit(src, src_size, bitpos)) {
            *bitpos += 3;
            continue;
          }
          *bitpos += 5;
          return;
        }
      }
    }

    a1 = b1 + v_delta;
    if (!a0color) {
      ccitt_fill_bits(dest, dest_size, columns, a0, a1);
    }

    if (a1 >= columns) return;
    if (a0 >= a1) return;

    a0 = a1;
    a0color = !a0color;
  }
}

static void ccitt_skip_eol(const uint8_t *__counted_by(src_size) src, size_t src_size,
                           uint32_t *bitpos) {
  uint32_t bitsize = (uint32_t)(src_size * 8);
  uint32_t startbit = *bitpos;
  while (*bitpos < bitsize) {
    if (!ccitt_next_bit(src, src_size, bitpos)) continue;
    if (*bitpos - startbit <= 11) {
      *bitpos = startbit;
    }
    return;
  }
}

static void ccitt_get_1d_line(const uint8_t *__counted_by(src_size) src, size_t src_size,
                              uint32_t *bitpos, uint8_t *__counted_by(dest_size) dest,
                              size_t dest_size, int columns) {
  uint32_t bitsize = (uint32_t)(src_size * 8);
  int color = 1;
  int startpos = 0;

  for (;;) {
    if (*bitpos >= bitsize) return;

    int run_len = 0;
    for (;;) {
      int run = ccitt_get_run(color ? kFaxWhiteRunIns : kFaxBlackRunIns, src,
                              src_size,
                              color ? sizeof(kFaxWhiteRunIns) : sizeof(kFaxBlackRunIns),
                              bitpos);
      if (run < 0) {
        while (*bitpos < bitsize) {
          if (ccitt_next_bit(src, src_size, bitpos)) return;
        }
        return;
      }
      run_len += run;
      if (run < 64) break;
    }
    if (!color) {
      ccitt_fill_bits(dest, dest_size, columns, startpos, startpos + run_len);
    }

    startpos += run_len;
    if (startpos >= columns) break;
    color = !color;
  }
}

static void ccitt_invert(uint8_t *__counted_by(size) buf, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    buf[i] = (uint8_t)~buf[i];
  }
}

static uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_ccitt_decode_impl(const npdf_codec_allocator *_Nullable allocator,
                       const uint8_t *__counted_by(src_size) src_data, size_t src_size,
                       int width, int height, int k, int end_of_line,
                       int encoded_byte_align, int black_is_1, size_t *out_size) {
  *out_size = 0;

  if (width <= 0 || width > CCITT_MAX_IMAGE_DIMENSION || height <= 0 ||
      height > CCITT_MAX_IMAGE_DIMENSION || !src_data) {
    return NULL;
  }

  int pitch = (width + 7) / 8;
  size_t out_len = (size_t)pitch * (size_t)height;
  uint8_t *_Owned _Nullable output = ccitt_alloc_bytes(allocator, out_len);
  if (!output) {
    return NULL;
  }

  uint8_t *_Owned _Nullable ref_buf = ccitt_alloc_bytes(allocator, (size_t)pitch);
  uint8_t *_Owned _Nullable scanline = ccitt_alloc_bytes(allocator, (size_t)pitch);
  if (!ref_buf || !scanline) {
    ccitt_free(allocator, _Take(ref_buf));
    ccitt_free(allocator, _Take(scanline));
    ccitt_free(allocator, _Take(output));
    return NULL;
  }
  npdf_memset_bytes(ref_buf, 0xff, (size_t)pitch);

  uint32_t bitpos = 0;
  int byte_align = encoded_byte_align;

  for (int row = 0; row < height; ++row) {
    uint32_t bitsize = (uint32_t)(src_size * 8);

    ccitt_skip_eol(src_data, src_size, &bitpos);
    if (bitpos >= bitsize) break;

    npdf_memset_bytes(scanline, 0xff, (size_t)pitch);

    if (k < 0) {
      ccitt_g4_get_row(src_data, src_size, &bitpos, scanline, (size_t)pitch,
                       ref_buf, (size_t)pitch, width);
      npdf_memcpy_bytes(ref_buf, scanline, (size_t)pitch);
    } else if (k == 0) {
      ccitt_get_1d_line(src_data, src_size, &bitpos, scanline, (size_t)pitch,
                        width);
    } else {
      if (ccitt_next_bit(src_data, src_size, &bitpos)) {
        ccitt_get_1d_line(src_data, src_size, &bitpos, scanline, (size_t)pitch,
                          width);
      } else {
        ccitt_g4_get_row(src_data, src_size, &bitpos, scanline, (size_t)pitch,
                         ref_buf, (size_t)pitch, width);
      }
      npdf_memcpy_bytes(ref_buf, scanline, (size_t)pitch);
    }

    if (end_of_line) {
      ccitt_skip_eol(src_data, src_size, &bitpos);
    }

    if (byte_align && bitpos < bitsize) {
      uint32_t bitpos0 = bitpos;
      uint32_t bitpos1 = (bitpos + 7) & ~7u;
      int should_align = 1;
      while (should_align && bitpos0 < bitpos1) {
        int bit = (src_data[bitpos0 / 8] & (1 << (7 - bitpos0 % 8))) ? 1 : 0;
        if (bit != 0) {
          should_align = 0;
        } else {
          ++bitpos0;
        }
      }
      if (should_align) {
        bitpos = bitpos1;
      }
    }

    if (black_is_1) {
      ccitt_invert(scanline, (size_t)pitch);
    }

    npdf_memcpy_bytes(output + (size_t)row * pitch, scanline, (size_t)pitch);
  }

  ccitt_free(allocator, _Take(ref_buf));
  ccitt_free(allocator, _Take(scanline));
  *out_size = out_len;
  return output;
}

uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_ccitt_decode_alloc(const npdf_codec_allocator *_Nullable allocator,
                        const uint8_t *__counted_by(src_size) src_data, size_t src_size,
                        int width, int height, int k, int end_of_line,
                        int encoded_byte_align, int black_is_1, size_t *out_size) {
  return npdf_ccitt_decode_impl(allocator, src_data, src_size, width, height, k, end_of_line,
                                encoded_byte_align, black_is_1, out_size);
}

uint8_t *_Owned _Nullable __counted_by_or_null(*out_size)
npdf_ccitt_decode(const uint8_t *__counted_by(src_size) src_data, size_t src_size,
                  int width, int height, int k, int end_of_line,
                  int encoded_byte_align, int black_is_1, size_t *out_size) {
  return npdf_ccitt_decode_impl(NULL, src_data, src_size, width, height, k, end_of_line,
                                encoded_byte_align, black_is_1, out_size);
}
