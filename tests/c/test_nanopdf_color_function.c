/* SPDX-License-Identifier: Apache-2.0
 * Focused C11 tests for PDF color spaces and FunctionTypes 0, 2, 3 and 4. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-color.h"
#include "npdf-function.h"
#include "npdf-parser.h"

static _Atomic int failures;
#define CHECK(x) do { if (!(x)) { ++failures; \
  fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

static int near(double a, double b) { return fabs(a - b) < 1e-6; }

static int parse_value(const char *src, npdf_value *out) {
  npdf_parser p;
  const uint8_t *data = (const uint8_t *)__null_terminated_to_indexable(src);
  npdf_parser_init(&p, data, strlen(src));
  npdf_value_init(out);
  return npdf_parse_object(&p, out);
}

static npdf_function *_Nullable _Owned compile_function_dict(const char *src) {
  npdf_value v;
  if (!parse_value(src, &v)) {
    npdf_value_destroy(&v);
    return NULL;
  }
  npdf_function *_Owned _Nullable fn = npdf_function_parse(NULL, &v);
  npdf_value_destroy(&v);
  return fn;
}

static npdf_function *_Nullable _Owned compile_function_stream(
    const char *dict_src, const uint8_t *__counted_by(size) data, size_t size) {
  npdf_value dict, stream;
  if (!parse_value(dict_src, &dict)) {
    npdf_value_destroy(&dict);
    return NULL;
  }
  uint8_t *_Nullable copy = (uint8_t *)malloc(size ? size : 1);
  if (!copy) { npdf_value_destroy(&dict); return NULL; }
  if (size) npdf_memcpy_bytes(copy, data, size);
  npdf_value *_Owned _Nullable heap_dict = (npdf_value *)malloc(sizeof(*heap_dict));
  if (!heap_dict) { free(copy); npdf_value_destroy(&dict); return NULL; }
  npdf_value_init(heap_dict);
  if (!npdf_value_copy(heap_dict, &dict)) {
    npdf_value_destroy(heap_dict);
    free(heap_dict);
    free(copy);
    npdf_value_destroy(&dict);
    return NULL;
  }
  npdf_value_destroy(&dict);
  npdf_value_init(&stream);
  {
    npdf_value_set_stream(&stream, heap_dict, _Take(copy), size);
    npdf_value_destroy(heap_dict);
    free(heap_dict);
  }
  npdf_function *_Owned _Nullable fn = npdf_function_parse(NULL, &stream);
  npdf_value_destroy(&stream);
  return fn;
}

static void test_functions(void) {
  npdf_function *_Owned _Nullable fn = compile_function_dict(
      "<< /FunctionType 2 /Domain [0 1] /C0 [0 1 2] /C1 [1] /N 1 >>");
  CHECK(fn != NULL);
  if (fn) {
    double in = 0.5, out[3] = {0};
    CHECK(npdf_function_output_count(fn) == 3);
    npdf_function_eval(fn, &in, out);
    CHECK(near(out[0], 0.5) && near(out[1], 1.0) && near(out[2], 1.5));
  }
  if (fn) {
    npdf_function_destroy(fn);
  }

  const uint8_t samples[] = {0, 255};
  fn = compile_function_stream(
      "<< /FunctionType 0 /Domain [0 1] /Range [0 1] /Size [2] "
      "/BitsPerSample 8 /Encode [0 1] /Decode [1 0] >>",
      samples, sizeof(samples));
  CHECK(fn != NULL);
  if (fn) {
    double out = 0, in = 0;
    npdf_function_eval(fn, &in, &out); CHECK(near(out, 1.0));
    in = 0.5; npdf_function_eval(fn, &in, &out); CHECK(near(out, 0.5));
    in = 1; npdf_function_eval(fn, &in, &out); CHECK(near(out, 0.0));
  }
  if (fn) {
    npdf_function_destroy(fn);
  }

  fn = compile_function_dict(
      "<< /FunctionType 3 /Domain [0 1] /Functions ["
      "<< /FunctionType 2 /Domain [0 1] /C0 [0] /C1 [1] /N 1 >> "
      "<< /FunctionType 2 /Domain [0 1] /C0 [10] /C1 [20] /N 1 >> "
      "<< /FunctionType 2 /Domain [0 1] /C0 [100] /C1 [200] /N 1 >> ] "
      "/Bounds [.25 .75] /Encode [0 1 0 1 0 1] >>");
  CHECK(fn != NULL);
  if (fn) {
    double in, out;
    in = .125; npdf_function_eval(fn, &in, &out); CHECK(near(out, .5));
    in = .5; npdf_function_eval(fn, &in, &out); CHECK(near(out, 15));
    in = .875; npdf_function_eval(fn, &in, &out); CHECK(near(out, 150));
  }
  if (fn) {
    npdf_function_destroy(fn);
  }

  static const uint8_t calculator[] =
      "{ dup .5 lt { 90 sin } { 180 cos } ifelse }";
  fn = compile_function_stream(
      "<< /FunctionType 4 /Domain [0 1] /Range [-1 1] >>",
      calculator, sizeof(calculator) - 1);
  CHECK(fn != NULL);
  if (fn) {
    double in = .25, out = 0;
    npdf_function_eval(fn, &in, &out); CHECK(near(out, 1));
    in = .75; npdf_function_eval(fn, &in, &out); CHECK(near(out, -1));
  }
  if (fn) {
    npdf_function_destroy(fn);
  }

  /* Stack operators: `2 copy` on (x y) gives (x y x y); `3 1 roll` on
   * (a b c) gives (c a b), `3 -1 roll` gives (b c a). Both were wrong
   * (copy indexed a moving top, roll rotated the wrong way). */
  static const uint8_t stackops[] =
      "{ 2 copy mul 3 1 roll 5 6 7 3 -1 roll }";
  fn = compile_function_stream(
      "<< /FunctionType 4 /Domain [0 1 0 1] "
      "/Range [0 1 0 1 0 1 0 10 0 10 0 10] >>",
      stackops, sizeof(stackops) - 1);
  CHECK(fn != NULL);
  if (fn) {
    double in[2] = {0.5, 0.25}, out[6] = {0};
    npdf_function_eval(fn, in, out);
    CHECK(near(out[0], 0.125) && near(out[1], 0.5) && near(out[2], 0.25));
    CHECK(near(out[3], 6) && near(out[4], 7) && near(out[5], 5));
  }
  if (fn) {
    npdf_function_destroy(fn);
  }
}

