/* SPDX-License-Identifier: Apache-2.0
 * Hardening checks: deep value trees, iterative copy/destroy, parser limits.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

#include "npdf-parser.h"
#include "npdf-jpeg.h"
#include "npdf-ccitt.h"
#include "npdf-color.h"
#include "npdf-function.h"
#include "npdf-jbig2.h"
#include "npdf-jpx.h"

static _Atomic int failures = 0;
#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      failures++;                                                       \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
    }                                                                   \
  } while (0)

static void deep_values(void) {
  const int depth = 10000;
  npdf_value inner;
  npdf_value_init(&inner);
  npdf_value_set_null(&inner);
  int built = 1;
  for (int i = 0; i < depth; ++i) {
    npdf_value outer;
    npdf_value_init(&outer);
    npdf_value_set_array(&outer);
    if (!npdf_value_array_push(&outer, &inner)) {
      npdf_value_destroy(&outer);
      built = 0;
      break;
    }
    npdf_value_move(&inner, &outer);
  }
  CHECK(built);
  if (!built) {
    npdf_value_destroy(&inner);
    return;
  }
  npdf_value copy;
  npdf_value_init(&copy);
  CHECK(npdf_value_copy(&copy, &inner));
  /* Verify the copy is a chain of the same size without recursion. */
  size_t count = 0;
  npdf_value *cur = &copy;
  while (cur && cur->kind == NPDF_VALUE_ARRAY && cur->array.count == 1) {
    cur = npdf_value_array_get(cur, 0);
    count++;
  }
  CHECK(count == (size_t)depth);
  npdf_value_destroy(&copy);
  npdf_value_destroy(&inner);
}

static void wide_values(void) {
  const size_t count = 100000;
  npdf_value v;
  npdf_value_init(&v);
  npdf_value_set_array(&v);
  int built = 1;
  for (size_t i = 0; i < count; ++i) {
    npdf_value item;
    npdf_value_init(&item);
    npdf_value_set_integer(&item, (int64_t)i);
    int pushed = npdf_value_array_push(&v, &item);
    npdf_value_destroy(&item);
    if (!pushed) {
      built = 0;
      break;
    }
  }
  CHECK(built);
  if (built) {
    npdf_value copy;
    npdf_value_init(&copy);
    CHECK(npdf_value_copy(&copy, &v));
    CHECK(npdf_value_array_length(&copy) == count);
    const npdf_value *last = npdf_value_array_get_const(&copy, count - 1);
    CHECK(last && npdf_value_as_integer(last) == (int64_t)(count - 1));
    npdf_value_destroy(&copy);
  }
  npdf_value_destroy(&v);
}

static int parse_text(const char *__null_terminated _Noescape s) {
  npdf_parser p;
  size_t len = strlen(s);
  const uint8_t *__bidi_indexable bytes = NULL;
  __unsafe { bytes = NPDF_VIEW(const uint8_t *, s, len); }
  npdf_parser_init(&p, bytes, len);
  npdf_value v;
  npdf_value_init(&v);
  int ok = npdf_parse_object(&p, &v);
  npdf_value_destroy(&v);
  return ok;
}

static void parser_limits(void) {
  char buf[512];
  const int maxd = NPDF_MAX_PARSE_DEPTH;
  for (int n = 0; n < 2; ++n) {
    int depth = n == 0 ? maxd : maxd + 1;
    if (depth * 2 + 2 >= (int)sizeof(buf)) continue;
    int at = 0;
    for (int i = 0; i < depth; ++i) buf[at++] = '[';
    buf[at++] = '0';
    for (int i = 0; i < depth; ++i) buf[at++] = ']';
    buf[at] = '\0';
    int ok = parse_text(buf);
    if (n == 0) CHECK(ok);
    else CHECK(!ok);
  }
  /* Truncated and odd nesting must fail cleanly. */
  CHECK(!parse_text("[[[["));
  CHECK(!parse_text("<< /A [1 2 >>"));
  CHECK(parse_text("<< /A [1 2 3] /B << /C (x) >> >>"));
}


static _Atomic int g_alloc_calls = 0;
static _Atomic int g_realloc_calls = 0;
static _Atomic int g_free_calls = 0;
static _Atomic int g_live = 0;
static _Atomic int g_fail_after = -1;

