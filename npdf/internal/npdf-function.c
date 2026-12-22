/* SPDX-License-Identifier: Apache-2.0
 * npdf-function.c — Pure C11 PDF Function objects (see npdf-function.h).
 */
#include "npdf-function.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "npdf-document.h"
#include "npdf-safemath.h"

struct npdf_function {
  int type;
  int n_in, n_out;
  double *_Owned _Nullable __counted_by_or_null(2 * n_in) domain; /* 2*n_in */
  double *_Owned _Nullable __counted_by_or_null(2 * n_out)
      range; /* 2*n_out (may be NULL) */

  /* type 2 (exponential) */
  double *_Owned _Nullable __counted_by_or_null(n_out) c0;
  double *_Owned _Nullable __counted_by_or_null(n_out) c1;
  double n_exp;

  /* type 0 (sampled) */
  int *_Owned _Nullable __counted_by_or_null(n_in) size;
  int bits_per_sample;
  int order;
  double *_Owned _Nullable __counted_by_or_null(2 * n_in)
      encode; /* 2*n_in: domain to sample coordinates */
  double *_Owned _Nullable __counted_by_or_null(2 * n_out)
      decode; /* 2*n_out: normalized samples to outputs */
  uint8_t *_Owned _Nullable __counted_by_or_null(sample_count) samples;
  size_t sample_count;
  int sample_bps; /* bits per component sample */
  int n_out_dim;  /* output components per lattice point */

  /* type 3 (stitching) */
  npdf_function *_Nullable _Owned *_Nullable _Owned __counted_by_or_null(n_subs) subs;
  int n_subs;
  double *_Owned _Nullable __counted_by_or_null(n_bounds) bounds; /* n_subs-1 */
  double *_Owned _Nullable __counted_by_or_null(2 * n_subs) encode3; /* 2*n_subs */
  int n_bounds;

  /* type 4 (PostScript) */
  char *_Owned _Nullable __counted_by_or_null(ps_len) ps; /* program source */
  size_t ps_len;
};

/* Copy n bytes between unchecked buffers (audited: callers bound-check). */
__unsafe static void npdf_dup_bytes(uint8_t *_Nullable _Unchecked dst,
                                    const uint8_t *_Nullable _Unchecked src,
                                    size_t n) {
  if (!dst || !src || n == 0) return;
  uint8_t *__bidi_indexable d = NPDF_VIEW(uint8_t *, dst, n);
  const uint8_t *__bidi_indexable s =
      NPDF_VIEW(const uint8_t *, src, n);
  npdf_memcpy_bytes(d, s, n);
}

/* Store a parsed sub-function into a plain (void*-viewed) array; used by
 * npdf_function_parse's self-recursive type-3 branch, whose call sites the
 * checker otherwise degrades. */
__unsafe static void npdf_zero_decoded_stream_ds(npdf_decoded_stream *_Empties p) {
  npdf_memset_bytes(p, 0, sizeof(*p));
}

/* ---- helpers ---- */

static int read_doubles(const npdf_value *v, double *__counted_by(maxn) out,
                        int maxn, int *count) {
  *count = 0;
  if (!v || v->kind != NPDF_VALUE_ARRAY) return 0;
  int n = (int)npdf_value_array_length(v);
  int k = 0;
  for (int i = 0; i < n && k < maxn; ++i) {
    const npdf_value *e = npdf_value_array_get_const(v, (size_t)i);
    if (!e) continue;
    out[k++] = npdf_value_as_real(e);
  }
  *count = k;
  return 1;
}

static double clamp_range(const npdf_function *fn, int j, double v) {
  if (fn->range && j * 2 + 1 < fn->n_out * 2) {
    double lo = fn->range[j * 2], hi = fn->range[j * 2 + 1];
    if (v < lo) v = lo;
    if (v > hi) v = hi;
  }
  return v;
}

/* ---- parse ---- */

static npdf_function *_Nullable _Owned alloc_fn(void) {
  npdf_function *f = (npdf_function *)calloc(1, sizeof(*f));
  return f;
}

#define NPDF_FUNCTION_MAX_DEPTH 8
#define NPDF_FUNCTION_MAX_COUNT 4096

/* `budget` counts the functions still allowed: stitching functions may refer
 * to themselves, many times over. */
