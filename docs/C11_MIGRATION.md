# nanopdf C++ → Pure C11 Migration Roadmap

> Status: **in progress.** A pure-C11 core (`npdf/`) now implements Phase 2
> (object model, parser, xref, object resolution, stream decode, encryption)
> and the start of Phase 3 (content-stream tokenizer + text extraction),
> validated differentially against the C++ core on the full `data/` corpus.
> The C++17 core remains buildable behind the existing targets; `src/c/` (the
> public C API) is unchanged and green.

## Why

nanopdf's core (`src/`) is ~74K LOC of C++17 (heavy use of `std::string`, `std::vector`,
`std::map`, `std::unique_ptr`, polymorphic class hierarchies, and exceptions). The project
is already moving toward a dependency-light, pure-C posture:

- **`ncrypto/`** — a standalone **pure-C11** crypto + TLS 1.3 stack (13 modules, ~6.9K LOC,
  13/13 tests passing). It already replaces all OpenSSL usage for `pdfview` signing/verify.
- **`src/c/`** — a C API surface (`nanopdf_c.h` + friends) that today is a *thin wrapper*
  bridging into the C++ core (`*_bridge.cc`).

The goal is a single pure-C11 library (`npdf`) that supersedes the C++ core, with `ncrypto`
as its crypto provider and the existing C API as its public surface. C is chosen for maximal
embeddability (ABI stability, trivial FFI, no STL/exception runtime, easier WASM/MCU targets).

## Target end state

```
ncrypto/      pure-C11 crypto + TLS            (DONE)
npdf/         pure-C11 PDF core                (NEW — replaces src/ C++)
  npdf.h        public API (evolves from src/c/nanopdf_c.h)
  internal/     parser, object model, filters, fonts, render, writer
examples/     all consume npdf.h (C API) only
```

`src/` (C++) is removed at cutover; `src/c/*_bridge.cc` shims are deleted (no longer needed
once the implementation behind the C API is itself C).

## Guiding principles

- **Coexistence behind a flag.** Build option `NANOPDF_PURE_C` selects the C core; the C++
  core remains buildable until cutover so each phase can be validated against it.
- **C API is the contract.** Every phase keeps `src/c/` (the public C API) green. Examples
  and tests exercise only the C API, so the implementation can be swapped underneath.
- **Differential testing.** For each ported module, run the C and C++ implementations over
  the same corpus and diff outputs (parse trees, decoded streams, extracted text, rendered
  pixels) until byte/pixel parity. Reuse the existing corpus + visual-regression harnesses.
- **Memory model.** Replace RAII with explicit ownership: arena allocators for parse-scoped
  data, intrusive refcounts for shared/cached objects (mirrors the C++ object cache), and a
  consistent `npdf_status` return-code discipline replacing exceptions.

## Phases

### Phase 0 — Freeze & gate the public surface
- Make `src/c/` the **only** supported public interface. Add deprecation notices to C++
  headers (`src/*.hh`); document that direct C++ use is unsupported going forward.
- Migrate every example (`pdfdump`, `pdfsign`, `rasterize`, `pdfview`, `img2pdf`) to consume
  the C API instead of C++ types. This proves the C API is feature-complete enough to be the
  contract.
- Add a CI job that compiles a C11 conformance canary (`-std=c11 -Wall -Wextra -pedantic`).
- **Exit:** all examples build against `libnanopdf-c` only; no example includes a `src/*.hh`.

### Phase 1 — Foundation primitives (pure C11)
Port leaf utilities with no PDF semantics:
- byte/stream readers (`stream-reader.hh`), logging (`nanopdf-log.hh`),
- miniz / FlateDecode glue, and the simple filters: `ascii85`, `asciihex`, `runlength`,
  `lzw`, PNG predictors.
- Delete C++ crypto (`crypto.cc`, `crypto-pk.cc`) — route everything through `ncrypto` `nc_*`.
- **Exit:** filter unit tests pass against the C implementations; crypto unit tests run on
  `ncrypto` only.

