# LightVG — Portable 2D Vector Graphics Rasterizer

Pure-C99 software rasterizer for ARGB32 surfaces.

**Zero dependencies by default** — no libm, no stdio; the core also builds
freestanding and with Safe C. Feature-comparable to blend2d / thorvg for the
implemented subset.

## Features

- Path fill / stroke with non-zero and even-odd winding rules
- Cubic and quadratic Bezier flattening (de Casteljau subdivision)
- Anti-aliased lines (Xiaolin Wu) and coverage-based scanline AA
- Thick polylines with butt / round / miter / bevel caps and joins
- Dashed / dotted stroke patterns
- Linear and radial gradients (up to 16 color stops)
- Porter-Duff SRC_OVER and 8 additional blend modes (multiply, screen,
  overlay, darken, lighten, difference, exclusion, plus)
- Image blit / scale with bilinear and Lanczos filters; native-size draws
  use an exact copy fast path and a cached opacity hint
  (`lvg_surface_set_opaque`) to skip per-pixel resampling
- Layered compositing with dirty-region tracking (optional, `scene.h`)
- Damage-aware clear (`lvg_canvas_clear_dirty`) and non-temporal large fills
  for 2K/4K/5K surfaces (SSE2/AArch64; threshold-gated, portable fallback)

## Portability

### libm-free math
The rasterizer never calls libm. It uses the header-only `math.h`, which
provides libm-free replacements for `sqrtf / sinf / cosf / floorf / ceilf
/ roundf / fabsf` (and `double` variants for the Lanczos filter). Accuracy
is sufficient for sub-pixel rasterization (sqrt is near-IEEE; trig max error
~3e-6 in float).

Override any single routine with your own before the module is compiled:
```c
-DLVG_SQRTF=my_sqrt   -DLVG_SINF=my_sin   ...
```

Verification: `nm surface.c.o canvas.c.o` shows no undefined libm symbols
when PNG is disabled.

### Threading
With `LVG_HAVE_PTHREADS` (the default on non-Windows), a persistent strip
pool parallelises analytic-AA polygon fills and large image resampling across
disjoint row ranges.  Worker count defaults to `min(CPU_count, 16)` and can be
capped with the `LVG_RASTER_THREADS=N` environment variable.  Without pthreads
everything stays serial.

### Allocator
Surfaces are allocated by `lvg_surface_create/resize`. The rasterizer uses
stack buffers for small shapes and `calloc` for large ones; if that fails, the
shape is skipped or drawn a slower way.

- **Macro override** for surfaces (compile-time): `-DLVG_CALLOC=my_calloc
  -DLVG_FREE=my_free`
- **Your own pixels** (no surface allocation): describe them with a view and
  draw on that.
  ```c
  uint32_t pix[W * H];
  lvg_surface_view_t v = lvg_surface_wrap(pix, W * H, W, H, W);
  lvg_canvas_t cv = lvg_canvas_begin_view(&v);
  ```

