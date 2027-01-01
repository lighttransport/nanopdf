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
static _Atomic int g_free_calls = 0;

static void *_Owned _Nullable counting_alloc_fn(void *_Unchecked _Nullable ud,
                                                size_t size) {
  (void)ud;
  g_alloc_calls++;
  return malloc(size);
}

static void counting_free_fn(void *_Unchecked _Nullable ud,
                             void *_Owned _Nullable p) {
  (void)ud;
  g_free_calls++;
  if (p) free(_Take(p));
}

static void codec_allocator_paths(void) {
  g_alloc_calls = 0;
  g_free_calls = 0;
  npdf_codec_allocator a = {NULL, counting_alloc_fn, NULL, counting_free_fn};
  const uint8_t tiny[2] = {0xff, 0xd8};
  size_t out_size = 0;
  int w = 0, h = 0, n = 0;
  uint8_t *_Owned _Nullable px =
      npdf_jpeg_decode_alloc(&a, tiny, sizeof(tiny), 1, &out_size, &w, &h, &n);
  CHECK(px == NULL || out_size > 0);
  if (px) counting_free_fn(NULL, _Take(px));
  CHECK(g_alloc_calls > 0 && g_alloc_calls == g_free_calls);

  g_alloc_calls = 0;
  g_free_calls = 0;
  const uint8_t g4[8] = {0};
  size_t ccitt_size = 0;
  uint8_t *_Owned _Nullable bits =
      npdf_ccitt_decode_alloc(&a, g4, sizeof(g4), 1, 1, -1, 0, 0, 1, &ccitt_size);
  if (bits) counting_free_fn(NULL, _Take(bits));
  CHECK(g_alloc_calls > 0 && g_alloc_calls == g_free_calls);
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
    CHECK(cs != NULL);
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

static int build_leaf_function(npdf_value *out) {
  npdf_value_init(out);
  npdf_value_set_dict(out);
  int ok = put_int(out, "FunctionType", 2) &&
           put_number_array(out, "Domain", 0, 1) &&
           put_number_array(out, "C0", 0, 0) &&
           put_number_array(out, "C1", 1, 1) && put_int(out, "N", 1);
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
  printf("hardening: %s\n", failures ? "FAILED" : "OK");
  return failures ? 1 : 0;
}