static int alloc_should_fail(void) {
  if (g_fail_after < 0) return 0;
  if (g_fail_after == 0) return 1;
  g_fail_after--;
  return 0;
}

static void *_Owned _Nullable counting_alloc_fn(void *_Unchecked _Nullable ud,
                                                size_t size) {
  (void)ud;
  if (alloc_should_fail()) return NULL;
  g_alloc_calls++;
  g_live++;
  return malloc(size);
}

/* C realloc semantics: on failure the old pointer stays valid and is freed by
 * npdf_codec_realloc through the allocator's free callback. */
__unsafe static void *_Owned _Nullable counting_realloc_fn(
    void *_Unchecked _Nullable ud, void *_Owned _Nullable p, size_t size) {
  (void)ud;
  g_realloc_calls++;
  if (alloc_should_fail()) return NULL;
  if (!p) {
    g_alloc_calls++;
    g_live++;
  }
  return realloc(p, size);
}

static void counting_free_fn(void *_Unchecked _Nullable ud,
                             void *_Owned _Nullable p) {
  (void)ud;
  g_free_calls++;
  if (p) {
    g_live--;
    free(_Take(p));
  }
}

/* One 1x1 grayscale JPEG. */
static const uint8_t kJpeg1x1[] = {
    0xff,0xd8,0xff,0xe0,0x00,0x10,0x4a,0x46,0x49,0x46,0x00,0x01,0x01,0x00,0x00,0x01,
    0x00,0x01,0x00,0x00,0xff,0xdb,0x00,0x43,0x00,0x1b,0x12,0x14,0x17,0x14,0x11,0x1b,
    0x17,0x16,0x17,0x1e,0x1c,0x1b,0x20,0x28,0x42,0x2b,0x28,0x25,0x25,0x28,0x51,0x3a,
    0x3d,0x30,0x42,0x60,0x55,0x65,0x64,0x5f,0x55,0x5d,0x5b,0x6a,0x78,0x99,0x81,0x6a,
    0x71,0x90,0x73,0x5b,0x5d,0x85,0xb5,0x86,0x90,0x9e,0xa3,0xab,0xad,0xab,0x67,0x80,
    0xbc,0xc9,0xba,0xa6,0xc7,0x99,0xa8,0xab,0xa4,0xff,0xc2,0x00,0x0b,0x08,0x00,0x01,
    0x00,0x01,0x01,0x01,0x11,0x00,0xff,0xc4,0x00,0x14,0x00,0x01,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x05,0xff,0xda,0x00,0x08,
    0x01,0x01,0x00,0x00,0x00,0x01,0x33,0xff,0xc4,0x00,0x14,0x10,0x01,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xda,0x00,
    0x08,0x01,0x01,0x00,0x01,0x05,0x02,0x7f,0xff,0xc4,0x00,0x14,0x10,0x01,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xda,
    0x00,0x08,0x01,0x01,0x00,0x06,0x3f,0x02,0x7f,0xff,0xc4,0x00,0x14,0x10,0x01,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,
    0xda,0x00,0x08,0x01,0x01,0x00,0x01,0x3f,0x21,0x7f,0xff,0xda,0x00,0x08,0x01,0x01,
    0x00,0x00,0x00,0x10,0x7f,0xff,0xc4,0x00,0x14,0x10,0x01,0x00,0x00,0x00,0x00,0x00,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xda,0x00,0x08,0x01,
    0x01,0x00,0x01,0x3f,0x10,0x7f,0xff,0xd9,
};

/* One 16x4 JBIG2 MMR page (page info + generic region + end of page). */
static const uint8_t kJbig2Page[] = {
    0x00,0x00,0x00,0x00,0x30,0x00,0x01,0x00,0x00,0x00,0x13,0x00,0x00,0x00,0x10,0x00,
    0x00,0x00,0x04,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
    0x00,0x01,0x26,0x00,0x01,0x00,0x00,0x00,0x15,0x00,0x00,0x00,0x10,0x00,0x00,0x00,
    0x04,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x36,0x2f,0xfe,0x00,0x00,
    0x00,0x02,0x31,0x00,0x01,0x00,0x00,0x00,0x00,
};