### Safe C and freestanding builds
The core also compiles with [Safe C](https://github.com/safe-c-project/safe-c)
(`safecc`, tested with 0.5.32), which checks ownership, borrowing, NULL and
bounds. It uses no `__unsafe` and no other way around the checks. An index the
compiler cannot prove in bounds is checked when the program runs, and traps.

```sh
brew install safe-c-project/tap/safe-c
lightvg/tests/safe_c/build.sh out     # five objects in out/
lightvg/tests/safe_c/check.sh         # + no escapes, + needs only 5 functions
cmake -B build -DLVG_SAFE_C=ON        # + library lightvg_safe, + tests
```

It is compiled with `-ffreestanding -nostdinc` and needs only `calloc`, `free`,
`memcpy`, `memmove` and `memset` from the target.

| Checked | Not in the Safe C build, so **not checked** |
|---|---|
| `surface.c`, `canvas.c`, `dirty.c`, `layer.c`, `scene.c` | thread pool, NEON / SSE2 paths, AGG batching |
| | `surface_export.c` (PNG, JPEG, files) |
| | `backend_registry.c` and custom backends |

- Trusted, not checked: the declarations in `lightvg/freestanding/*.h`, and
  whatever implements those five functions.
- The pixels are the same as in the ordinary build (`tests/safe_c/run.sh`).
- It is slower: on an Apple M1, one thread, shapes take 1.5 to 4 times as long
  as with NEON. Images whose opacity is not recorded can take 11 times as long;
  see `lvg_surface_update_opacity()`.
- Code that uses `lightvg_safe` must be compiled with `LVG_HAVE_BACKENDS=0`,
  because `lvg_canvas_t` is smaller there. The CMake target does this.
- A NULL canvas is a compile error in Safe C code. Ordinary builds still ignore
  the call; ordinary code calling `lightvg_safe` must not pass NULL.

### Moving to this API
Safe C cannot express a canvas that stores a pointer to a surface, or a surface
that sometimes owns its pixels, so these changed for every build:

| Before | Now |
|---|---|
| `lvg_canvas_t cv; lvg_canvas_init(&cv, s);` | `lvg_canvas_t cv = lvg_canvas_begin(s);` |
| `lvg_surface_t t = lvg_surface_wrap(px, w, h, stride);` | `lvg_surface_view_t t = lvg_surface_wrap(px, count, w, h, stride);` |
| `lvg_canvas_draw_image(&cv, ..., img, ...)`, also `blit`, `blend`, PPM / PNG / JPEG | `lvg_surface_view_t v = lvg_surface_as_view(img);` and pass `&v` |
| `lvg_canvas_get_surface(&cv)` | `lvg_canvas_view(&cv)` |
| `lvg_canvas_get_surface_for_write(&cv)` | `lvg_canvas_prepare_write(&cv)`, then `cv.pixels` |
| `lvg_canvas_blend_mask8(&cv, x, y, mask, w, ...)` | `lvg_canvas_blend_mask8(&cv, x, y, mask, mask_size, w, ...)` |
| drawing an image records its opacity | `lvg_surface_update_opacity(img)` once, after filling it |
| `lvg_surface_create_ex`, `lvg_surface_destroy_ex` | `LVG_CALLOC`, `LVG_FREE` |
| `lvg_scene_add_layer(&sc, layer)`, caller frees | `lvg_scene_add_layer(&sc, &layer)`: the scene owns it; `lvg_scene_destroy(&sc)` |
| `lvg_scene_remove_layer(&sc, i)` | returns the layer, for you to destroy |

A canvas holds the pixel pointer: do not resize or destroy the surface while
drawing. Code that fills `lvg_surface_t` by hand must set `pixel_count`.

### Writer callbacks
Encoders are factored as stream-writers, so they have no stdio dependency:
```c
size_t my_write(void *ud, const void *buf, size_t n) { ... }
lvg_surface_write_ppm(surf, my_write, userdata);
lvg_surface_write_png(surf, my_write, userdata);         /* LVG_ENABLE_PNG  */
lvg_surface_write_jpeg(surf, my_write, userdata, 90);    /* LVG_ENABLE_JPEG */
```
JPEG `quality` is clamped to `[1, 100]` (75 ≈ web default, 90 ≈ visually
lossless). Alpha is discarded for JPEG.

The `lvg_surface_save_*` helpers (which take a file path) are thin stdio
wrappers and are compiled only when `LVG_NO_STDIO` is *not* defined.
`lvg_surface_save(surf, path)` dispatches on extension: `.png`, `.ppm`,
`.jpg`/`.jpeg` (JPEG uses default quality 90; call `lvg_surface_save_jpeg`
to control it).

### PNG / JPEG are opt-in
PNG and JPEG encoding both use the vendored `stb_image_write.h`, which
itself calls libm. Each format is compiled only when its flag is set:

| Flag                    | Enables                                         |
|-------------------------|-------------------------------------------------|
| (none, default)         | PPM only — libm-free, no extra deps             |
| `LVG_ENABLE_PNG`     | + `lvg_surface_write_png` / `lvg_surface_save_png` |
| `LVG_ENABLE_JPEG`    | + `lvg_surface_write_jpeg` / `lvg_surface_save_jpeg` |

Without any flag, the disabled writers return `-1` and the module stays
libm-free. PPM is always available and has no heavy dependencies.

## Files

```
lightvg/src/
  surface.c   — ARGB32 pixel buffer + PPM writer
  surface_export.c — PNG / JPEG writers, saving to files
  canvas.c    — path rasterizer, gradients, stroking, blending
  backend_registry.c — optional runtime backend registry used by canvas.c
  dirty.c     — dirty-rectangle tracking
  layer.c     — cached off-screen surfaces
  scene.c     — layered compositor (uses layer/dirty)

lightvg/include/lightvg/
  safec_compat.h — Safe C annotations; empty for other compilers
  types.h     — color, point, size, rect primitives
  math.h      — libm-free sqrtf/sinf/cosf/... (header-only)
  surface.h
  canvas.h
  canvas_backend.h
  dirty.h
  layer.h
  scene.h
  lightvg.h   — umbrella header
```

## Dependencies

| Component       | Default | With `LVG_ENABLE_PNG` |
|-----------------|---------|--------------------------|
| `types.h`    | none    | none                     |
| `math.h`     | none    | none                     |
| `canvas.c`      | none    | none                     |
| `surface.c`     | none    | none                     |
| `surface_export.c` | stdio | `stb_image_write.h`, libm (via stb) — also activated by `LVG_ENABLE_JPEG` |
| `scene.c`       | `layer.h`, `dirty.h`; drop this file if you only need the rasterizer |

## Minimal build (another project)

Copy `lightvg/src/` and `lightvg/include/lightvg/` into the target project.

```sh
cc -std=c99 -I./lightvg/include -c \
  lightvg/src/surface.c \
  lightvg/src/surface_export.c \
  lightvg/src/backend_registry.c \
  lightvg/src/canvas.c
# No -lm, no other dependencies.
```

## License

Apache-2.0 (same as lightui).