__unsafe static npdf_function *_Nullable _Owned npdf_function_parse_nested(
    npdf_document *_Nullable doc, const npdf_value *fn, int depth, int *budget) {
  if (!fn || depth > NPDF_FUNCTION_MAX_DEPTH || --*budget < 0) return NULL;
  npdf_value scratch;
  npdf_value_init(&scratch);
  if (fn->kind == NPDF_VALUE_REFERENCE) {
    /* Resolve indirect references up front (no recursion: the parse body
     * always works on the materialized copy in `scratch`). */
    if (!doc) {
      npdf_value_destroy(&scratch);
      return NULL;
    }
    npdf_resolved_object ro;
    npdf_document_load_object(doc, fn->ref.object_number, fn->ref.generation,
                             &ro);
    if (ro.success) {
      npdf_value_move(&scratch, &ro.value);
    }
    npdf_resolved_object_destroy(&ro);
    if (scratch.kind == NPDF_VALUE_UNDEFINED) {
      npdf_value_destroy(&scratch);
      return NULL;
    }
  } else {
    /* Materialize a deep copy so `v` has a single provenance for Safe-C. */
    if (!npdf_value_copy(&scratch, fn)) {
      npdf_value_destroy(&scratch);
      return NULL;
    }
  }
  const npdf_value *v = &scratch;

  /* A function is either a stream or a dict. */
  const npdf_value *dict = NULL;
  if (v->kind == NPDF_VALUE_STREAM) {
    dict = npdf_value_stream_dict_const(v);
  } else if (v->kind == NPDF_VALUE_DICT) {
    dict = v;
  }
  if (!dict) {
    npdf_value_destroy(&scratch);
    return NULL;
  }

  const npdf_value *ft = npdf_value_dict_get_const(dict, "FunctionType");
  if (!ft) {
    npdf_value_destroy(&scratch);
    return NULL;
  }
  int type = (int)npdf_value_as_integer(ft);
  npdf_function *f = alloc_fn();
  if (!f) {
    npdf_value_destroy(&scratch);
    return NULL;
  }
  f->type = type;

  /* Parse into locals; publish count/pointer pairs adjacently at the end so
   * Safe-C sees every counted buffer bound to its final count exactly once. */
  int n_in = 0, n_out = 0;
  double *_Owned _Nullable domain = NULL;
  double *_Owned _Nullable range = NULL;
  double *_Owned _Nullable c0 = NULL;
  double *_Owned _Nullable c1 = NULL;
  int *_Owned _Nullable size_arr = NULL;
  double *_Owned _Nullable encode = NULL;
  double *_Owned _Nullable decode = NULL;
  uint8_t *_Owned _Nullable samples = NULL;
  size_t sample_count = 0;
  npdf_function *_Nullable _Owned *_Nullable _Owned subs = NULL;
  int n_subs = 0;
  double *_Owned _Nullable bounds = NULL;
  int n_bounds = 0;
  double *_Owned _Nullable encode3 = NULL;
  char *_Owned _Nullable ps = NULL;
  size_t ps_len = 0;

  const npdf_value *dom = npdf_value_dict_get_const(dict, "Domain");
  if (dom && dom->kind == NPDF_VALUE_ARRAY) {
    int ni = (int)npdf_value_array_length(dom) / 2;
    if (ni > 0) {
      double *_Owned _Nullable d =
          (double *)malloc((size_t)ni * 2 * sizeof(double));
      if (!d) goto parse_fail;
      for (int i = 0; i < ni * 2; ++i) {
        const npdf_value *e = npdf_value_array_get_const(dom, (size_t)i);
        d[i] = e ? npdf_value_as_real(e) : 0.0;
      }
      domain = d;
      n_in = ni;
    }
  }
  const npdf_value *rng = npdf_value_dict_get_const(dict, "Range");
  if (rng && rng->kind == NPDF_VALUE_ARRAY) {
    int nr = (int)npdf_value_array_length(rng) / 2;
    if (nr > 0) {
      double *_Owned _Nullable r =
          (double *)malloc((size_t)nr * 2 * sizeof(double));
      if (!r) goto parse_fail;
      for (int i = 0; i < nr * 2; ++i) {
        const npdf_value *e = npdf_value_array_get_const(rng, (size_t)i);
        r[i] = e ? npdf_value_as_real(e) : 0.0;
      }
      range = r;
      n_out = nr;
    }
  }

  if (type == 2) {
    const npdf_value *n = npdf_value_dict_get_const(dict, "N");
    f->n_exp = n ? npdf_value_as_real(n) : 1.0;
    double b0[16], b1[16];
    int c0n = 0, c1n = 0;
    const npdf_value *c0v = npdf_value_dict_get_const(dict, "C0");
    const npdf_value *c1v = npdf_value_dict_get_const(dict, "C1");
    read_doubles(c0v, b0, 16, &c0n);
    read_doubles(c1v, b1, 16, &c1n);
    int m = n_out;
    if (c0n > m) m = c0n;
    if (c1n > m) m = c1n;
    if (m <= 0) m = 1;
    double *_Owned _Nullable n0 = (double *)malloc((size_t)m * sizeof(double));
    double *_Owned _Nullable n1 = (double *)malloc((size_t)m * sizeof(double));
    if (!n0 || !n1) {
      free(n0);
      free(n1);
      goto parse_fail;
    }
    for (int i = 0; i < m; ++i) {
      n0[i] = c0n > 0 ? b0[i < c0n ? i : c0n - 1] : 0.0;
      n1[i] = c1n > 0 ? b1[i < c1n ? i : c1n - 1] : 1.0;
    }
    /* n_out grows to hold C0/C1: re-publish range at the final count when a
     * /Range was present (no /Range means unclamped output, as before). */
    if (range && n_out != m) {
      double *_Owned _Nullable r2 =
          (double *)malloc((size_t)m * 2 * sizeof(double));
      if (!r2) {
        free(n0);
        free(n1);
        goto parse_fail;
      }
      for (int i = 0; i < m; ++i) {
        r2[2 * i] = (n_out > 0 && 2 * i < 2 * n_out) ? range[2 * i] : 0.0;
        r2[2 * i + 1] =
            (n_out > 0 && 2 * i + 1 < 2 * n_out) ? range[2 * i + 1] : 1.0;
      }
      free(range);
      range = r2;
    }
    c0 = n0;
    c1 = n1;
    n_out = m;
    if (n_in <= 0) {
      double *_Owned _Nullable d1 = (double *)malloc(2 * sizeof(double));
      if (!d1) goto parse_fail;
      d1[0] = 0.0;
      d1[1] = 1.0;
      free(domain);
      domain = d1;
      n_in = 1;
    }
  } else if (type == 0) {
    const npdf_value *sz = npdf_value_dict_get_const(dict, "Size");
    int m = 0;
    if (sz && sz->kind == NPDF_VALUE_ARRAY) {
      m = (int)npdf_value_array_length(sz);
    }
    if (!sz || m <= 0 || m > 8 || !domain) goto parse_fail;
    int *_Owned _Nullable sa = (int *)malloc((size_t)m * sizeof(int));
    if (!sa) goto parse_fail;
    for (int i = 0; i < m; ++i) {
      const npdf_value *e = npdf_value_array_get_const(sz, (size_t)i);
      sa[i] = e ? (int)npdf_value_as_integer(e) : 0;
      if (sa[i] <= 0) {
        free(sa);
        goto parse_fail;
      }
    }
    size_arr = sa;
    n_in = m;
    const npdf_value *bps = npdf_value_dict_get_const(dict, "BitsPerSample");
    f->bits_per_sample = bps ? (int)npdf_value_as_integer(bps) : 0;
    if (!(f->bits_per_sample == 1 || f->bits_per_sample == 2 ||
          f->bits_per_sample == 4 || f->bits_per_sample == 8 ||
          f->bits_per_sample == 12 || f->bits_per_sample == 16 ||
          f->bits_per_sample == 24 || f->bits_per_sample == 32))
      goto parse_fail;
    f->sample_bps = f->bits_per_sample;
    const npdf_value *ord = npdf_value_dict_get_const(dict, "Order");
    f->order = ord ? (int)npdf_value_as_integer(ord) : 1;
    if (f->order != 3) f->order = 1;
    double dbuf[32];
    int dc;
    const npdf_value *enc = npdf_value_dict_get_const(dict, "Encode");
    double *_Owned _Nullable en = (double *)malloc((size_t)2 * m * sizeof(double));
    if (!en) goto parse_fail;
    if (read_doubles(enc, dbuf, 32, &dc) && dc == 2 * m) {
      npdf_memcpy_bytes(en, dbuf, (size_t)2 * m * sizeof(double));
    } else {
      for (int i = 0; i < m; ++i) {
        en[2 * i] = 0.0;
        en[2 * i + 1] = (double)(size_arr[i] - 1);
      }
    }
    encode = en;
    if (n_out <= 0 || !range) goto parse_fail;
    const npdf_value *dec = npdf_value_dict_get_const(dict, "Decode");
    double *_Owned _Nullable de =
        (double *)malloc((size_t)2 * n_out * sizeof(double));
    if (!de) goto parse_fail;
    if (read_doubles(dec, dbuf, 32, &dc) && dc == 2 * n_out)
      npdf_memcpy_bytes(de, dbuf, (size_t)2 * n_out * sizeof(double));
    else
      npdf_memcpy_bytes(de, range, (size_t)2 * n_out * sizeof(double));
    decode = de;
    f->n_out_dim = n_out;
    /* decode sample table (may be filtered) */
    if (v->kind == NPDF_VALUE_STREAM) {
      npdf_decoded_stream ds;
      npdf_zero_decoded_stream_ds(&ds);
      if (doc) {
        npdf_document_decode_stream(doc, v,
                                    v->object_number, v->generation, &ds);
        if (ds.success) {
          if (ds.data != NULL && ds.size > 0) {
            uint8_t *_Owned _Nullable sm = (uint8_t *)malloc(ds.size);
            if (sm) {
              npdf_memcpy_bytes(sm, ds.data, ds.size);
              samples = sm;
              sample_count = ds.size;
            }
          }
        }
        npdf_decoded_stream_destroy(&ds);
      } else {
        const uint8_t *direct = npdf_value_stream_data(v);
        size_t direct_size = npdf_value_stream_size(v);
        if (direct != NULL && direct_size > 0) {
          uint8_t *_Owned _Nullable sm = (uint8_t *)malloc(direct_size);
          if (sm) {
            npdf_dup_bytes(sm, direct, direct_size);
            samples = sm;
            sample_count = direct_size;
          }
        }
      }
    }
    if (!samples) goto parse_fail;
    size_t lattice = 1, values = 0, bits = 0, need_bytes = 0;
    for (int i = 0; i < m; ++i)
      if (!npdf_size_mul(lattice, (size_t)size_arr[i], &lattice)) goto parse_fail;
    if (!npdf_size_mul(lattice, (size_t)n_out, &values) ||
        !npdf_size_mul(values, (size_t)f->bits_per_sample, &bits) ||
        !npdf_size_add(bits, 7, &need_bytes)) goto parse_fail;
    need_bytes /= 8;
    if (need_bytes > sample_count) goto parse_fail;
  } else if (type == 3) {
    const npdf_value *funcs = npdf_value_dict_get_const(dict, "Functions");
    if (funcs && funcs->kind == NPDF_VALUE_ARRAY) {
      int ns = (int)npdf_value_array_length(funcs);
      npdf_function *_Nullable _Owned *ss =
          (npdf_function **)calloc((size_t)ns, sizeof(npdf_function *));
      if (!ss) goto parse_fail;
      subs = ss;
      n_subs = ns;
      for (int i = 0; i < ns; ++i) {
        const npdf_value *sf = npdf_value_array_get_const(funcs, (size_t)i);
        ss[i] = npdf_function_parse_nested(doc, sf, depth + 1, budget);
        if (!ss[i]) goto parse_fail;
      }
    }
    double bbuf[64];
    int bc;
    const npdf_value *bnd = npdf_value_dict_get_const(dict, "Bounds");
    if (read_doubles(bnd, bbuf, 64, &bc) && bc == n_subs - 1) {
      double *_Owned _Nullable b = (double *)malloc((size_t)bc * sizeof(double));
      if (!b) goto parse_fail;
      for (int i = 0; i < bc; ++i) b[i] = bbuf[i];
      bounds = b;
      n_bounds = bc;
    }
    double ebuf[64];
    int ec;
    const npdf_value *enc = npdf_value_dict_get_const(dict, "Encode");
    if (read_doubles(enc, ebuf, 64, &ec) && ec == 2 * n_subs) {
      double *_Owned _Nullable e = (double *)malloc((size_t)ec * sizeof(double));
      if (!e) goto parse_fail;
      for (int i = 0; i < ec; ++i) e[i] = ebuf[i];
      encode3 = e;
    }
    if (n_in <= 0) {
      double *_Owned _Nullable d1 = (double *)malloc(2 * sizeof(double));
      if (!d1) goto parse_fail;
      d1[0] = 0.0;
      d1[1] = 1.0;
      free(domain);
      domain = d1;
      n_in = 1;
    }
    npdf_function *sub0 = NULL;
    if (n_subs > 0 && subs) sub0 = subs[0];
    if (sub0) {
      int so = sub0->n_out;
      if (range && n_out != so) goto parse_fail; /* malformed: /Range mismatch */
      if (!range) {
        double *_Owned _Nullable r2 =
            (double *)malloc((size_t)so * 2 * sizeof(double));
        if (!r2) goto parse_fail;
        for (int i = 0; i < so; ++i) {
          r2[2 * i] = 0.0;
          r2[2 * i + 1] = 1.0;
        }
        range = r2;
      }
      n_out = so;
    }
    if (n_subs <= 0 || !subs || !encode3 ||
        (n_subs > 1 && n_bounds != n_subs - 1)) goto parse_fail;
    for (int i = 0; i < n_subs; ++i) {
      npdf_function *_Nullable sf2 = subs[i];
      if (!sf2 || sf2->n_out != n_out) goto parse_fail;
    }
  } else if (type == 4) {
    if (v->kind == NPDF_VALUE_STREAM) {
      const uint8_t *d = NULL;
      size_t sz = 0;
      npdf_decoded_stream ds;
      npdf_zero_decoded_stream_ds(&ds);
      if (doc) {
        npdf_document_decode_stream(doc, v, v->object_number, v->generation, &ds);
        if (ds.success) { d = ds.data; sz = ds.size; }
      } else {
        d = npdf_value_stream_data(v);
        sz = npdf_value_stream_size(v);
      }
      if (d && sz > 0) {
        char *_Owned _Nullable prog = (char *)malloc(sz + 1);
        if (prog) {
          npdf_memcpy_bytes(prog, d, sz);
          prog[sz] = '\0';
          ps = prog;
          ps_len = sz;
        }
      }
      if (doc) npdf_decoded_stream_destroy(&ds);
    }
    if (!ps) goto parse_fail; /* (frees the parsed Domain/Range too) */
    if (n_in <= 0) {
      double *_Owned _Nullable d1 = (double *)malloc(2 * sizeof(double));
      if (!d1) goto parse_fail;
      d1[0] = 0.0;
      d1[1] = 1.0;
      free(domain);
      domain = d1;
      n_in = 1;
    }
    if (n_out <= 0) {
      double *_Owned _Nullable r2 = (double *)malloc(2 * sizeof(double));
      if (!r2) goto parse_fail;
      r2[0] = 0.0;
      r2[1] = 1.0;
      free(range);
      range = r2;
      n_out = 1;
    }
  } else {
    goto parse_fail; /* unsupported FunctionType: Domain/Range may be parsed */
  }

  /* Publish parsed state: each count and all of its dependent counted
   * pointers are assigned in one contiguous, side-effect-free group. */
  f->domain = domain;
  f->size = size_arr;
  f->encode = encode;
  f->n_in = n_in;
  f->range = range;
  f->c0 = c0;
  f->c1 = c1;
  f->decode = decode;
  f->n_out = n_out;
  f->samples = samples;
  f->sample_count = sample_count;
  f->subs = subs;
  f->encode3 = encode3;
  f->n_subs = n_subs;
  f->bounds = bounds;
  f->n_bounds = n_bounds;
  f->ps = ps;
  f->ps_len = ps_len;

  npdf_value_destroy(&scratch);
  return f;

parse_fail:
  free(domain);
  free(range);
  free(c0);
  free(c1);
  free(size_arr);
  free(encode);
  free(decode);
  free(samples);
  if (subs) {
    for (int i = 0; i < n_subs; ++i) {
      npdf_function *_Nullable sf2 = subs[i];
      if (sf2) npdf_function_destroy(sf2);
    }
  }
  free(subs);
  free(bounds);
  free(encode3);
  free(ps);
  npdf_function_destroy(f);
  npdf_value_destroy(&scratch);
  return NULL;
}