static void test_colors(void) {
  npdf_value v;
  CHECK(parse_value(
      "[/CalRGB << /WhitePoint [.95047 1 1.08883] /Gamma [1 1 1] "
      "/Matrix [.95047 1 1.08883 0 0 0 0 0 0] >>]", &v));
  npdf_color_space *_Owned _Nullable cs = npdf_color_resolve(NULL, &v, NULL);
  CHECK(cs != NULL);
  if (cs) {
    double in[3] = {1, 0, 0}, r, g, b;
    npdf_color_to_rgb(cs, in, 3, &r, &g, &b);
    CHECK(r > .99 && g > .99 && b > .99);
  }
  if (cs) {
    npdf_color_space_destroy(cs);
  }
  npdf_value_destroy(&v);

  CHECK(parse_value(
      "[/Lab << /WhitePoint [.95047 1 1.08883] /Range [-10 10 -20 20] >>]",
      &v));
  cs = npdf_color_resolve(NULL, &v, NULL);
  CHECK(cs != NULL);
  if (cs) {
    double a[3] = {50, 1000, -1000}, limited[3] = {50, 10, -20};
    double r0, g0, b0, r1, g1, b1;
    npdf_color_to_rgb(cs, a, 3, &r0, &g0, &b0);
    npdf_color_to_rgb(cs, limited, 3, &r1, &g1, &b1);
    CHECK(near(r0, r1) && near(g0, g1) && near(b0, b1));
  }
  if (cs) {
    npdf_color_space_destroy(cs);
  }
  npdf_value_destroy(&v);
}

int main(void) {
  test_functions();
  test_colors();
  printf("color/function C11: %s\n", failures ? "FAIL" : "OK");
  return failures ? 1 : 0;
}