### Phase 2 — Object model & parser
The highest-risk, highest-value phase.
- Re-implement the polymorphic `Value` as a tagged union (`npdf_value` with a `kind` enum).
- Port the lexer/parser, xref tables (classic + xref streams), object-stream resolution, and
  the `Pdf` document container (caches, trailer, catalog) with arena + refcount memory.
- Replace `std::map`/`std::vector` caches with explicit hash maps / dynamic arrays.
- **Exit:** corpus parse-rate and Arlington-validation results match the C++ core on the full
  corpus (CC-MAIN, UNSAFE-DOCS, SafeDocs) with zero crashes under ASan/UBSan.

**Status: implemented** in `npdf/internal/npdf-{object,parser,imap,xref→document}` plus the
standard security handler (`npdf-security.c`, RC4/AES-128/AES-256, empty-password auth).
`nanopdf-c` builds as a pure-C11 library (no C++ linkage; AES/SHA from `ncrypto`). The
`nanopdf_differential` test loads every `data/*.pdf` with both cores and asserts equal page
counts + first-page dimensions; 13/16 corpus PDFs compare exactly, the rest are encrypted
documents the C core parses structurally. ASan/UBSan clean.

### Phase 3 — Content streams, text & fonts
- Content-stream tokenizer, `TextState` machine, CMap / Type0 / Type3 handling.
- Font loading: `cff-parser`, `type1-parser`, stb_truetype (already C), font substitution.
- Text layout & table extraction.
- **Exit:** text-extraction integration suite matches C++ output on the test corpus.

**Status: started.** `npdf-content.c` tokenizes content streams; `npdf-text.c` extracts text
through ToUnicode CMaps / WinAnsi with TJ word spacing, line breaks and Form-XObject (`Do`)
traversal, plus position-aware text runs (`npdf_page_extract_text_runs`). The
`nanopdf_text_differential` test compares normalized (alphanumeric-only) text against the
C++ core: utofu/optalix/dcsdd pages reach 0.97–1.0 similarity.

## Document model (beyond parse)

The pure-C11 core also implements the document-level structure used by the C API:

- page tree (`npdf_document_page_count/get_page/get_pages`, destination → page index)
- per-page text extraction (`npdf_document_extract_page_text`)
- outlines / bookmarks (`npdf_document_outline_count/get_outline`)
- named destinations, page labels, page annotations, `/Info` access

The `nanopdf_differential` test asserts page count, first-page size, outline count,
page-label count and annotation totals all match the C++ core on `data/*.pdf`;
`scripts/check-c11-parity.sh` (target `c11-parity`) is the standing gate.

### Phase 4 — Images & rendering
- Image XObjects, color-space transforms, decode arrays/masks.
- Decoders: DCT (stb_image, C), CCITT, JBIG2 (currently C++ ported from PDFium — assess a C
  port vs. keeping an isolated C++ TU behind the flag), JPX.
- Rendering: the **LightVG** backend is already C (`src/third_party/lightvg`); wire it to the
  C core. ThorVG / Blend2D are C++ libraries — keep them as optional C++ shims or drop them
  from the pure-C build.
- **Exit:** visual-regression (LightVG) parity within the existing ink-ratio thresholds.

**Status: image decode started.** The stream filter set is complete:
`FlateDecode`, `ASCII85`, `ASCIIHex`, `LZW`, `RunLength`, `CCITTFaxDecode`
(Group 3/4, `npdf-ccitt`, byte-identical to the reference) and `DCTDecode`
(`npdf-dct` via stb_image, byte-identical to the C API decoder). Image XObject
extraction (`npdf-image`) resolves images recursively through Form XObjects,
applies `/Decode` and converts DeviceGray/RGB/CMYK + Indexed to 8-bit RGB
(verified pixel-exact on dcsdd DCT figures).