npdf_function *_Nullable _Owned npdf_function_parse(npdf_document *_Nullable doc,
                                                    const npdf_value *fn) {
  int budget = NPDF_FUNCTION_MAX_COUNT;
  return npdf_function_parse_nested(doc, fn, 0, &budget);
}

__unsafe void npdf_function_destroy(npdf_function *_Owned fn) {
  if (!fn) return;
  free(fn->domain);
  free(fn->range);
  free(fn->c0);
  free(fn->c1);
  free(fn->size);
  free(fn->decode);
  free(fn->encode);
  free(fn->samples);
  if (fn->subs) {
    for (int i = 0; i < fn->n_subs; ++i) npdf_function_destroy(fn->subs[i]);
    free(fn->subs);
  }
  free(fn->bounds);
  free(fn->encode3);
  free(fn->ps);
  free(fn);
}

int npdf_function_input_count(const npdf_function *fn) { return fn ? fn->n_in : 0; }
int npdf_function_output_count(const npdf_function *fn) {
  return fn ? fn->n_out : 0;
}

/* ---- sampled (type 0) bit reader ---- */

__unsafe static uint32_t sample_bits(const uint8_t *data, size_t total_bits,
                            size_t bitpos, int bits, int *ok) {
  const uint8_t *__bidi_indexable data_v =
      NPDF_VIEW(const uint8_t *, data,
                                    total_bits ? (size_t)(total_bits / 8 + 1) : 1);
  uint32_t val = 0;
  *ok = 0;
  if (!data || bits <= 0 || bits > 32 || bitpos > total_bits ||
      (size_t)bits > total_bits - bitpos) return 0;
  for (int i = 0; i < bits; ++i) {
    size_t bp = bitpos + (size_t)i;
    size_t byte = bp >> 3;
    int bit = (data_v[byte] >> (7 - (bp & 7))) & 1;
    val = (val << 1) | (uint32_t)bit;
  }
  *ok = 1;
  return val;
}

