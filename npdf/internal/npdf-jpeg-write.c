/* SPDX-License-Identifier: Apache-2.0
 * npdf-jpeg-write.c — baseline JPEG encoder (ITU-T T.81)
 *
 * Quantizes the whole image first, so the Huffman tables can be made for it.
 */
#include "npdf-jpeg-write.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-text-util.h"

static const uint8_t kZigzag[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

/* T.81 tables K.1 and K.2 */
static const uint8_t kQuant[2][64] = {
    {16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
     14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
     18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
     49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99},
    {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
     24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
     99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
     99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99}};

typedef struct {
  long count[257]; /* how often each symbol occurs */
  uint8_t bits[17]; /* number of codes of each length */
  uint8_t symbols[256];
  int symbol_count;
  uint16_t code[256];
  uint8_t length[256];
} huffman;

/* T.81 K.2: code lengths up to 16, no code of only ones. */
static void huffman_build(huffman *h) {
  int size[257] = {0}, next[257], lengths[64] = {0};
  for (int i = 0; i < 257; ++i) next[i] = -1;
  h->count[256] = 1;
  for (;;) {
    int a = -1, b = -1;
    for (int i = 0; i < 257; ++i)
      if (h->count[i] && (a < 0 || h->count[i] <= h->count[a])) a = i;
    for (int i = 0; i < 257; ++i)
      if (h->count[i] && i != a && (b < 0 || h->count[i] <= h->count[b])) b = i;
    if (b < 0) break;
    h->count[a] += h->count[b];
    h->count[b] = 0;
    int i = a;
    ++size[i];
    while (next[i] >= 0) {
      i = next[i];
      ++size[i];
    }
    next[i] = b;
    i = b;
    ++size[i];
    while (next[i] >= 0) {
      i = next[i];
      ++size[i];
    }
  }
  for (int i = 0; i < 257; ++i)
    if (size[i]) ++lengths[size[i] < 63 ? size[i] : 63];
  for (int i = 63; i > 16; --i) {
    while (lengths[i] > 0) {
      int j = i - 2;
      while (j > 0 && lengths[j] == 0) --j;
      lengths[i] -= 2;
      ++lengths[i - 1];
      lengths[j + 1] += 2;
      --lengths[j];
    }
  }
  int last = 16;
  while (last > 0 && lengths[last] == 0) --last;
  if (last > 0) --lengths[last]; /* the reserved code */
  for (int i = 1; i <= 16; ++i) h->bits[i] = (uint8_t)lengths[i];
  h->symbol_count = 0;
  for (int len = 1; len < 257; ++len)
    for (int s = 0; s < 256; ++s)
      if (size[s] == len) h->symbols[h->symbol_count++] = (uint8_t)s;
  unsigned code = 0;
  int k = 0;
  for (int len = 1; len <= 16; ++len, code <<= 1)
    for (int i = 0; i < h->bits[len] && k < h->symbol_count; ++i, ++k) {
      h->code[h->symbols[k]] = (uint16_t)code++;
      h->length[h->symbols[k]] = (uint8_t)len;
    }
}

typedef struct {
  npdf_buffer out;
  uint32_t bits;
  int count;
} writer;

static void put(npdf_buffer *b, int v) {
  uint8_t c[1] = {(uint8_t)v};
  npdf_buffer_append(b, c, 1);
}

static void put2(npdf_buffer *b, int v) {
  put(b, v >> 8);
  put(b, v & 255);
}

static void put_bits(writer *w, unsigned v, int n) {
  w->bits = w->bits << n | (v & ((1u << n) - 1));
  w->count += n;
  while (w->count >= 8) {
    int c = (int)(w->bits >> (w->count - 8) & 255);
    put(&w->out, c);
    if (c == 255) put(&w->out, 0);
    w->count -= 8;
  }
}

/* The bits after a symbol tell the value among those of the same size. */
static int size_of(int v) {
  int n = 0;
  for (int a = abs(v); a; a >>= 1) ++n;
  return n;
}

/* One block. Counts its symbols, or writes them if `w` is given. */
static void code_block(const int16_t block[64], int previous, huffman *dc, huffman *ac,
                       writer *_Nullable w) {
  int diff = block[0] - previous, n = size_of(diff);
  if (w) {
    put_bits(w, dc->code[n], dc->length[n]);
    if (n) put_bits(w, (unsigned)(diff < 0 ? diff - 1 : diff), n);
  } else {
    ++dc->count[n];
  }
  int run = 0;
  for (int i = 1; i <= 64; ++i) {
    int v = i < 64 ? block[i] : 0;
    if (i == 64 && run == 0) break;
    if (i < 64 && v == 0) {
      ++run;
      continue;
    }
    if (i == 64) { /* only zeros left */
      if (w)
        put_bits(w, ac->code[0], ac->length[0]);
      else
        ++ac->count[0];
      break;
    }
    for (; run > 15; run -= 16) {
      if (w)
        put_bits(w, ac->code[0xF0], ac->length[0xF0]);
      else
        ++ac->count[0xF0];
    }
    n = size_of(v);
    int symbol = run << 4 | n;
    if (w) {
      put_bits(w, ac->code[symbol], ac->length[symbol]);
      put_bits(w, (unsigned)(v < 0 ? v - 1 : v), n);
    } else {
      ++ac->count[symbol];
    }
    run = 0;
  }
}

static void transform(const float in[64], const float basis[64], const uint8_t quant[64],
                      int16_t out[64]) {
  float half[64];
  for (int y = 0; y < 8; ++y)
    for (int u = 0; u < 8; ++u) {
      float sum = 0;
      for (int x = 0; x < 8; ++x) sum += in[y * 8 + x] * basis[u * 8 + x];
      half[y * 8 + u] = sum;
    }
  for (int i = 0; i < 64; ++i) {
    int u = kZigzag[i] & 7, v = kZigzag[i] >> 3;
    float sum = 0;
    for (int y = 0; y < 8; ++y) sum += half[y * 8 + u] * basis[v * 8 + y];
    long q = lroundf(sum / (float)quant[kZigzag[i]]);
    long limit = i ? 1023 : 1024;
    out[i] = (int16_t)(q > limit ? limit : q < -limit ? -limit : q);
  }
}

/* Component `c` of the 8x8 block at (x0, y0), each value the average of
 * step x step pixels. Pixels outside repeat the edge. */
static void load_block(const uint8_t *__counted_by(size) pixels, size_t size, int width, int height,
                       int channels, int c, int x0, int y0, int step, float out[64]) {
  (void)size;
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x) {
      float sum = 0;
      for (int j = 0; j < step; ++j)
        for (int i = 0; i < step; ++i) {
          int px = x0 + x * step + i, py = y0 + y * step + j;
          if (px >= width) px = width - 1;
          if (py >= height) py = height - 1;
          size_t at = ((size_t)py * (size_t)width + (size_t)px) * (size_t)channels;
          if (channels == 1) {
            sum += pixels[at];
            continue;
          }
          float r = pixels[at], g = pixels[at + 1], b = pixels[at + 2];
          sum += c == 0   ? 0.299f * r + 0.587f * g + 0.114f * b
                 : c == 1 ? 128 - 0.168736f * r - 0.331264f * g + 0.5f * b
                          : 128 + 0.5f * r - 0.418688f * g - 0.081312f * b;
        }
      out[y * 8 + x] = sum / (float)(step * step) - 128;
    }
}