/* One 40x24 single-component raw JPEG 2000 codestream. */
static const uint8_t kJpxCodestream[] = {
    0xff,0x4f,0xff,0x51,0x00,0x29,0x00,0x00,0x00,0x00,0x00,0x28,0x00,0x00,0x00,0x18,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x28,0x00,0x00,0x00,0x18,
    0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x07,0x01,0x01,0xff,0x52,0x00,
    0x0c,0x00,0x00,0x00,0x01,0x00,0x02,0x04,0x04,0x00,0x01,0xff,0x5c,0x00,0x0a,0x40,
    0x40,0x48,0x48,0x50,0x48,0x48,0x50,0xff,0x64,0x00,0x25,0x00,0x01,0x43,0x72,0x65,
    0x61,0x74,0x65,0x64,0x20,0x62,0x79,0x20,0x4f,0x70,0x65,0x6e,0x4a,0x50,0x45,0x47,
    0x20,0x76,0x65,0x72,0x73,0x69,0x6f,0x6e,0x20,0x32,0x2e,0x35,0x2e,0x34,0xff,0x90,
    0x00,0x0a,0x00,0x00,0x00,0x00,0x00,0x88,0x00,0x01,0xff,0x93,0xdf,0x81,0x98,0x12,
    0x2b,0x66,0x73,0xc1,0xeb,0x29,0x75,0x12,0xf3,0x2c,0xdb,0xcf,0x56,0x38,0x87,0x66,
    0xd0,0x2a,0x66,0x7e,0x05,0x18,0x19,0xc7,0x62,0xe7,0x0e,0xbb,0x92,0x65,0x23,0x4c,
    0xbc,0xcf,0xd2,0x01,0xec,0xb8,0xe0,0x9d,0xd3,0x53,0x7c,0xac,0xe0,0xb5,0x60,0x0e,
    0xb1,0x9f,0xc3,0xea,0x08,0x83,0xe7,0x0d,0x3f,0x30,0x50,0x89,0xaa,0x78,0x22,0xc6,
    0x05,0xea,0xef,0x89,0xa0,0x6a,0x2c,0xc5,0xcf,0x89,0xac,0x2b,0x72,0xb7,0xc7,0xda,
    0x1d,0x0f,0xa8,0x32,0x7e,0x60,0xa0,0xa8,0x54,0xf3,0xee,0x15,0x59,0xe5,0xb5,0xea,
    0xd0,0xca,0x01,0x02,0xc5,0xa9,0x92,0x83,0x87,0x94,0x36,0xc2,0x8d,0x99,0x0f,0x58,
    0x3f,0xa9,0x84,0xf1,0xd1,0x5d,0xff,0xd9,
};

static void reset_alloc_counts(int fail_after) {
  g_alloc_calls = 0;
  g_realloc_calls = 0;
  g_free_calls = 0;
  g_live = 0;
  g_fail_after = fail_after;
}

