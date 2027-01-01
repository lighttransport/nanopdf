# Building the pure-C nanopdf library with Safe-C

The pure-C library (`NANOPDF_PURE_C=ON`, sources under `npdf/`) compiles with
Safe C `safecc`. Safe C is clang with compile-time
bounds, nullability and ownership checks plus runtime bounds checks. The same
sources still build as plain C11 with any normal compiler: the annotations
expand to nothing there (see `npdf/internal/npdf-safec.h`).

Scope: the C library, its C tests, `examples/npdf-extract-text`, and
`npdf/wasm/npdf-wasm-api.c`. The C++ core and the `src/c/*.cc` bridge are not
part of it.

Tested toolchain: Safe C 0.5.26 (clang 24), Linux x86_64.

## Build

```bash
# Safe-C build (owned code via safecc, vendored code via the host compiler)
cmake -S . -B build-safe-c -DNANOPDF_PURE_C=ON -DNANOPDF_BUILD_TESTS=ON \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/safe-c.cmake \
  -DNANOPDF_SAFE_C_TOOLCHAIN=/path/to/safe-c-linux-x86_64 \
  -DNPDF_HOST_C_COMPILER=/usr/bin/cc
cmake --build build-safe-c -j
ctest --test-dir build-safe-c --output-on-failure

# Normal C11 build (must stay green as well)
cmake -S . -B build-pure -DNANOPDF_PURE_C=ON -DNANOPDF_BUILD_TESTS=ON
cmake --build build-pure -j
ctest --test-dir build-pure --output-on-failure
```

A clean Safe-C build takes a few seconds and produces no errors and no
warnings. The tests run slower than in the normal build because Safe-C's
runtime bounds checks stay on.

Without a `CMAKE_BUILD_TYPE`, pure-C builds default to `RelWithDebInfo`. CMake
does not know safecc and leaves its per-build-type flags empty, so
`cmake/nanopdf-c.cmake` adds `-O2` for the library itself (except in `Debug`).
Bounds checks still trap at `-O2`.

In Safe-C mode, `cmake/nanopdf-c.cmake` adds
`-Wno-c23-extensions -Wno-nullability-extension`. Without them, `-Wpedantic`
reports every Safe-C keyword (`_Owned`, `_Nullable`, `[[...]]` annotations) as
a language extension: thousands of warnings that say nothing about safety. No
other diagnostics are suppressed.

## Owned vs vendored sources

`npdf/sources.txt` is the source manifest shared by CMake and Meson, split by
`cmake/npdf-sources.cmake` into owned and vendored source groups (`*_OWNED` and
`*_VENDORED`). `safecc` always enforces Safe C and there is no usable per-file
opt-out, so vendored third-party code is compiled by `NPDF_HOST_C_COMPILER`
into the `npdf-vendored-objects` object library.

| Vendored (host cc) | Why |
| --- | --- |
| `third_party/npdf/miniz.c` | third-party |
| `third_party/npdf/ttf_parse.c`, `third_party/npdf/rasterize.c` | third-party |

`ncrypto/src/nc_aes.c` and `nc_hash.c` are Safe-C-owned; their public headers
include `ncrypto/nc_safec.h`, which turns the annotations into no-ops for plain
C11/C++ builds. The signing/certificate crypto TUs (`nc_rsa.c`, `nc_cms.c`, …)
are still built as plain C by `npdf_add_plain_c_library` in Safe-C builds.