/* Read one output component value at a given lattice index (row-major with
 * first input varying fastest for Order 1). */
static double sampled_lookup(const npdf_function *f, size_t lattice,
                             int out_comp) {
  size_t bitpos = ((size_t)lattice * f->n_out_dim + out_comp) * f->bits_per_sample;
  int ok = 0;
  uint32_t raw = sample_bits(f->samples, f->sample_count * 8, bitpos,
                             f->bits_per_sample, &ok);
  if (!ok) return 0.0;
  double maxv = f->bits_per_sample == 32
                    ? 4294967295.0
                    : (double)(((uint32_t)1 << f->bits_per_sample) - 1u);
  double norm = maxv > 0 ? (double)raw / maxv : 0.0;
  if (f->decode) {
    double lo = f->decode[2 * out_comp];
    double hi = f->decode[2 * out_comp + 1];
    return lo + norm * (hi - lo);
  }
  if (f->range) {
    double lo = f->range[2 * out_comp];
    double hi = f->range[2 * out_comp + 1];
    return lo + norm * (hi - lo);
  }
  return norm;
}

/* Multi-dimensional linear interpolation. coords[] are fractional sample
 * positions per input dimension. */
__unsafe static double sampled_interp(const npdf_function *f,
                                      double *_Unchecked coords,
                                      int out_comp) {
  double *__bidi_indexable coords_v =
      NPDF_VIEW(double *, coords,
                                    (size_t)(f->n_in ? f->n_in : 1));
  int m = f->n_in;
  if (f->order == 3) {
    int combinations = 1 << (2 * m); /* four taps per dimension */
    double acc = 0.0;
    for (int c = 0; c < combinations; ++c) {
      double weight = 1.0;
      size_t idx = 0, stride = 1;
      for (int i = 0; i < m; ++i) {
        int base = (int)floor(coords_v[i]);
        double t = coords_v[i] - (double)base;
        double t2 = t * t, t3 = t2 * t;
        double weights[4] = {
            -0.5 * t + t2 - 0.5 * t3,
            1.0 - 2.5 * t2 + 1.5 * t3,
            0.5 * t + 2.0 * t2 - 1.5 * t3,
            -0.5 * t2 + 0.5 * t3};
        int tap = (c >> (2 * i)) & 3;
        int coord = base + tap - 1;
        int dim_size = f->size[i];
        if (coord < 0) coord = 0;
        if (coord >= dim_size) coord = dim_size - 1;
        weight *= weights[tap];
        idx += (size_t)coord * stride;
        stride *= (size_t)dim_size;
      }
      acc += weight * sampled_lookup(f, idx, out_comp);
    }
    return acc;
  }
  /* bitmask over 2^m corners */
  int corners = 1 << m;
  double acc = 0.0;
  for (int c = 0; c < corners; ++c) {
    double weight = 1.0;
    size_t idx = 0;
    size_t stride = 1;
    for (int i = 0; i < m; ++i) {
      int dim_size = f->size[i] > 0 ? f->size[i] : 1;
      int lo = (int)floor(coords_v[i]);
      if (lo < 0) lo = 0;
      if (lo > dim_size - 1) lo = dim_size - 1;
      int hi = lo + 1;
      if (hi > dim_size - 1) hi = dim_size - 1;
      int pick = (c >> i) & 1;
      int coord = pick ? hi : lo;
      double frac = coords_v[i] - (double)lo;
      weight *= pick ? frac : (1.0 - frac);
      idx += (size_t)coord * stride;
      stride *= (size_t)dim_size;
    }
    acc += weight * sampled_lookup(f, idx, out_comp);
  }
  return acc;
}

