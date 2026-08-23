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
  double *domain; /* 2*n_in */
  double *range;  /* 2*n_out (may be NULL) */

  /* type 2 (exponential) */
  double *c0, *c1;
  double n_exp;

  /* type 0 (sampled) */
  int *size;
  int bits_per_sample;
  int order;
  double *encode; /* 2*n_in: domain to sample coordinates */
  double *decode; /* 2*n_out: normalized samples to outputs */
  uint8_t *samples;
  size_t sample_count;
  int sample_bps; /* bits per component sample */
  int n_out_dim;  /* output components per lattice point */

  /* type 3 (stitching) */
  npdf_function **subs;
  int n_subs;
  double *bounds;   /* n_subs-2 */
  double *encode3;  /* 2*n_subs */
  int n_bounds;

  /* type 4 (PostScript) */
  char *ps; /* program source */
  size_t ps_len;
};

/* ---- helpers ---- */

static int read_doubles(const npdf_value *v, double *out, int maxn, int *count) {
  *count = 0;
  if (!v || v->kind != NPDF_VALUE_ARRAY) return 0;
  int n = (int)npdf_value_array_length(v);
  int k = 0;
  for (int i = 0; i < n && k < maxn; ++i) {
    const npdf_value *e = npdf_value_array_get((npdf_value *)v, (size_t)i);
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

static npdf_function *alloc_fn(void) {
  npdf_function *f = (npdf_function *)calloc(1, sizeof(*f));
  return f;
}

static const npdf_value *resolve_maybe(npdf_document *doc, const npdf_value *v,
                                        npdf_value *scratch) {
  if (doc && v && v->kind == NPDF_VALUE_REFERENCE) {
    npdf_resolved_object ro = npdf_document_load_object(
        doc, v->as.ref.object_number, v->as.ref.generation);
    if (ro.success) {
      npdf_value_move(scratch, &ro.value);
      npdf_resolved_object_destroy(&ro);
      return scratch;
    }
  }
  return v;
}

npdf_function *npdf_function_parse(npdf_document *doc, const npdf_value *fn) {
  if (!fn) return NULL;
  npdf_value scratch;
  npdf_value_init(&scratch);
  const npdf_value *v = resolve_maybe(doc, fn, &scratch);
  if (!v) {
    npdf_value_destroy(&scratch);
    return NULL;
  }

  /* A function is either a stream or a dict. */
  const npdf_value *dict = NULL;
  if (v->kind == NPDF_VALUE_STREAM) {
    dict = npdf_value_stream_dict((npdf_value *)v);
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

  const npdf_value *dom = npdf_value_dict_get_const(dict, "Domain");
  if (dom && dom->kind == NPDF_VALUE_ARRAY) {
    f->n_in = (int)npdf_value_array_length(dom) / 2;
    if (f->n_in > 0) {
      f->domain = (double *)malloc((size_t)f->n_in * 2 * sizeof(double));
      if (f->domain) {
        for (int i = 0; i < f->n_in * 2; ++i) {
          const npdf_value *e =
              npdf_value_array_get((npdf_value *)dom, (size_t)i);
          f->domain[i] = e ? npdf_value_as_real(e) : 0.0;
        }
      }
    }
  }
  const npdf_value *rng = npdf_value_dict_get_const(dict, "Range");
  if (rng && rng->kind == NPDF_VALUE_ARRAY) {
    f->n_out = (int)npdf_value_array_length(rng) / 2;
    if (f->n_out > 0) {
      f->range = (double *)malloc((size_t)f->n_out * 2 * sizeof(double));
      if (f->range) {
        for (int i = 0; i < f->n_out * 2; ++i) {
          const npdf_value *e =
              npdf_value_array_get((npdf_value *)rng, (size_t)i);
          f->range[i] = e ? npdf_value_as_real(e) : 0.0;
        }
      }
    }
  }

  if (type == 2) {
    const npdf_value *n = npdf_value_dict_get_const(dict, "N");
    f->n_exp = n ? npdf_value_as_real(n) : 1.0;
    double b0[16], b1[16];
    int c0n = 0, c1n = 0;
    const npdf_value *c0 = npdf_value_dict_get_const(dict, "C0");
    const npdf_value *c1 = npdf_value_dict_get_const(dict, "C1");
    read_doubles(c0, b0, 16, &c0n);
    read_doubles(c1, b1, 16, &c1n);
    int m = f->n_out;
    if (c0n > m) m = c0n;
    if (c1n > m) m = c1n;
    if (m <= 0) m = 1;
    f->n_out = m;
    f->c0 = (double *)malloc((size_t)m * sizeof(double));
    f->c1 = (double *)malloc((size_t)m * sizeof(double));
    if (!f->c0 || !f->c1) goto parse_fail;
    for (int i = 0; i < m; ++i) {
      f->c0[i] = c0n > 0 ? b0[i < c0n ? i : c0n - 1] : 0.0;
      f->c1[i] = c1n > 0 ? b1[i < c1n ? i : c1n - 1] : 1.0;
    }
    if (f->n_in <= 0) f->n_in = 1;
  } else if (type == 0) {
    const npdf_value *sz = npdf_value_dict_get_const(dict, "Size");
    f->n_in = (sz && sz->kind == NPDF_VALUE_ARRAY)
                  ? (int)npdf_value_array_length(sz) : 0;
    int m = f->n_in;
    if (m <= 0 || m > 8 || !f->domain) goto parse_fail;
    {
      f->size = (int *)malloc((size_t)m * sizeof(int));
      if (!f->size) goto parse_fail;
      for (int i = 0; i < m; ++i) {
        const npdf_value *e = npdf_value_array_get((npdf_value *)sz, (size_t)i);
        f->size[i] = e ? (int)npdf_value_as_integer(e) : 0;
        if (f->size[i] <= 0) goto parse_fail;
      }
    }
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
    f->encode = (double *)malloc((size_t)2 * m * sizeof(double));
    if (!f->encode) goto parse_fail;
    if (read_doubles(enc, dbuf, 32, &dc) && dc == 2 * m) {
      memcpy(f->encode, dbuf, (size_t)2 * m * sizeof(double));
    } else {
      for (int i = 0; i < m; ++i) {
        f->encode[2 * i] = 0.0;
        f->encode[2 * i + 1] = (double)(f->size[i] - 1);
      }
    }
    if (f->n_out <= 0 || !f->range) goto parse_fail;
    const npdf_value *dec = npdf_value_dict_get_const(dict, "Decode");
    f->decode = (double *)malloc((size_t)2 * f->n_out * sizeof(double));
    if (!f->decode) goto parse_fail;
    if (read_doubles(dec, dbuf, 32, &dc) && dc == 2 * f->n_out)
      memcpy(f->decode, dbuf, (size_t)2 * f->n_out * sizeof(double));
    else
      memcpy(f->decode, f->range, (size_t)2 * f->n_out * sizeof(double));
    f->n_out_dim = f->n_out;
    /* decode sample table (may be filtered) */
    if (v->kind == NPDF_VALUE_STREAM) {
      const uint8_t *stream_data = NULL;
      size_t stream_size = 0;
      npdf_decoded_stream ds;
      memset(&ds, 0, sizeof(ds));
      if (doc) {
        ds = npdf_document_decode_stream(doc, (npdf_value *)v,
                                         v->object_number, v->generation);
        if (ds.success) { stream_data = ds.data; stream_size = ds.size; }
      } else {
        stream_data = npdf_value_stream_data(v);
        stream_size = npdf_value_stream_size(v);
      }
      if (stream_data && stream_size > 0) {
        f->samples = (uint8_t *)malloc(stream_size);
        if (f->samples) {
          memcpy(f->samples, stream_data, stream_size);
          f->sample_count = stream_size;
        }
      }
      if (doc) npdf_decoded_stream_destroy(&ds);
    }
    if (!f->samples) goto parse_fail;
    size_t lattice = 1, values = 0, bits = 0, need_bytes = 0;
    for (int i = 0; i < m; ++i)
      if (!npdf_size_mul(lattice, (size_t)f->size[i], &lattice)) goto parse_fail;
    if (!npdf_size_mul(lattice, (size_t)f->n_out, &values) ||
        !npdf_size_mul(values, (size_t)f->bits_per_sample, &bits) ||
        !npdf_size_add(bits, 7, &need_bytes)) goto parse_fail;
    need_bytes /= 8;
    if (need_bytes > f->sample_count) goto parse_fail;
  } else if (type == 3) {
    const npdf_value *funcs = npdf_value_dict_get_const(dict, "Functions");
    if (funcs && funcs->kind == NPDF_VALUE_ARRAY) {
      f->n_subs = (int)npdf_value_array_length(funcs);
      f->subs = (npdf_function **)calloc((size_t)f->n_subs, sizeof(npdf_function *));
      if (f->subs) {
        for (int i = 0; i < f->n_subs; ++i) {
          const npdf_value *sf =
              npdf_value_array_get((npdf_value *)funcs, (size_t)i);
          f->subs[i] = npdf_function_parse(doc, sf);
        }
      }
    }
    double bbuf[64];
    int bc;
    const npdf_value *bnd = npdf_value_dict_get_const(dict, "Bounds");
    if (read_doubles(bnd, bbuf, 64, &bc) && bc == f->n_subs - 1) {
      f->n_bounds = bc;
      f->bounds = (double *)malloc((size_t)bc * sizeof(double));
      if (f->bounds)
        for (int i = 0; i < bc; ++i) f->bounds[i] = bbuf[i];
    }
    double ebuf[64];
    int ec;
    const npdf_value *enc = npdf_value_dict_get_const(dict, "Encode");
    if (read_doubles(enc, ebuf, 64, &ec) && ec == 2 * f->n_subs) {
      f->encode3 = (double *)malloc((size_t)ec * sizeof(double));
      if (f->encode3)
        for (int i = 0; i < ec; ++i) f->encode3[i] = ebuf[i];
    }
    if (f->n_in <= 0) f->n_in = 1;
    if (f->n_subs > 0 && f->subs[0]) f->n_out = f->subs[0]->n_out;
    if (f->n_subs <= 0 || !f->subs || !f->encode3 ||
        (f->n_subs > 1 && f->n_bounds != f->n_subs - 1)) goto parse_fail;
    for (int i = 0; i < f->n_subs; ++i)
      if (!f->subs[i] || f->subs[i]->n_out != f->n_out) goto parse_fail;
  } else if (type == 4) {
    if (v->kind == NPDF_VALUE_STREAM) {
      const uint8_t *d = NULL;
      size_t s = 0;
      npdf_decoded_stream ds;
      memset(&ds, 0, sizeof(ds));
      if (doc) {
        ds = npdf_document_decode_stream(doc, v, v->object_number, v->generation);
        if (ds.success) { d = ds.data; s = ds.size; }
      } else {
        d = npdf_value_stream_data(v);
        s = npdf_value_stream_size(v);
      }
      if (d && s > 0) {
        f->ps = (char *)malloc(s + 1);
        if (f->ps) {
          memcpy(f->ps, d, s);
          f->ps[s] = '\0';
          f->ps_len = s;
        }
      }
      if (doc) npdf_decoded_stream_destroy(&ds);
    }
    if (!f->ps) {
      npdf_function_destroy(f);
      npdf_value_destroy(&scratch);
      return NULL;
    }
    if (f->n_in <= 0) f->n_in = 1;
    if (f->n_out <= 0) f->n_out = 1;
  } else {
    npdf_function_destroy(f);
    npdf_value_destroy(&scratch);
    return NULL;
  }

  npdf_value_destroy(&scratch);
  return f;

parse_fail:
  npdf_function_destroy(f);
  npdf_value_destroy(&scratch);
  return NULL;
}

void npdf_function_destroy(npdf_function *fn) {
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

static uint32_t sample_bits(const uint8_t *data, size_t total_bits,
                            size_t bitpos, int bits, int *ok) {
  uint32_t val = 0;
  *ok = 0;
  if (!data || bits <= 0 || bits > 32 || bitpos > total_bits ||
      (size_t)bits > total_bits - bitpos) return 0;
  for (int i = 0; i < bits; ++i) {
    size_t bp = bitpos + (size_t)i;
    size_t byte = bp >> 3;
    int bit = (data[byte] >> (7 - (bp & 7))) & 1;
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
static double sampled_interp(const npdf_function *f, double *coords,
                             int out_comp) {
  int m = f->n_in;
  if (f->order == 3) {
    int combinations = 1 << (2 * m); /* four taps per dimension */
    double acc = 0.0;
    for (int c = 0; c < combinations; ++c) {
      double weight = 1.0;
      size_t idx = 0, stride = 1;
      for (int i = 0; i < m; ++i) {
        int base = (int)floor(coords[i]);
        double t = coords[i] - (double)base;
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
      int lo = (int)floor(coords[i]);
      if (lo < 0) lo = 0;
      if (lo > dim_size - 1) lo = dim_size - 1;
      int hi = lo + 1;
      if (hi > dim_size - 1) hi = dim_size - 1;
      int pick = (c >> i) & 1;
      int coord = pick ? hi : lo;
      double frac = coords[i] - (double)lo;
      weight *= pick ? frac : (1.0 - frac);
      idx += (size_t)coord * stride;
      stride *= (size_t)dim_size;
    }
    acc += weight * sampled_lookup(f, idx, out_comp);
  }
  return acc;
}

static void eval_type0(const npdf_function *f, const double *in, double *out) {
  double coords[8];
  int m = f->n_in < 8 ? f->n_in : 8;
  for (int i = 0; i < m; ++i) {
    double x = in[i];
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
    out[j] = clamp_range(f, j, v);
  }
}

static void eval_type2(const npdf_function *f, const double *in, double *out) {
  double x = in[0];
  if (f->domain) {
    if (x < f->domain[0]) x = f->domain[0];
    if (x > f->domain[1]) x = f->domain[1];
  }
  for (int j = 0; j < f->n_out; ++j) {
    double c0 = f->c0 ? f->c0[j < f->n_out && f->c0 ? j : 0] : 0.0;
    double c1 = f->c1 ? f->c1[j < f->n_out && f->c1 ? j : 0] : 1.0;
    double v = c0 + (c1 - c0) * pow(x, f->n_exp);
    out[j] = clamp_range(f, j, v);
  }
}

static void eval_type3(const npdf_function *f, const double *in, double *out) {
  double x = in[0];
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
  double *s;
  int top;
  int cap;
} ps_stack;

static void ps_push(ps_stack *st, double v) {
  if (st->top >= st->cap) {
    int nc = st->cap ? st->cap * 2 : 16;
    double *ns = (double *)realloc(st->s, (size_t)nc * sizeof(double));
    if (!ns) return;
    st->s = ns;
    st->cap = nc;
  }
  st->s[st->top++] = v;
}
static double ps_pop(ps_stack *st) {
  if (st->top <= 0) return 0.0;
  return st->s[--st->top];
}

/* Tokenize the PS program into an array. Tokens: numbers, names (incl.
 * operators), '{', '}', 'true', 'false', procedure bodies captured as a
 * single token holding the substring between matching braces. */
typedef struct {
  char *text; /* borrowed from f->ps */
  int len;
  int is_num;
  double num;
  int is_proc; /* text points at body between { } (exclusive) */
} ps_token;

static int ps_tokenize(const char *src, size_t src_len, ps_token *toks, int max) {
  int n = 0;
  const char *p = src;
  const char *end_src = src + src_len;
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
      toks[n].text = (char *)(p + 1);
      toks[n].len = (int)(q - p - 1);
      toks[n].is_proc = 1;
      toks[n].is_num = 0;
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
    memcpy(buf, start, len);
    buf[len] = '\0';
    ps_token *t = &toks[n];
    char *end = NULL;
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
static int ps_eval_block(const ps_token *toks, int count, int start,
                         ps_stack *st, int depth);

static int ps_eval_block(const ps_token *toks, int count, int start,
                          ps_stack *st, int depth) {
  if (depth > 32) return count;
  int i = start;
  ps_token tmp[256];
  int proc_true = -1, proc_false = -1;
  while (i < count) {
    const ps_token *t = &toks[i];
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
    if (len == 2 && memcmp(name, "if", 2) == 0) {
      int cond = (int)ps_pop(st);
      if (cond != 0 && proc_false >= 0) {
        ps_token body = toks[proc_false];
        int nc = 0;
        if (body.len > 0) nc = ps_tokenize(body.text, (size_t)body.len, tmp, 256);
        ps_eval_block(tmp, nc, 0, st, depth + 1);
      }
      proc_true = proc_false = -1;
      i++;
      continue;
    }
    if (len == 6 && memcmp(name, "ifelse", 6) == 0) {
      int cond = (int)ps_pop(st);
      int chosen = cond != 0 ? proc_true : proc_false;
      if (chosen >= 0) {
        ps_token body = toks[chosen];
        int nc = body.len > 0
                     ? ps_tokenize(body.text, (size_t)body.len, tmp, 256) : 0;
        ps_eval_block(tmp, nc, 0, st, depth + 1);
      }
      proc_true = proc_false = -1;
      i++;
      continue;
    }
    /* arithmetic / logic operators */
    if (len == 3 && memcmp(name, "add", 3) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a + b);
    } else if (len == 3 && memcmp(name, "sub", 3) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a - b);
    } else if (len == 3 && memcmp(name, "mul", 3) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a * b);
    } else if (len == 3 && memcmp(name, "div", 3) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, b != 0 ? a / b : 0.0);
    } else if (len == 4 && memcmp(name, "idiv", 4) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, b != 0 ? (double)((int64_t)a / (int64_t)b) : 0.0);
    } else if (len == 3 && memcmp(name, "mod", 3) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, b != 0 ? (double)((int64_t)a % (int64_t)b) : 0.0);
    } else if (len == 3 && memcmp(name, "neg", 3) == 0) {
      ps_push(st, -ps_pop(st));
    } else if (len == 3 && memcmp(name, "abs", 3) == 0) {
      double a = ps_pop(st);
      ps_push(st, a < 0 ? -a : a);
    } else if (len == 3 && memcmp(name, "exp", 3) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, pow(a, b));
    } else if (len == 4 && memcmp(name, "sqrt", 4) == 0) {
      double a = ps_pop(st);
      ps_push(st, a >= 0 ? sqrt(a) : 0.0);
    } else if (len == 3 && memcmp(name, "sin", 3) == 0) {
      ps_push(st, sin(ps_pop(st) * (3.14159265358979323846 / 180.0)));
    } else if (len == 3 && memcmp(name, "cos", 3) == 0) {
      ps_push(st, cos(ps_pop(st) * (3.14159265358979323846 / 180.0)));
    } else if (len == 4 && memcmp(name, "atan", 4) == 0) {
      double x = ps_pop(st);
      double y = ps_pop(st);
      double a = atan2(y, x) * (180.0 / 3.14159265358979323846);
      ps_push(st, a < 0.0 ? a + 360.0 : a);
    } else if (len == 2 && memcmp(name, "ln", 2) == 0) {
      double a = ps_pop(st);
      ps_push(st, a > 0 ? log(a) : 0.0);
    } else if (len == 3 && memcmp(name, "log", 3) == 0) {
      double a = ps_pop(st);
      ps_push(st, a > 0 ? log10(a) : 0.0);
    } else if (len == 5 && memcmp(name, "floor", 5) == 0) {
      ps_push(st, floor(ps_pop(st)));
    } else if (len == 7 && memcmp(name, "ceiling", 7) == 0) {
      ps_push(st, ceil(ps_pop(st)));
    } else if (len == 9 && memcmp(name, "truncate", 9) == 0) {
      double a = ps_pop(st);
      ps_push(st, (double)(int64_t)a);
    } else if (len == 5 && memcmp(name, "round", 5) == 0) {
      double a = ps_pop(st);
      ps_push(st, floor(a + 0.5));
    } else if (len == 3 && memcmp(name, "cvi", 3) == 0) {
      ps_push(st, (double)(int64_t)ps_pop(st));
    } else if (len == 3 && memcmp(name, "cvr", 3) == 0) {
      ps_push(st, ps_pop(st));
    } else if (len == 8 && memcmp(name, "bitshift", 8) == 0) {
      int shift = (int)ps_pop(st);
      int32_t value = (int32_t)ps_pop(st);
      if (shift >= 0 && shift < 32) value = (int32_t)((uint32_t)value << shift);
      else if (shift < 0 && shift > -32) value >>= -shift;
      else value = 0;
      ps_push(st, (double)value);
    } else if (len == 3 && memcmp(name, "and", 3) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, ((int64_t)a && (int64_t)b) ? 1.0 : 0.0);
    } else if (len == 2 && memcmp(name, "or", 2) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, ((int64_t)a || (int64_t)b) ? 1.0 : 0.0);
    } else if (len == 3 && memcmp(name, "xor", 3) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, (((int64_t)a != 0) ^ ((int64_t)b != 0)) ? 1.0 : 0.0);
    } else if (len == 3 && memcmp(name, "not", 3) == 0) {
      ps_push(st, ps_pop(st) == 0 ? 1.0 : 0.0);
    } else if (len == 2 && memcmp(name, "eq", 2) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a == b ? 1.0 : 0.0);
    } else if (len == 2 && memcmp(name, "ne", 2) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a != b ? 1.0 : 0.0);
    } else if (len == 2 && memcmp(name, "gt", 2) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a > b ? 1.0 : 0.0);
    } else if (len == 2 && memcmp(name, "lt", 2) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a < b ? 1.0 : 0.0);
    } else if (len == 2 && memcmp(name, "ge", 2) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a >= b ? 1.0 : 0.0);
    } else if (len == 2 && memcmp(name, "le", 2) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, a <= b ? 1.0 : 0.0);
    } else if (len == 3 && memcmp(name, "dup", 3) == 0) {
      double a = ps_pop(st);
      ps_push(st, a);
      ps_push(st, a);
    } else if (len == 4 && memcmp(name, "exch", 4) == 0) {
      double b = ps_pop(st), a = ps_pop(st);
      ps_push(st, b);
      ps_push(st, a);
    } else if (len == 3 && memcmp(name, "pop", 3) == 0) {
      ps_pop(st);
    } else if (len == 4 && memcmp(name, "copy", 4) == 0) {
      int n = (int)ps_pop(st);
      if (n > 0 && n <= st->top) {
        for (int k = 0; k < n; ++k) ps_push(st, st->s[st->top - n + k]);
      }
    } else if (len == 5 && memcmp(name, "index", 5) == 0) {
      int n = (int)ps_pop(st);
      if (n >= 0 && n < st->top) ps_push(st, st->s[st->top - 1 - n]);
    } else if (len == 4 && memcmp(name, "roll", 4) == 0) {
      int j = (int)ps_pop(st);
      int n = (int)ps_pop(st);
      if (n > 1 && j != 0 && st->top >= n) {
        j = ((j % n) + n) % n;
        for (int r = 0; r < j; ++r) {
          double t = st->s[st->top - 1];
          for (int k = n - 1; k > 0; --k)
            st->s[st->top - 1 - k] = st->s[st->top - 1 - k + 1];
          st->s[st->top - n] = t;
        }
      }
    } else if (len == 4 && memcmp(name, "true", 4) == 0) {
      ps_push(st, 1.0);
    } else if (len == 5 && memcmp(name, "false", 5) == 0) {
      ps_push(st, 0.0);
    } else {
      /* unknown operator: ignore */
    }
    i++;
  }
  return count;
}

static void eval_type4(const npdf_function *f, const double *in, double *out) {
  ps_token toks[512];
  int n = ps_tokenize(f->ps, f->ps_len, toks, 512);
  ps_stack st;
  st.s = NULL;
  st.top = 0;
  st.cap = 0;
  for (int i = 0; i < f->n_in; ++i) {
    double v = in[i];
    if (f->domain) {
      if (v < f->domain[2 * i]) v = f->domain[2 * i];
      if (v > f->domain[2 * i + 1]) v = f->domain[2 * i + 1];
    }
    ps_push(&st, v);
  }
  if (n == 1 && toks[0].is_proc) {
    ps_token body[512];
    int bn = ps_tokenize(toks[0].text, (size_t)toks[0].len, body, 512);
    ps_eval_block(body, bn, 0, &st, 0);
  } else {
    ps_eval_block(toks, n, 0, &st, 0);
  }
  for (int j = 0; j < f->n_out; ++j) {
    int base = st.top >= f->n_out ? st.top - f->n_out : 0;
    double v = (base + j < st.top) ? st.s[base + j]
                                   : (st.top > 0 ? st.s[st.top - 1] : 0.0);
    out[j] = clamp_range(f, j, v);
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