Everything else under `npdf/` compiles with safecc, including
`npdf-truetype.c` (the stb_truetype instantiation), the npdf code that calls
stb_truetype and the JPEG decoder (`npdf-jpeg.c`, an owned port of
stb_image's algorithms; stb_image is no longer part of the pure-C library). Vendored headers that owned code includes
are wrapped in `#pragma clang safe_c legacy` (guarded by `#ifdef __SAFE_C__`).

## Annotation conventions

- **Bounds:** buffer+length parameters and fields use
  `__counted_by(n)` / `__sized_by(n)` (`_or_null` when optional). C strings
  are `__null_terminated`. Functions that return an allocated buffer give its
  length through an out-parameter named in the return type, e.g.
  `uint8_t *_Owned _Nullable __counted_by_or_null(*out_size) f(..., size_t *out_size)`
  (see `npdf_ccitt_decode`, `npdf_dct_decode_reduced_counted`).
- **Nullability:** optional pointers are `_Nullable`.
- **Ownership:** heap buffers are `_Owned`. Hand one over with `_Take(x)`,
  which also nulls the source in the plain-C fallback. Destroy functions
  consume their argument (`_Owned` param) or clear it (`_Empties`).
- **Views:** to index a buffer that Safe C cannot size, create a counted view
  with `NPDF_VIEW(T, p, n)`, `npdf_bytes_view(p, n)` or
  `npdf_mut_bytes_view(p, n)`. These are the only audited "forge" points.
- **Prefer counted fields to views:** when a struct owns an array with a
  capacity field, declare the capacity first and the pointer as
  `T *_Owned _Nullable __counted_by_or_null(cap) items;` (see
  `npdf-document-impl.h`, `npdf_subpath`/`npdf_path` in render). Then code
  indexes `s->items[i]` directly, fully checked, after an `if (!s->items)`
  test. Growing it: allocate a new local, copy or move the elements, free the
  old one with `free(_Take(...))`, then assign the count and the pointer
  together (no other statements between them). Two arrays may share one
  count if both are assigned right after it.
- **Borrowed buffers in structs:** a field that borrows a buffer (e.g.
  `npdf_fb.pixels`) cannot be a plain counted pointer. Use `_Unchecked
  __counted_by_or_null(size)` and read it through a helper whose body is
  `__unsafe { return s->field; }`. Bounds checks still fire on the returned
  view; only the lifetime of the borrow is unchecked.
- **`_Unchecked` + `__unsafe`:** used only inside audited internals (raw
  parsers such as Type1/CFF/PS tokenizer), never at API boundaries. safecc
  rejects unneeded `__unsafe` (`-Wunused-unsafe`), so the remaining marks are
  load-bearing.

## Safe-C rules that shape the code

- `__unsafe` does not lift bounds checks: indexing needs a counted view or an
  `_Unchecked` *local*. An `_Unchecked` parameter may not be subscripted with a
  variable index; copy it into a local first.
- A count and its pointer must be assigned next to each other with no side
  effects (including function calls) in between. Compute views into locals
  first, assign the count, then the pointer.
- An owner may not flow through `?:`; use `if`/`else`.
- Taking the address of a count variable (`&len` for a counted out-param) is
  rejected. Use the counted-return pattern above instead.
- Pointer-holding mutable globals are forbidden (the WASM API keeps state in a
  `_Thread_local` record of numbers and raw pointers behind accessors).
- Passing `&local_ptr` to a `T **` out-param is rejected ("incompatible nested
  pointer type"). Use a one-element array slot (`T *slot[1]`) or a
  `T *_Unchecked *` parameter. Declare the slot `_Nullable` if it can still
  hold NULL when read: reading NULL out of a non-null slot traps at run time.
- `__counted_by` on struct fields inside a `safe_c legacy` header works in
  Safe C 0.5.26 (upstream fixes for the CIRGen assertion and last-function
  header checks; see `issues/safe-c/README.md`). Annotate them like any other
  struct field.
- Self-recursive checked functions degrade their own return summary to
  "borrow"; mark them `__unsafe` or break the cycle.
- Grow arrays of structs that contain pointers with calloc + copy + free, not
  `realloc`.
- A zero-length counted pointer that is converted to a single or `_Unchecked`
  pointer traps at run time ("Pointer above bounds while casting"), even when
  nothing is read. Empty passwords, empty filter output, empty text and empty
  streams all hit this. Check the size first and use `NULL` for empty data, or
  use `__unsafe_null_terminated_to_indexable` for NUL-terminated buffers (the
  NUL is then inside the bounds).
- A function defined in a host-compiled (vendored) TU must be declared to
  checked code under `#pragma clang safe_c legacy`, or the link fails on
  `__safec_type_differs...` symbols. Owned callers then need an `__unsafe`
  wrapper that states the ownership of what it returns.

## Adding code

1. Include `npdf-safec.h` in any owned header or source that uses annotations.
2. Build both `build-safe-c` and `build-pure` and keep both at zero
   errors, zero safecc warnings, and all tests passing.
3. New third-party code goes in a `*_VENDORED` list. Do not add `__unsafe` to
   make it compile.
4. New input-facing code (decoders, parsers) needs a fuzz harness and seeds;
   the replay ctests run them under Safe-C's runtime checks. See
   [FUZZING.md](FUZZING.md).

## Iterative traversals, bounded stack, and OOM paths

Untrusted PDFs can contain deeply nested arrays, dictionaries, page trees,
layer orders, and structure trees. All unbounded recursive walks in the pure-C
library have been replaced with explicit heap worklists or fixed-size frame
stacks (`npdf/internal/npdf-worklist.h`):

- `npdf_value_copy`/`npdf_value_destroy` walk the value tree with a heap
  worklist, so programmatically built values and parsed objects do not consume
  C stack proportional to depth.
- The object parser keeps open containers in a heap frame stack capped at
  `NPDF_MAX_PARSE_DEPTH`; exceeding the limit fails cleanly instead of
  recursing.
- Page/content/name/number trees, form fields, XFDF values, form
  serialization, page-tree repair/recounting and bookmark walks, attachments,
  structure elements and structure lookup trees, layer order/visibility
  expressions, PDF/A checks and color spaces, shrinker references, security
  string trees, redaction polygons and line clipping, and content filters use
  the same worklist pattern with node/depth caps.
- Color-space resolution and Type 1 subroutine calls are iterative (fixed-size
  explicit frames) rather than recursive.
- PDF function parsing queues type 3 children and finalize tasks on a heap
  worklist (depth cap 8, total budget 4096), and structural comparison runs on
  heap comparison frames (depth cap 64).
- JBIG2 arithmetic integer decoding and cmap `usecmap` handling are loops /
  bounded single substitutions. The remaining recursive helpers all have
  explicit small depth caps: Type 1 charstring trimming subroutine walk (10),
  PostScript type-4 function block evaluation (32), redaction form resource
  scan (28), FDF field collection (64), and SFNT composite glyph outlines (8).

Large per-call structures previously allocated on the C stack were moved to
the heap or eliminated: the page renderer and tile renderers, annotation
appearance font tables, fallback font paths, log buffers, writer formatting
buffers, CFF string renumbering tables, CFF FD lookup tables, the page copier
state, PDF/A graphics-state stacks, SFNT cmap pair buffers, text query buffers,
mesh shading grids, and PostScript/type-4 function token buffers. Checked
functions in the core and codec modules stay below a 4 KB stack frame (a
`-Wframe-larger-than=4096` build reports no remaining warnings in the audited
modules). The `nanopdf_c11_hardening` test exercises a 10,000-level
value tree, a 100,000-entry wide array (copy and destroy), parser depth limits
at the boundary, malformed nesting, a 100-level nested Indexed color-space chain, 100-level
stitching-function nesting, a malformed type 3 range/output mismatch, and
custom allocator tracking (with realloc accounting) and allocation-failure
injection through JPEG, CCITT, JBIG2, and JPX decode paths. The certify test
also exercises structural comparison over a 60-level nested catalog value.
Value copy/destroy worklists are not
artificially depth-capped and grow with overflow checks, so large flat
containers are handled iteratively as well.

Allocation failures are checked and release partially built state before
returning an error. Reallocation failures in the filter and codec layers free
the transferred buffer rather than leaking it.

## Freestanding boundaries

The image codecs (`npdf-jpeg.c`, `npdf-ccitt.c`, `npdf-jbig2.c`,
`npdf-jpx.c`) use the pluggable `npdf_codec_allocator` from `npdf-codec.h` for
every allocation; none of them contains a direct libc
`malloc`/`calloc`/`realloc`/`free` call. `npdf_jpeg_decode_alloc` and
`npdf_ccitt_decode_alloc` accept a caller allocator, while the original
`npdf_jpeg_decode`/`npdf_ccitt_decode` entry points are libc-backed wrappers.
JBIG2's MMR path passes its context allocator into CCITT and frees the result
with the same allocator. `npdf-jpx.c`
was audited end to end: typed setters, scratch buffers, output reset, header
tables, tag trees and code-block coefficient buffers all allocate and free
through the supplied allocator (no libc `malloc`/`calloc`/`free` calls remain).
`npdf_codec_realloc` consumes its input on failure, so an embedder allocator
never leaks on OOM. `npdf-image.c` no longer includes `<stdio.h>` (its string
copies are bounded local loops) and `npdf-jpx.c` uses integer rounding instead
of `lrintf`, removing the `<stdio.h>` and `<math.h>` links from the pure
image-decode path. The generic codec module compiles with `-ffreestanding` when
the embedding environment supplies `npdf_codec_ctx`/`npdf_codec_allocator`; the
core object/parser modules still use a small libc surface (`malloc`/`free`,
string functions, `snprintf`) isolated in the decoder APIs.