static void codec_allocator_paths(void) {
  reset_alloc_counts(-1);
  npdf_codec_allocator a = {NULL, counting_alloc_fn, counting_realloc_fn,
                            counting_free_fn};
  size_t out_size = 0;
  int w = 0, h = 0, n = 0;
  uint8_t *_Owned _Nullable px =
      npdf_jpeg_decode_alloc(&a, kJpeg1x1, sizeof(kJpeg1x1), 1, &out_size, &w, &h, &n);
  CHECK(px != NULL && out_size > 0 && w == 1 && h == 1 && n == 1);
  if (px) counting_free_fn(NULL, _Take(px));
  CHECK(g_alloc_calls > 0 && g_alloc_calls == g_free_calls && g_live == 0);

  reset_alloc_counts(-1);
  const uint8_t g4[8] = {0};
  size_t ccitt_size = 0;
  uint8_t *_Owned _Nullable bits =
      npdf_ccitt_decode_alloc(&a, g4, sizeof(g4), 1, 1, -1, 0, 0, 1, &ccitt_size);
  if (bits) counting_free_fn(NULL, _Take(bits));
  CHECK(g_alloc_calls > 0 && g_alloc_calls == g_free_calls && g_live == 0);

  npdf_codec_ctx ctx;
  npdf_codec_ctx_init(&ctx);
  ctx.allocator.alloc = counting_alloc_fn;
  ctx.allocator.realloc = counting_realloc_fn;
  ctx.allocator.free = counting_free_fn;

  reset_alloc_counts(-1);
  npdf_jbig2_image page;
  uint8_t dummy_data = 0;
  npdf_jbig2_image_init_external(&page, 0, 0, 0, &dummy_data);
  const int jb = npdf_jbig2_decode_page(&ctx, kJbig2Page, sizeof(kJbig2Page),
                                        kJbig2Page, 0, &page);
  CHECK(jb > 0);
  CHECK(page.width == 16 && page.height == 4);
  npdf_jbig2_image_destroy(&ctx, &page);
  CHECK(g_alloc_calls > 0 && g_free_calls == g_alloc_calls && g_live == 0);

  reset_alloc_counts(-1);
  jpx_out_bytes jp = {0};
  jpx_out_cstr jerr = {0};
  uint32_t jw = 0, jh = 0, jc = 0;
  const int js = npdf_jpx_decode(&ctx, kJpxCodestream, sizeof(kJpxCodestream), &jp,
                                 &jw, &jh, &jc, &jerr);
  CHECK(js == NPDF_JPX_STATUS_OK);
  CHECK(jw == 40 && jh == 24 && jc == 1 && jp.n == 960);
  if (jp.p) npdf_codec_free(&ctx.allocator, _Take(jp.p));
  CHECK(g_alloc_calls > 0 && g_free_calls == g_alloc_calls && g_live == 0);
}

/* Every allocation failure point in the decoders must release all prior
 * allocations. */
static void codec_oom_paths(void) {
  npdf_codec_allocator a = {NULL, counting_alloc_fn, counting_realloc_fn,
                            counting_free_fn};
  npdf_codec_ctx ctx;
  npdf_codec_ctx_init(&ctx);
  ctx.allocator.alloc = counting_alloc_fn;
  ctx.allocator.realloc = counting_realloc_fn;
  ctx.allocator.free = counting_free_fn;

  int reached = 0;
  for (int fail = 0; fail < 512; ++fail) {
    reset_alloc_counts(fail);
    size_t out_size = 0;
    int w = 0, h = 0, n = 0;
    uint8_t *_Owned _Nullable px = npdf_jpeg_decode_alloc(
        &a, kJpeg1x1, sizeof(kJpeg1x1), 1, &out_size, &w, &h, &n);
    const int got = px != NULL;
    if (px) counting_free_fn(NULL, _Take(px));
    CHECK(g_live == 0 && g_free_calls == g_alloc_calls);
    if (got) {
      reached = 1;
      break;
    }
  }
  CHECK(reached);

  const uint8_t g4_small[3] = {0x36, 0x2f, 0xfe};
  reached = 0;
  for (int fail = 0; fail < 512; ++fail) {
    reset_alloc_counts(fail);
    size_t out_size = 0;
    uint8_t *_Owned _Nullable px = npdf_ccitt_decode_alloc(
        &a, g4_small, sizeof(g4_small), 16, 4, -1, 0, 0, 1, &out_size);
    if (px) counting_free_fn(NULL, _Take(px));
    CHECK(g_live == 0 && g_free_calls == g_alloc_calls);
    if (out_size > 0) {
      reached = 1;
      break;
    }
  }
  CHECK(reached);

  reached = 0;
  for (int fail = 0; fail < 512; ++fail) {
    reset_alloc_counts(fail);
    npdf_jbig2_image page;
    uint8_t dummy_data = 0;
    npdf_jbig2_image_init_external(&page, 0, 0, 0, &dummy_data);
    const int jb = npdf_jbig2_decode_page(&ctx, kJbig2Page, sizeof(kJbig2Page),
                                          kJbig2Page, 0, &page);
    npdf_jbig2_image_destroy(&ctx, &page);
    CHECK(g_live == 0 && g_free_calls == g_alloc_calls);
    if (jb > 0) {
      reached = 1;
      break;
    }
  }
  CHECK(reached);

  reached = 0;
  for (int fail = 0; fail < 512; ++fail) {
    reset_alloc_counts(fail);
    jpx_out_bytes jp = {0};
    jpx_out_cstr jerr = {0};
    uint32_t jw = 0, jh = 0, jc = 0;
    const int js = npdf_jpx_decode(&ctx, kJpxCodestream, sizeof(kJpxCodestream), &jp,
                                   &jw, &jh, &jc, &jerr);
    if (jp.p) npdf_codec_free(&ctx.allocator, _Take(jp.p));
    CHECK(g_live == 0 && g_free_calls == g_alloc_calls);
    if (js == NPDF_JPX_STATUS_OK) {
      reached = 1;
      break;
    }
  }
  CHECK(reached);
  reset_alloc_counts(-1);
}

