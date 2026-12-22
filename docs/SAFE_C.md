# Building the pure-C nanopdf library with Safe-C

The pure-C library (`NANOPDF_PURE_C=ON`, sources under `npdf/`) compiles with
Safe C `safecc`. Safe C is clang with compile-time
bounds, nullability and ownership checks plus runtime bounds checks. The same
sources still build as plain C11 with any normal compiler: the annotations
expand to nothing there (see `npdf/internal/npdf-safec.h`).

Scope: the C library, its C tests, `examples/npdf-extract-text`, and
`npdf/wasm/npdf-wasm-api.c`. The C++ core and the `src/c/*.cc` bridge are not
part of it.

Tested toolchain: Safe C 0.5.25 (clang 24), Linux x86_64.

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
`cmake/npdf-pure.cmake` adds `-O2` for the library itself (except in `Debug`).
Bounds checks still trap at `-O2`.

In Safe-C mode, `cmake/npdf-pure.cmake` adds
`-Wno-c23-extensions -Wno-nullability-extension`. Without them, `-Wpedantic`
reports every Safe-C keyword (`_Owned`, `_Nullable`, `[[...]]` annotations) as
a language extension: thousands of warnings that say nothing about safety. No
other diagnostics are suppressed.

## Owned vs vendored sources

`cmake/npdf-sources.cmake` splits each source list into `*_OWNED` and
`*_VENDORED`. `safecc` always enforces Safe C and there is no usable per-file
opt-out, so vendored third-party code is compiled by `NPDF_HOST_C_COMPILER`
into the `npdf-vendored-objects` object library.

| Vendored (host cc) | Why |
| --- | --- |
| `ncrypto/src/nc_aes.c`, `nc_hash.c` | third-party-style crypto, not ported |
| `src/third_party/miniz.c` | third-party |
| `src/third_party/ttf_parse.c`, `rasterize.c` | third-party |
| `npdf/internal/npdf-codec.c`, `npdf-jbig2.c` | pending port: PDFium-derived JBIG2 decoder in plain C, shared with the C API (`src/c/nanopdf_jbig2.c` builds it under `nanopdf_*` names). Owned code reaches it through the legacy-pragma declaration in `npdf-jbig2-api.h` and an `__unsafe` ownership wrapper in `npdf-document.c` |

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
- Do not put `__counted_by` on struct fields inside a `safe_c legacy` header:
  Safe C 0.5.25 can abort in CIR code generation (`getOrCreateOpaqueRValueMapping`
  assertion). Seen with stb_truetype's `stbtt__buf::data`; local bug draft in
  `issues/safe-c/001-*` (untracked).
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
