/* SPDX-License-Identifier: Apache-2.0
 * npdf-icc — a small sRGB profile, generated rather than bundled
 */
#include "npdf-icc.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#define ICC_CURVE 1024
#define ICC_TAGS 9

static void icc_u32(npdf_buffer *b, uint32_t v) {
  uint8_t bytes[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
  npdf_buffer_append(b, bytes, 4);
}

static void icc_zeros(npdf_buffer *b, size_t n) {
  for (size_t i = 0; i < n; ++i) npdf_buffer_append(b, "", 1);
}

/* Text in 4-byte units, as signatures and tag data are. */
static void icc_text(npdf_buffer *b, const char *__null_terminated s) {
  npdf_buffer_puts(b, s);
  icc_zeros(b, (4 - strlen(s) % 4) % 4);
}

/* Sizes: "sRGB" descriptions take 12 + 5 + 8 + 70 = 95 bytes, padded to 96. */
static void icc_tag(npdf_buffer *b, const char *__null_terminated name, uint32_t offset,
                    uint32_t size) {
  icc_text(b, name);
  icc_u32(b, offset);
  icc_u32(b, size);
}

static void icc_xyz(npdf_buffer *b, uint32_t x, uint32_t y, uint32_t z) {
  icc_text(b, "XYZ ");
  icc_u32(b, 0);
  icc_u32(b, x);
  icc_u32(b, y);
  icc_u32(b, z);
}

int npdf_icc_srgb(npdf_buffer *out) {
  size_t start = out->size;
  const uint32_t desc = 128 + 4 + 12 * ICC_TAGS, cprt = desc + 96, xyz = cprt + 24;
  const uint32_t curve = xyz + 4 * 20, curve_size = 12 + 2 * ICC_CURVE;
  const uint32_t total = curve + curve_size;

  icc_u32(out, total);
  icc_u32(out, 0);
  icc_u32(out, 0x02100000);
  icc_text(out, "mntrRGB XYZ ");
  icc_u32(out, 2026u << 16 | 1); /* 2026-01-01 */
  icc_u32(out, 1u << 16);
  icc_u32(out, 0);
  icc_text(out, "acsp");
  icc_zeros(out, 28);
  icc_u32(out, 0xF6D6); /* D50 */
  icc_u32(out, 0x10000);
  icc_u32(out, 0xD32D);
  icc_zeros(out, 48);

  icc_u32(out, ICC_TAGS);
  icc_tag(out, "desc", desc, 95);
  icc_tag(out, "cprt", cprt, 22);
  icc_tag(out, "wtpt", xyz, 20);
  icc_tag(out, "rXYZ", xyz + 20, 20);
  icc_tag(out, "gXYZ", xyz + 40, 20);
  icc_tag(out, "bXYZ", xyz + 60, 20);
  icc_tag(out, "rTRC", curve, curve_size);
  icc_tag(out, "gTRC", curve, curve_size);
  icc_tag(out, "bTRC", curve, curve_size);

  icc_text(out, "desc");
  icc_u32(out, 0);
  icc_u32(out, 5);
  npdf_buffer_puts(out, "sRGB");
  icc_zeros(out, 1 + 8 + 70 + 1);

  icc_text(out, "text");
  icc_u32(out, 0);
  npdf_buffer_puts(out, "Public domain"); /* 13 and the end */
  icc_zeros(out, 1 + 2);

  icc_xyz(out, 0xF6D6, 0x10000, 0xD32D);
  icc_xyz(out, 0x6FA2, 0x38F5, 0x0390);
  icc_xyz(out, 0x6299, 0xB785, 0x18DA);
  icc_xyz(out, 0x24A0, 0x0F84, 0xB6CF);

  icc_text(out, "curv");
  icc_u32(out, 0);
  icc_u32(out, ICC_CURVE);
  for (int i = 0; i < ICC_CURVE; ++i) {
    double v = (double)i / (ICC_CURVE - 1);
    v = v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
    uint32_t q = (uint32_t)(v * 65535 + 0.5);
    uint8_t bytes[2] = {(uint8_t)(q >> 8), (uint8_t)q};
    npdf_buffer_append(out, bytes, 2);
  }
  return out->size == start + total;
}