static void deep_color_chain(void) {
  npdf_value inner;
  npdf_value_init(&inner);
  npdf_value_set_name(&inner, "DeviceRGB");
  int built = 1;
  for (int i = 0; i < 100; ++i) {
    npdf_value arr;
    npdf_value_init(&arr);
    npdf_value_set_array(&arr);
    npdf_value name;
    npdf_value_init(&name);
    npdf_value_set_name(&name, "Indexed");
    int ok = npdf_value_array_push(&arr, &name);
    npdf_value_destroy(&name);
    if (!ok) {
      npdf_value_destroy(&arr);
      built = 0;
      break;
    }
    npdf_value base;
    npdf_value_init(&base);
    npdf_value_move(&base, &inner);
    ok = npdf_value_array_push(&arr, &base);
    npdf_value_destroy(&base);
    if (!ok) {
      npdf_value_destroy(&arr);
      built = 0;
      break;
    }
    npdf_value hi;
    npdf_value_init(&hi);
    npdf_value_set_integer(&hi, 0);
    ok = npdf_value_array_push(&arr, &hi);
    npdf_value_destroy(&hi);
    if (!ok) {
      npdf_value_destroy(&arr);
      built = 0;
      break;
    }
    npdf_value tbl;
    npdf_value_init(&tbl);
    ok = npdf_value_set_string_literal(&tbl, "x");
    if (ok) {
      ok = npdf_value_array_push(&arr, &tbl);
      npdf_value_destroy(&tbl);
    } else {
      npdf_value_destroy(&tbl);
    }
    if (!ok) {
      npdf_value_destroy(&arr);
      built = 0;
      break;
    }
    npdf_value_move(&inner, &arr);
  }
  CHECK(built);
  if (built) {
    npdf_color_space *_Owned _Nullable cs = npdf_color_resolve(NULL, &inner, NULL);
    CHECK(cs == NULL);
    if (cs) npdf_color_space_destroy(cs);
  }
  npdf_value_destroy(&inner);
}

static int put_int(npdf_value *dict, const char *key, int64_t n) {
  npdf_value item;
  npdf_value_init(&item);
  npdf_value_set_integer(&item, n);
  int ok = npdf_value_dict_set(dict, key, &item);
  npdf_value_destroy(&item);
  return ok;
}

static int put_number_array(npdf_value *dict, const char *key, int64_t a,
                            int64_t b) {
  npdf_value arr;
  npdf_value_init(&arr);
  npdf_value_set_array(&arr);
  int ok = 1;
  for (int i = 0; i < 2 && ok; ++i) {
    npdf_value item;
    npdf_value_init(&item);
    npdf_value_set_integer(&item, i == 0 ? a : b);
    ok = npdf_value_array_push(&arr, &item);
    npdf_value_destroy(&item);
  }
  if (ok) ok = npdf_value_dict_set(dict, key, &arr);
  npdf_value_destroy(&arr);
  return ok;
}

static int put_empty_array(npdf_value *dict, const char *key) {
  npdf_value arr;
  npdf_value_init(&arr);
  npdf_value_set_array(&arr);
  int ok = npdf_value_dict_set(dict, key, &arr);
  npdf_value_destroy(&arr);
  return ok;
}

static int put_one_array(npdf_value *dict, const char *key, int64_t a) {
  npdf_value arr;
  npdf_value_init(&arr);
  npdf_value_set_array(&arr);
  npdf_value item;
  npdf_value_init(&item);
  npdf_value_set_integer(&item, a);
  int ok = npdf_value_array_push(&arr, &item);
  npdf_value_destroy(&item);
  if (ok) ok = npdf_value_dict_set(dict, key, &arr);
  npdf_value_destroy(&arr);
  return ok;
}