__unsafe static void eval_type0(const npdf_function *f,
                                const double *_Unchecked in,
                                double *_Unchecked out) {
  const double *__bidi_indexable in_v =
      NPDF_VIEW(const double *, in,
                                    (size_t)(f->n_in ? f->n_in : 1));
  double *__bidi_indexable out_v =
      NPDF_VIEW(double *, out,
                                    (size_t)(f->n_out ? f->n_out : 1));
  double coords[8];
  int m = f->n_in < 8 ? f->n_in : 8;
  for (int i = 0; i < m; ++i) {
    double x = in_v[i];
    double dmin = f->domain[2 * i], dmax = f->domain[2 * i + 1];
    double decmin = f->encode[2 * i], decmax = f->encode[2 * i + 1];
    if (x < dmin) x = dmin;
    if (x > dmax) x = dmax;
    double t = (dmax > dmin) ? (x - dmin) / (dmax - dmin) : 0.0;
    double e = decmin + t * (decmax - decmin);
    int sz = f->size[i];
    if (e < 0) e = 0;
    if (e > sz - 1) e = (double)(sz - 1);
    coords[i] = e;
  }
  for (int j = 0; j < f->n_out; ++j) {
    double v = sampled_interp(f, coords, j);
    out_v[j] = clamp_range(f, j, v);
  }
}

__unsafe static void eval_type2(const npdf_function *f,
                                const double *_Unchecked in,
                                double *_Unchecked out) {
  const double *__bidi_indexable in_v =
      NPDF_VIEW(const double *, in,
                                    (size_t)(f->n_in ? f->n_in : 1));
  double *__bidi_indexable out_v =
      NPDF_VIEW(double *, out,
                                    (size_t)(f->n_out ? f->n_out : 1));
  double x = in_v[0];
  if (f->domain) {
    if (x < f->domain[0]) x = f->domain[0];
    if (x > f->domain[1]) x = f->domain[1];
  }
  for (int j = 0; j < f->n_out; ++j) {
    double c0 = f->c0 ? f->c0[j < f->n_out && f->c0 ? j : 0] : 0.0;
    double c1 = f->c1 ? f->c1[j < f->n_out && f->c1 ? j : 0] : 1.0;
    double v = c0 + (c1 - c0) * pow(x, f->n_exp);
    out_v[j] = clamp_range(f, j, v);
  }
}

__unsafe static void eval_type3(const npdf_function *f,
                                const double *_Unchecked in,
                                double *_Unchecked out) {
  const double *__bidi_indexable in_v =
      NPDF_VIEW(const double *, in,
                                    (size_t)(f->n_in ? f->n_in : 1));
  double x = in_v[0];
  if (f->domain) {
    if (x < f->domain[0]) x = f->domain[0];
    if (x > f->domain[1]) x = f->domain[1];
  }
  int k = f->n_subs;
  if (k <= 0) return;
  int idx = 0;
  if (k == 1) {
    npdf_function_eval(f->subs[0], &x, out);
    return;
  }
  while (idx < k - 1 && idx < f->n_bounds && x >= f->bounds[idx]) idx++;
  double lo = (idx == 0) ? f->domain[0] : f->bounds[idx - 1];
  double hi = (idx == k - 1) ? f->domain[1] : f->bounds[idx];
  double xn = (hi > lo) ? (x - lo) / (hi - lo) : 0.0;
  if (f->encode3) {
    double e0 = f->encode3[2 * idx], e1 = f->encode3[2 * idx + 1];
    xn = e0 + xn * (e1 - e0);
  }
  if (f->subs[idx]) npdf_function_eval(f->subs[idx], &xn, out);
}

/* ---- PostScript calculator (type 4) ---- */