**Rendering: substantially complete.** `npdf-render` interprets content
streams and rasterizes vector graphics: m/l/c/h/re paths (Bézier flattening
via De Casteljau), f/f* fills (scanline, nonzero + even-odd winding),
S/s strokes, composite B/b/B*/b* (fill+stroke), W/W* clips with q/Q
save/restore, cm transforms, q/Q state stack, image XObjects and
Form-XObject recursion into an 8-bit RGB framebuffer.

- **W1 (vector geometry): done.** verified via nonzero-vs-even-odd winding
  (pentagon fills), clip W/W* with q/Q save/restore, composite paths.
- **W2 (color fidelity) + W0.3 (foundations): done.** `npdf-color.c` +
  `npdf-function.c` resolve PDF color spaces (DeviceGray/RGB/CMYK, CalGray,
  CalRGB, Lab, Indexed, Separation, DeviceN, ICCBased) and convert to sRGB;
  wired in via gstate fill/stroke `npdf_color_space` and the
  `g/G/rg/RG/k/K/cs/CS/sc/SC/scn/SCN` operators (named color spaces via the
  resource `ColorSpace` dict or standard names; inline-array `cs` is not
  supported — the content tokenizer drops names/dicts inside arrays).
  CMYK→RGB, Indexed lookups, CalGray/CalRGB/Lab all verified by render +
  unit tests (parser dict keys carry no leading slash).
- **W3 (image fidelity): done.** `npdf_render_draw_image` routes every color
  space (name or array) through `npdf_color_resolve` + `npdf_color_to_rgb`;
  supports `/Decode`, `/ImageMask` (1-bit stencil in current fill color),
  `/Mask` color-key, `/SMask` 8-bit alpha composite, bit depths 1–16
  (MSB-first via `npdf_image_sample`), and channel inference from data size
  for /Indexed/ICCBased/CIE images with no explicit `ColorSpace`. Verified on
  synthetic PDFs: DeviceCMYK(red), Indexed(red+green), Decode inversion
  (cyan/magenta/yellow/black), ImageMask(black), /Mask(holes), /SMask(alpha).

Renders checkerboard.pdf as a true checkerboard (50% dark), dcsdd's DCT
figures, and all 16 corpus PDFs without crashing. `npdf-extract-text
--render` writes pages to PPM. `nanopdf_c11_core_smoke` (29 checks) passes.
The format-selectable render API can also emit Canvas-ready RGBA directly;
the browser demo uses the compact `nanopdf-c.wasm` module as its default
raster backend, avoiding the former full-frame RGB-to-RGBA allocation and
conversion. Its ownership-taking load entry point also removes the second PDF
input copy inside the C11 module. Scan conversion is bounded to each path,
reuses row scratch storage, and allocates clipping masks lazily, reducing work
and peak memory for pages containing many small vector paths.

**Text glyph rendering:** resolves embedded **TrueType** (`/FontFile2` via
stb_truetype) and **CFF/Type1C** (`/FontFile3`, wrapped via `npdf-cff`), and
rasterizes text operators (BT/ET, Tf, Td/TD/Tm, Tj/TJ) — verified by a
writer→render round-trip with the repo Tinos font. Raw **Type1** (`/FontFile`)
PostScript fonts are decrypted, decoded and rasterized by `npdf-type1`; PDF
`/Encoding /Differences`, decimal `FontMatrix`, `lenIV=-1`, subroutines and
flex OtherSubrs are supported. Per-render font and glyph caches retain decoded
programs across `Tf` switches. This path is covered by `data/dcsdd.pdf`, whose
first page embeds custom-encoded LinLibertine/LinBiolinum Type1 programs.
Composite CJK **Type0/CIDFontType2** fonts resolve through indirect
`DescendantFonts`, load the descendant `/FontFile2`, consume two-byte
Identity-H character codes, and apply either `/CIDToGIDMap /Identity` or a
decoded CID-to-GID stream. Native and WASM regressions use the embedded
MS-PGothic/HGGothicE subsets in
`data/7392(ライトトランスポートエンタテインメント様).pdf`.
**Remaining for Phase 4:** transparency groups/blend modes (W5), shading
patterns (W6), JBIG2/JPX (no corpus data), and the visual-regression parity
gate (W7).