static int build_leaf_function(npdf_value *out) {
  npdf_value_init(out);
  npdf_value_set_dict(out);
  int ok = put_int(out, "FunctionType", 2) &&
           put_number_array(out, "Domain", 0, 1) &&
           put_one_array(out, "C0", 0) && put_one_array(out, "C1", 1) &&
           put_int(out, "N", 1);
  if (!ok) npdf_value_destroy(out);
  return ok;
}

static int build_two_output_leaf(npdf_value *out) {
  npdf_value_init(out);
  npdf_value_set_dict(out);
  int ok = put_int(out, "FunctionType", 2) &&
           put_number_array(out, "Domain", 0, 1) &&
           put_number_array(out, "C0", 0, 0) &&
           put_number_array(out, "C1", 1, 1) && put_int(out, "N", 1);
  if (!ok) npdf_value_destroy(out);
  return ok;
}

/* Wrap `inner` in a type 3 function; consumes `inner` on all paths. */
static int build_stitching_function(npdf_value *out, npdf_value *inner) {
  npdf_value_init(out);
  npdf_value_set_dict(out);
  int ok = put_int(out, "FunctionType", 3) &&
           put_number_array(out, "Domain", 0, 1) &&
           put_number_array(out, "Range", 0, 1) &&
           put_number_array(out, "Encode", 0, 1) &&
           put_empty_array(out, "Bounds");
  if (!ok) {
    npdf_value_destroy(inner);
    npdf_value_destroy(out);
    return 0;
  }
  npdf_value arr;
  npdf_value_init(&arr);
  npdf_value_set_array(&arr);
  int pushed = npdf_value_array_push(&arr, inner);
  npdf_value_destroy(inner);
  if (!pushed || !npdf_value_dict_set(out, "Functions", &arr)) {
    npdf_value_destroy(&arr);
    npdf_value_destroy(out);
    return 0;
  }
  npdf_value_destroy(&arr);
  return 1;
}

static void function_depth_limits(void) {
  for (int wrap = 0; wrap < 2; ++wrap) {
    const int depth = wrap == 0 ? 8 : 100;
    npdf_value inner;
    int built = build_leaf_function(&inner);
    for (int i = 0; built && i < depth; ++i) {
      npdf_value out;
      if (!build_stitching_function(&out, &inner)) {
        npdf_value_destroy(&out);
        built = 0;
        break;
      }
      npdf_value_move(&inner, &out);
      npdf_value_destroy(&out);
    }
    CHECK(built);
    if (built) {
      npdf_function *_Owned _Nullable fn = npdf_function_parse(NULL, &inner);
      if (wrap == 0) {
        CHECK(fn != NULL);
        if (fn) {
          double in = 0.5, out = 0.0;
          npdf_function_eval(fn, &in, &out);
          CHECK(out > 0.49 && out < 0.51);
          npdf_function_destroy(fn);
        }
      } else {
        CHECK(fn == NULL);
        if (fn) npdf_function_destroy(fn);
      }
    }
    npdf_value_destroy(&inner);
  }
  /* Deferred type 3 finalization must reject a /Range output-count mismatch
   * without leaking children or pending tasks. */
  npdf_value two;
  int built = build_two_output_leaf(&two);
  CHECK(built);
  if (built) {
    npdf_value outer;
    if (!build_stitching_function(&outer, &two)) {
      npdf_value_destroy(&outer);
      CHECK(0);
    } else {
      npdf_function *_Owned _Nullable fn = npdf_function_parse(NULL, &outer);
      CHECK(fn == NULL);
      if (fn) npdf_function_destroy(fn);
      npdf_value_destroy(&outer);
    }
  }
  npdf_value_destroy(&two);
}

int main(void) {
  deep_values();
  wide_values();
  parser_limits();
  codec_allocator_paths();
  codec_oom_paths();
  deep_color_chain();
  function_depth_limits();
  printf("hardening: %s\n", failures ? "FAILED" : "OK");
  return failures ? 1 : 0;
}