typedef struct {
  double *_Nullable _Owned __counted_by_or_null(cap) s;
  int top;
  int cap;
} ps_stack;

__unsafe static void ps_push(ps_stack *st, double v) {
  if (st->top >= st->cap) {
    int nc = st->cap ? st->cap * 2 : 16;
    /* ps_stack holds an owned buffer: grow with calloc and move, not realloc. */
    double *_Owned _Nullable ns =
        (double *)calloc((size_t)nc, sizeof(double));
    if (!ns) return;
    if (st->s) {
      for (int i = 0; i < st->top && i < st->cap; ++i) ns[i] = st->s[i];
    }
    free(st->s);
    st->s = ns;
    st->cap = nc;
  }
  double *__bidi_indexable buf =
      NPDF_VIEW(double *, st->s,
                                    st->cap ? st->cap : 1);
  buf[st->top++] = v;
}
static double ps_pop(ps_stack *st) {
  if (st->top <= 0) return 0.0;
  if (!st->s) {
    st->top = 0;
    return 0.0;
  }
  return st->s[--st->top];
}

/* Tokenize the PS program into an array. Tokens: numbers, names (incl.
 * operators), '{', '}', 'true', 'false', procedure bodies captured as a
 * single token holding the substring between matching braces. */
typedef struct {
  char *_Unchecked text; /* borrowed view into f->ps */
  int len;
  int is_num;
  double num;
  int is_proc; /* text points at body between { } (exclusive) */
} ps_token;

__unsafe static int ps_tokenize(const char *__counted_by(src_len) src,
                                size_t src_len, ps_token *_Unchecked toks,
                                int max) {
  const char *__bidi_indexable src_v =
      NPDF_VIEW(const char *, src, src_len ? src_len : 1);
  ps_token *__bidi_indexable toks_v =
      NPDF_VIEW(ps_token *, toks,
                                    (size_t)(max ? max : 1));
  int n = 0;
  const char *__bidi_indexable p = src_v;
  const char *__bidi_indexable end_src = src_v + src_len;
  while (p < end_src && n < max) {
    while (p < end_src && (*p == ' ' || *p == '\t' || *p == '\n' ||
                           *p == '\r' || *p == '\f')) p++;
    if (p >= end_src) break;
    if (*p == '%') {
      while (p < end_src && *p != '\n' && *p != '\r') p++;
      continue;
    }
    if (*p == '{') {
      int depth = 1;
      const char *q = p + 1;
      while (q < end_src && depth > 0) {
        if (*q == '{') depth++;
        else if (*q == '}') {
          depth--;
          if (depth == 0) break;
        }
        q++;
      }
      toks_v[n].text = (char *)(p + 1);
      toks_v[n].len = (int)(q - p - 1);
      toks_v[n].is_proc = 1;
      toks_v[n].is_num = 0;
      n++;
      p = q < end_src ? q + 1 : q;
      continue;
    }
    if (*p == '}') {
      p++;
      continue;
    }
    const char *start = p;
    while (p < end_src && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' &&
           *p != '{' && *p != '}') {
      /* string literals (...) ignored for our needs */
      if (*p == '(') {
        int depth = 1;
        p++;
        while (p < end_src && depth > 0) {
          if (*p == '\\' && p + 1 < end_src) p++;
          else if (*p == '(') depth++;
          else if (*p == ')') depth--;
          p++;
        }
        break;
      }
      p++;
    }
    int len = (int)(p - start);
    if (len == 0) break;
    char buf[64];
    if (len > 63) len = 63;
    npdf_memcpy_bytes(buf, NPDF_VIEW(const char *, start, (size_t)len ? (size_t)len : 1), (size_t)len);
    buf[len] = '\0';
    ps_token *t = &toks_v[n];
    char *__single end = NULL;
    double d = strtod(buf, &end);
    if (end && *end == '\0' && len > 0 && (buf[0] == '.' || (buf[0] >= '0' && buf[0] <= '9') ||
        ((buf[0] == '-' || buf[0] == '+') && buf[1] >= '0' && buf[1] <= '9'))) {
      t->is_num = 1;
      t->num = d;
    } else {
      t->is_num = 0;
      t->text = (char *)start;
      t->len = len;
    }
    t->is_proc = 0;
    n++;
  }
  return n;
}

/* Evaluate tokens [start, end) with the stack. Returns new index. */
/* PS operator names are unchecked views into the program buffer. */
__unsafe static int ps_name_is(const void *_Noescape _Unchecked name, int len,
                               const void *_Noescape _Unchecked lit, int litlen) {
  if (!name || !lit || len != litlen) return 0;
  const char *__bidi_indexable a =
      NPDF_VIEW(const char *, name, (size_t)(len > 0 ? len : 1));
  const char *__bidi_indexable b =
      NPDF_VIEW(const char *, lit, (size_t)(litlen > 0 ? litlen : 1));
  for (int i = 0; i < len; i++)
    if (a[i] != b[i]) return 0;
  return 1;
}

__unsafe static int ps_eval_block(const ps_token *_Unchecked toks, int count,
                                  int start, ps_stack *st, int depth);