JBIG2/JPX: no JBIG2/JPX streams exist in the corpus and no encoder is
available to generate test data, so a port would be unverifiable; deferred
until test data exists.

### Phase 5 — Writer & higher-level features
- `pdf-writer` (creation + incremental updates), `PageBuilder`, forms (fill / FDF), the full
  annotation hierarchy, document structure / outlines, and signatures (on `ncrypto` CMS /
  RFC 3161 / PKCS#12).
- **Exit:** writer + signature round-trip tests pass; signatures verify against `pdfsig`.

**Status: started.** `npdf-writer` creates simple multi-page PDFs (catalog, page tree,
content streams, classic xref, trailer, /Info metadata). A round-trip test writes a page,
re-opens it with the reader and renders it. Incremental updates, fonts, forms and
signatures remain.

### Phase 6 — Cutover
- Delete the C++ `src/` core and the `src/c/*_bridge.cc` shims.
- Rename the C core to the canonical library; `npdf.h` becomes the single public header.
- Collapse the `NANOPDF_PURE_C` flag (now the only path).
- **Exit:** the C++ core is gone; CI builds and tests the pure-C library only.

## Build targets

| Target | Description | Status |
| --- | --- | --- |
| `nanopdf` | C++17 core (`src/`) | unchanged, green |
| `nanopdf-capi` | C++-backed C API wrapper (renamed from `nanopdf-c`) | unchanged, green |
| `nanopdf-c` | **pure-C11 core** (`npdf/` + `ncrypto` AES/SHA + miniz) | new; compiles ~4.7× faster and in ~1/7 the RAM of the C++ parse+security TUs |

## Benchmark (parse throughput)

`nanopdf_bench_parse` times document open + page count over `data/*.pdf` with
both cores:

- **7.6× aggregate speedup** (592 MB/s vs 78 MB/s across 16 files); optalix
  (534 pages) parses 13× faster.
- Compile: the pure-C11 core builds in ~5s / 76 MB RAM vs ~25s / 538 MB for
  the C++ parse+security translation units alone.
- Size: `libnanopdf-c.a` ≈ 281 KB vs the full C++ core `libnanopdf.a` ≈ 6.2 MB.

## Testing strategy during migration

- **nanotest is C++** (`tests/nanotest.hh`). Options: (a) keep a thin C++ test harness that
  links the C library through `extern "C"` (lowest friction, recommended during transition),
  or (b) adopt a C unit framework (e.g. the pattern already used by `ncrypto/tests/test_*.c`).
- Per-phase **differential gate**: same input → C core vs. C++ core → assert equal outputs.
- The aggregated suites (`nanopdf_unit_suite`, `nanopdf_integration_suite`,
  `nanopdf_validation_suite`) and the visual-regression / corpus harnesses are reused as the
  acceptance gates for each phase.

## Highest-risk modules (watch list)

| Module | Risk |
| --- | --- |
| Object model / parser (Phase 2) | Foundation for everything; subtle pointer/lifetime bugs |
| CMap / Type0 / font loading (Phase 3) | Complex state machines; Unicode correctness |
| JBIG2 / JPX (Phase 4) | Large C++-from-PDFium code; C port is substantial |
| Writer + signatures (Phase 5) | Byte-exact output + cryptographic correctness |

## Scope note

This is a multi-person-year effort, far larger than `ncrypto` (which covered crypto only).
It should be resourced and scheduled deliberately; the phases above are designed to ship
incrementally so the library stays shippable (C++ core intact) until the final cutover.