static void put_table(npdf_buffer *b, int id, const huffman *h) {
  put2(b, 0xFFC4);
  put2(b, 19 + h->symbol_count);
  put(b, id);
  for (int i = 1; i <= 16; ++i) put(b, h->bits[i]);
  for (int i = 0; i < h->symbol_count; ++i) put(b, h->symbols[i]);
}

int npdf_jpeg_encode(const uint8_t *__counted_by(size) pixels, size_t size, int width,
                              int height, int channels, int quality, int half_color,
                              npdf_flate_out *out) {
  if (width < 1 || height < 1 || width > 65500 || height > 65500 ||
      (channels != 1 && channels != 3) ||
      size != (size_t)width * (size_t)height * (size_t)channels)
    return 0;
  if (quality < 1) quality = 1;
  if (quality > 100) quality = 100;
  int scale = quality < 50 ? 5000 / quality : 200 - 2 * quality;
  uint8_t quant[2][64];
  for (int t = 0; t < 2; ++t)
    for (int i = 0; i < 64; ++i) {
      int q = (kQuant[t][i] * scale + 50) / 100;
      quant[t][i] = (uint8_t)(q < 1 ? 1 : q > 255 ? 255 : q);
    }
  float basis[64];
  for (int u = 0; u < 8; ++u)
    for (int x = 0; x < 8; ++x)
      basis[u * 8 + x] = (float)((u ? 0.5 : 0.35355339059327376) *
                                 cos((2 * x + 1) * u * 3.14159265358979323846 / 16));

  /* A unit holds 1 or 4 blocks of brightness, then one of each color. */
  int step = channels == 3 && half_color ? 2 : 1;
  int gray_blocks = step * step;
  int per_unit = gray_blocks + (channels == 3 ? 2 : 0);
  int unit = 8 * step;
  size_t across = (size_t)((width + unit - 1) / unit), down = (size_t)((height + unit - 1) / unit);
  size_t blocks = across * down * (size_t)per_unit;
  int16_t *_Owned _Nullable coef = malloc(blocks * 64 * sizeof(int16_t));
  huffman *_Owned _Nullable t = calloc(4, sizeof(huffman));
  if (!coef || !t) {
    free(coef);
    free(t);
    return 0;
  }
  writer w = {0};
  for (int pass = 0; pass < 2; ++pass) {
    if (pass) {
      for (int i = 0; i < (channels == 3 ? 4 : 2); ++i) huffman_build(&t[i]);
      npdf_buffer *b = &w.out;
      put2(b, 0xFFD8);
      put2(b, 0xFFE0); /* JFIF 1.1, no density */
      put2(b, 16);
      npdf_buffer_append(b, "JFIF\0\1\1\0\0\1\0\1\0\0", 14);
      for (int i = 0; i < (channels == 3 ? 2 : 1); ++i) {
        put2(b, 0xFFDB);
        put2(b, 67);
        put(b, i);
        for (int k = 0; k < 64; ++k) put(b, quant[i][kZigzag[k]]);
      }
      put2(b, 0xFFC0);
      put2(b, 8 + 3 * channels);
      put(b, 8);
      put2(b, height);
      put2(b, width);
      put(b, channels);
      for (int c = 0; c < channels; ++c) {
        put(b, c + 1);
        put(b, c ? 0x11 : step << 4 | step);
        put(b, c ? 1 : 0);
      }
      for (int i = 0; i < (channels == 3 ? 4 : 2); ++i)
        put_table(b, (i & 1) << 4 | i >> 1, &t[i]);
      put2(b, 0xFFDA);
      put2(b, 6 + 2 * channels);
      put(b, channels);
      for (int c = 0; c < channels; ++c) {
        put(b, c + 1);
        put(b, c ? 0x11 : 0);
      }
      put(b, 0);
      put(b, 63);
      put(b, 0);
    }
    int previous[3] = {0};
    for (size_t i = 0; i < blocks; ++i) {
      int in_unit = (int)(i % (size_t)per_unit);
      int c = in_unit < gray_blocks ? 0 : in_unit - gray_blocks + 1;
      int16_t *__bidi_indexable block = coef + i * 64;
      if (!pass) {
        size_t u = i / (size_t)per_unit;
        int x = (int)(u % across) * unit, y = (int)(u / across) * unit;
        if (c == 0) {
          x += in_unit % step * 8;
          y += in_unit / step * 8;
        }
        float values[64];
        load_block(pixels, size, width, height, channels, c, x, y, c ? step : 1, values);
        transform(values, basis, quant[c ? 1 : 0], block);
      }
      huffman *dc = &t[c ? 2 : 0], *ac = &t[c ? 3 : 1];
      if (pass) code_block(block, previous[c], dc, ac, &w);
      else code_block(block, previous[c], dc, ac, NULL);
      previous[c] = block[0];
    }
  }
  if (w.count) put_bits(&w, 0x7F, 8 - w.count);
  put2(&w.out, 0xFFD9);
  free(coef);
  free(t);
  if (w.out.failed) {
    npdf_buffer_destroy(&w.out);
    return 0;
  }
  free(_Take(out->data));
  size_t n = w.out.size;
  uint8_t *_Owned _Nullable bytes = malloc(n ? n : 1);
  if (!bytes) {
    npdf_buffer_destroy(&w.out);
    return 0;
  }
  if (n && w.out.data) {
    for (size_t i = 0; i < n; i++) bytes[i] = (uint8_t)w.out.data[i];
  }
  npdf_buffer_destroy(&w.out);
  out->size = n;
  out->data = bytes;
  return 1;
}