__unsafe static int ps_eval_block(const ps_token *_Unchecked toks, int count,
                                  int start, ps_stack *st, int depth) {
  const ps_token *__bidi_indexable toks_v =
      NPDF_VIEW(const ps_token *, toks,
                                    (size_t)(count ? count : 1));
  if (depth > 32) return count;
  int i = start;
  ps_token tmp[256];
  int proc_true = -1, proc_false = -1;
  while (i < count) {
    const ps_token *t = &toks_v[i];
    if (t->is_num) {
      ps_push(st, t->num);
      i++;
      continue;
    }
    if (t->is_proc) {
      proc_true = proc_false;
      proc_false = i;
      i++;
      continue;
    }
    int len = t->len;
    const char *name = t->text;
    /* Procedure literals precede if/ifelse in calculator-function syntax. */
    if (len == 2 && ps_name_is(name, len, "if", (int)sizeof("if") - 1)) {
      int cond = (int)ps_pop(st);
      if (cond != 0 && proc_false >= 0) {
        ps_token body = toks_v[proc_false];
        int nc = 0;
        if (body.len > 0)
          nc = ps_tokenize(
              NPDF_VIEW(const char *, body.text,
                        (size_t)body.len ? (size_t)body.len : 1),
              (size_t)body.len, tmp, 256);
        ps_eval_block(tmp, nc, 0, st, depth + 1);
      }
      proc_true = proc_false = -1;
      i++;
      continue;
    }
    if (len == 6 && ps_name_is(name, len, "ifelse", (int)sizeof("ifelse") - 1)) {
      int cond = (int)ps_pop(st);
      int chosen = cond != 0 ? proc_true : proc_false;
      if (chosen >= 0) {
        ps_token body = toks_v[chosen];
        int nc =
            body.len > 0
                ? ps_tokenize(
                      NPDF_VIEW(const char *, body.text,
                                (size_t)body.len ? (size_t)body.len : 1),
                      (size_t)body.len, tmp, 256)
                : 0;
        ps_eval_block(tmp, nc, 0, st, depth + 1);
      }
      proc_true = proc_false = -1;
      i++;
      continue;
    }
    /* arithmetic / logic operators */
    if (len == 3 && ps_name_is(name, len, "add", (int)sizeof("add") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a + b);
    } else if (len == 3 && ps_name_is(name, len, "sub", (int)sizeof("sub") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a - b);
    } else if (len == 3 && ps_name_is(name, len, "mul", (int)sizeof("mul") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a * b);
    } else if (len == 3 && ps_name_is(name, len, "div", (int)sizeof("div") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, b != 0 ? a / b : 0.0);
    } else if (len == 4 && ps_name_is(name, len, "idiv", (int)sizeof("idiv") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, b != 0 ? (double)((int64_t)a / (int64_t)b) : 0.0);
    } else if (len == 3 && ps_name_is(name, len, "mod", (int)sizeof("mod") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, b != 0 ? (double)((int64_t)a % (int64_t)b) : 0.0);
    } else if (len == 3 && ps_name_is(name, len, "neg", (int)sizeof("neg") - 1)) {
      ps_push(st, -ps_pop(st));
    } else if (len == 3 && ps_name_is(name, len, "abs", (int)sizeof("abs") - 1)) {
      double a = ps_pop(st);
      ps_push(st, a < 0 ? -a : a);
    } else if (len == 3 && ps_name_is(name, len, "exp", (int)sizeof("exp") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, pow(a, b));
    } else if (len == 4 && ps_name_is(name, len, "sqrt", (int)sizeof("sqrt") - 1)) {
      double a = ps_pop(st);
      ps_push(st, a >= 0 ? sqrt(a) : 0.0);
    } else if (len == 3 && ps_name_is(name, len, "sin", (int)sizeof("sin") - 1)) {
      ps_push(st, sin(ps_pop(st) * (3.14159265358979323846 / 180.0)));
    } else if (len == 3 && ps_name_is(name, len, "cos", (int)sizeof("cos") - 1)) {
      ps_push(st, cos(ps_pop(st) * (3.14159265358979323846 / 180.0)));
    } else if (len == 4 && ps_name_is(name, len, "atan", (int)sizeof("atan") - 1)) {
      double x = ps_pop(st);
      double y = ps_pop(st);
      double a = atan2(y, x) * (180.0 / 3.14159265358979323846);
      ps_push(st, a < 0.0 ? a + 360.0 : a);
    } else if (len == 2 && ps_name_is(name, len, "ln", (int)sizeof("ln") - 1)) {
      double a = ps_pop(st);
      ps_push(st, a > 0 ? log(a) : 0.0);
    } else if (len == 3 && ps_name_is(name, len, "log", (int)sizeof("log") - 1)) {
      double a = ps_pop(st);
      ps_push(st, a > 0 ? log10(a) : 0.0);
    } else if (len == 5 && ps_name_is(name, len, "floor", (int)sizeof("floor") - 1)) {
      ps_push(st, floor(ps_pop(st)));
    } else if (len == 7 && ps_name_is(name, len, "ceiling", (int)sizeof("ceiling") - 1)) {
      ps_push(st, ceil(ps_pop(st)));
    } else if (len == 9 && ps_name_is(name, len, "truncate", (int)sizeof("truncate") - 1)) {
      double a = ps_pop(st);
      ps_push(st, (double)(int64_t)a);
    } else if (len == 5 && ps_name_is(name, len, "round", (int)sizeof("round") - 1)) {
      double a = ps_pop(st);
      ps_push(st, floor(a + 0.5));
    } else if (len == 3 && ps_name_is(name, len, "cvi", (int)sizeof("cvi") - 1)) {
      ps_push(st, (double)(int64_t)ps_pop(st));
    } else if (len == 3 && ps_name_is(name, len, "cvr", (int)sizeof("cvr") - 1)) {
      ps_push(st, ps_pop(st));
    } else if (len == 8 && ps_name_is(name, len, "bitshift", (int)sizeof("bitshift") - 1)) {
      int shift = (int)ps_pop(st);
      int32_t value = (int32_t)ps_pop(st);
      if (shift >= 0 && shift < 32) value = (int32_t)((uint32_t)value << shift);
      else if (shift < 0 && shift > -32) value >>= -shift;
      else value = 0;
      ps_push(st, (double)value);
    } else if (len == 3 && ps_name_is(name, len, "and", (int)sizeof("and") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, ((int64_t)a && (int64_t)b) ? 1.0 : 0.0);
    } else if (len == 2 && ps_name_is(name, len, "or", (int)sizeof("or") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, ((int64_t)a || (int64_t)b) ? 1.0 : 0.0);
    } else if (len == 3 && ps_name_is(name, len, "xor", (int)sizeof("xor") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, (((int64_t)a != 0) ^ ((int64_t)b != 0)) ? 1.0 : 0.0);
    } else if (len == 3 && ps_name_is(name, len, "not", (int)sizeof("not") - 1)) {
      ps_push(st, ps_pop(st) == 0 ? 1.0 : 0.0);
    } else if (len == 2 && ps_name_is(name, len, "eq", (int)sizeof("eq") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a == b ? 1.0 : 0.0);
    } else if (len == 2 && ps_name_is(name, len, "ne", (int)sizeof("ne") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a != b ? 1.0 : 0.0);
    } else if (len == 2 && ps_name_is(name, len, "gt", (int)sizeof("gt") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a > b ? 1.0 : 0.0);
    } else if (len == 2 && ps_name_is(name, len, "lt", (int)sizeof("lt") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a < b ? 1.0 : 0.0);
    } else if (len == 2 && ps_name_is(name, len, "ge", (int)sizeof("ge") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a >= b ? 1.0 : 0.0);
    } else if (len == 2 && ps_name_is(name, len, "le", (int)sizeof("le") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a <= b ? 1.0 : 0.0);
    } else if (len == 3 && ps_name_is(name, len, "dup", (int)sizeof("dup") - 1)) {
      double a = ps_pop(st);
      ps_push(st, a);
      ps_push(st, a);
    } else if (len == 4 && ps_name_is(name, len, "exch", (int)sizeof("exch") - 1)) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, b);
      ps_push(st, a);
    } else if (len == 3 && ps_name_is(name, len, "pop", (int)sizeof("pop") - 1)) {
      ps_pop(st);
    } else if (len == 4 && ps_name_is(name, len, "copy", (int)sizeof("copy") - 1)) {
      int n = (int)ps_pop(st);
      if (n > 0 && n <= st->top) {
        /* ps_push moves top, so index from a fixed base. */
        int base = st->top - n;
        for (int k = 0; k < n; ++k) ps_push(st, st->s[base + k]);
      }
    } else if (len == 5 && ps_name_is(name, len, "index", (int)sizeof("index") - 1)) {
      int n = (int)ps_pop(st);
      if (n >= 0 && n < st->top) ps_push(st, st->s[st->top - 1 - n]);
    } else if (len == 4 && ps_name_is(name, len, "roll", (int)sizeof("roll") - 1)) {
      int j = (int)ps_pop(st);
      int n = (int)ps_pop(st);
      if (n > 1 && j != 0 && st->top >= n) {
        j = ((j % n) + n) % n;
        /* One step of `n 1 roll`: the top element moves to the bottom of
         * the n window and the others move up (a b c 3 1 roll -> c a b). */
        for (int r = 0; r < j; ++r) {
          double t = st->s[st->top - 1];
          for (int k = st->top - 1; k > st->top - n; --k) st->s[k] = st->s[k - 1];
          st->s[st->top - n] = t;
        }
      }
    } else if (len == 4 && ps_name_is(name, len, "true", (int)sizeof("true") - 1)) {
      ps_push(st, 1.0);
    } else if (len == 5 && ps_name_is(name, len, "false", (int)sizeof("false") - 1)) {
      ps_push(st, 0.0);
    } else {
      /* unknown operator: ignore */
    }
    i++;
  }
  return count;
}

__unsafe static void eval_type4(const npdf_function *f,
                                const double *_Unchecked in,
                                double *_Unchecked out) {
  const double *__bidi_indexable in_v =
      NPDF_VIEW(const double *, in,
                                    (size_t)(f->n_in ? f->n_in : 1));
  double *__bidi_indexable out_v =
      NPDF_VIEW(double *, out,
                                    (size_t)(f->n_out ? f->n_out : 1));
  ps_token toks[512];
  int n = ps_tokenize(NPDF_VIEW(const char *, f->ps,
                                f->ps_len ? f->ps_len : 1),
                      f->ps_len, toks, 512);
  ps_stack st;
  st.s = NULL;
  st.cap = 0;
  st.top = 0;
  for (int i = 0; i < f->n_in; ++i) {
    double v = in_v[i];
    if (f->domain) {
      if (v < f->domain[2 * i]) v = f->domain[2 * i];
      if (v > f->domain[2 * i + 1]) v = f->domain[2 * i + 1];
    }
    ps_push(&st, v);
  }
  if (n == 1 && toks[0].is_proc) {
    ps_token body[512];
    int bn = ps_tokenize(NPDF_VIEW(const char *, toks[0].text,
                                   (size_t)toks[0].len ? (size_t)toks[0].len : 1),
                         (size_t)toks[0].len, body, 512);
    ps_eval_block(body, bn, 0, &st, 0);
  } else {
    ps_eval_block(toks, n, 0, &st, 0);
  }
  double *__bidi_indexable sbuf =
      NPDF_VIEW(double *, st.s, st.cap ? st.cap : 1);
  for (int j = 0; j < f->n_out; ++j) {
    int base = st.top >= f->n_out ? st.top - f->n_out : 0;
    double v = (base + j < st.top) ? sbuf[base + j]
                                   : (st.top > 0 ? sbuf[st.top - 1] : 0.0);
    out_v[j] = clamp_range(f, j, v);
  }
  free(st.s);
}

void npdf_function_eval(const npdf_function *fn, const double *in,
                        double *out) {
  if (!fn) return;
  switch (fn->type) {
    case 0: eval_type0(fn, in, out); break;
    case 2: eval_type2(fn, in, out); break;
    case 3: eval_type3(fn, in, out); break;
    case 4: eval_type4(fn, in, out); break;
    default: break;
  }
}

void npdf_function_eval_n(const npdf_function *fn,
                          const double *__counted_by(in_count) in, size_t in_count,
                          double *__counted_by(out_count) out, size_t out_count) {
  for (size_t j = 0; j < out_count; ++j) out[j] = 0.0;
  if (!fn) return;
  size_t ni = fn->n_in > 0 ? (size_t)fn->n_in : 1;
  size_t no = fn->n_out > 0 ? (size_t)fn->n_out : 1;
  /* Scratch sized by the function so evaluators never index past it. */
  double *_Owned _Nullable sin = calloc(ni, sizeof(double));
  double *_Owned _Nullable sout = calloc(no, sizeof(double));
  if (sin && sout) {
    for (size_t i = 0; i < ni && i < in_count; ++i) sin[i] = in[i];
    npdf_function_eval(fn, sin, sout);
    for (size_t j = 0; j < no && j < out_count; ++j) out[j] = sout[j];
  }
  if (sin) free(sin);
  if (sout) free(sout);
}
