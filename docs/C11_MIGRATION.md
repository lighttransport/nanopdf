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
standard security handler (`npdf-security.c`, RC4/AES-128/AES-256 R5+R6, streams and
strings, user and owner passwords; incremental updates are encrypted like the file).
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
through ToUnicode CMaps / WinAnsi / the Adobe-Japan1 numbers of glyphs with TJ word spacing, line breaks and Form-XObject (`Do`)
traversal, plus position-aware text runs (`npdf_page_extract_text_runs`). The
`nanopdf_text_differential` test compares normalized (alphanumeric-only) text against the
C++ core: utofu/optalix/dcsdd pages reach 0.97–1.0 similarity.

## Document model (beyond parse)

The pure-C11 core also implements the document-level structure used by the C API:

- page tree (`npdf_document_page_count/get_page/get_pages`, destination → page index)
- per-page text extraction (`npdf_document_extract_page_text`)
- outlines / bookmarks (`npdf_document_outline_count/get_outline`): titles, decrypted; the
  page of an item, also through names, references and indirect actions; addresses and
  files; color and style. Items that lead back to each other are listed once. The web
  viewer's outline comes from here
- named destinations (the name tree, and the `/Dests` dictionary of PDF 1.1), page labels, page annotations, `/Info` access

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
(`npdf-dct` over the owned `npdf-jpeg` decoder; see below). Image XObject
extraction (`npdf-image`) resolves images recursively through Form XObjects,
applies `/Decode` and converts DeviceGray/RGB/CMYK + Indexed to 8-bit RGB
(verified pixel-exact on dcsdd DCT figures).

**JPEG (DCTDecode) decoder, owned (goal item 4):** `npdf/internal/npdf-jpeg.c`
replaces stb_image in the pure-C library and compiles under safecc with no
`__unsafe`. It ports stb_image's algorithms (integer IDCT, nanopdf's 1/2, 1/4,
1/8 DCT-domain reductions, fancy upsampling, fixed-point YCbCr, Adobe
CMYK/YCCK) and supports baseline/extended/progressive Huffman JPEGs with
restart intervals and DNL. Output is byte-identical to stb's scalar path on
1,576 decodes (393 JPEGs: generated variants plus 154 taken from repo PDFs, at
all four reductions) and on 192 truncated files; it differs from stb only
where stb is undefined (blocks stb leaves in uninitialized `malloc` memory,
and its SSE2 IDCT saturating on corrupt coefficients). The IDCT runs in
`uint32_t` so corrupt input wraps like stb without signed-overflow UB. A
header that claims more than 64x the blocks the input could encode (one bit
per block) is rejected as a decompression bomb. Speed: equal to scalar stb at
-O3 (8% faster at -O2, the wasm setting); 1.2x stb's SSE2 path on x86 release
builds (a branch-free IDCT the compiler vectorizes, plus a DC-only block fast
path). Fuzzed via `fuzz/fuzz_jpeg.c`.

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
**Phase 4 status:** blend modes and transparency groups (W5), shadings (W6),
the visual gate (W7), JBIG2 and JPX are done (below). Known gaps: knockout
groups, blend modes used inside an isolated group.

**W7 visual gate (done):** ctest `nanopdf_c11_visual`
(`tests/c/test_nanopdf_visual.c`) renders every page-1 fixture in
`tests/fixtures/visual` at 150 DPI and compares it with a poppler render
(`pdftoppm`) that setup tests write into the build tree; the gate is
registered only when `pdftoppm` is found (CI installs `poppler-utils`). Metric
and thresholds follow the C++ LightVG gate, but the allowed percentages are
about twice what the C renderer measures (0.5-3.5%, versus 5-15% in C++), so
regressions show. `test_cmyk` is left out as in C++.

**W5 blend modes (done):** all 16 `/BM` modes (11.3.5): the separable ones and
Hue/Saturation/Color/Luminosity, applied per pixel to every fill, stroke,
image, glyph and shading; `/BM` arrays pick the first supported name. Fixture
`test_blendmodes_all.pdf` (`scripts/gen-blend-fixture.py`): flat areas match
poppler within ±1 in every mode.

**W5 transparency groups (done, except knockout):** a form XObject with
`/Group /S /Transparency` that is drawn with alpha < 1, a blend mode, or
`/I true` is composited as a unit (`npdf_render_group_offscreen`). The RGB
framebuffer has no alpha, so the group is rendered twice offscreen (over
white and over black) to recover per-pixel coverage and colour, then
blended onto the page with the `Do`-time alpha and `/BM`. Group opacity is
now correct where the contents overlap, nested groups multiply, and an
isolated group no longer blends with the page. Nesting is capped at 3
offscreen levels (each costs two passes). Not handled: knockout (`/K true`),
and blend modes *inside* an isolated group (they blend against the
white/black pass backdrop). Fixture `test_groups.pdf`
(`scripts/gen-group-fixture.py`): 10.3% -> 3.75% differing (edges).

**W6 shadings (done):** types 1-7. Types 4-7 (free-form/lattice triangle
meshes, Coons and tensor patches) are new: a bit reader with `/Decode`,
edge-sharing flags, Coons interior points per 8.7.4.5.7, patches subdivided to
Gouraud triangles, optional `/Function` on `t`. Shading patterns
(`/Pattern cs /P scn ... f`) now paint, in pattern space (`/Matrix` x the
page's or form's base CTM). Fixture `test_shadings.pdf`
(`scripts/gen-shading-fixture.py`). Bugs fixed on the way: every `sh` of a
plain `/Shading` resource was dropped (an early exit before the entry was
resolved); `scn`/`SCN` never reached their handler (it sat in the two-letter
operator block), which also lost colours set in ICCBased/Separation/DeviceN
spaces; PostScript `copy` and `roll` gave wrong stacks.


**JBIG2 (done):** `JBIG2Decode` (generic, MMR, symbol/text, halftone,
refinement, `/JBIG2Globals`) decodes in nanopdf-c through
`npdf/internal/npdf-jbig2.c`, the C port of PDFium's decoder that the C API
already used. There is now one copy: `src/c/nanopdf_jbig2.c` builds the same
file under the C API names (`scripts/gen-capi-codec-names.py`). Test data is
generated by `scripts/gen-jbig2-fixture.py` (MMR via the CCITT encoder) and the
decoder is fuzzed (`docs/FUZZING.md`). As in pdf.js, the filter output inverts
JBIG2's 1 = black so that it is a DeviceGray-style image; the C++ core does not
invert.

**JPX (done):** `JPXDecode` decodes in nanopdf-c through
`npdf/internal/npdf-jpx.c` (one copy; the C API builds the same file under its
own names). The decoder was rewritten against ITU-T T.800 and checked against
OpenJPEG's `opj_decompress`: MQ coder (Annex C), tier-1 scan order, contexts
and magnitude reconstruction, packet headers (tag trees, Lblock, bit
stuffing), precincts, all five progression orders, tiles and tile-parts,
SOP/EPH, PLT/TLM, every code-block style (BYPASS, RESET, TERMALL, VSC, PTERM,
SEGSYM), 5/3 and 9/7 wavelets, dequantization, RCT/ICT and the DC level
shift. Lossless streams decode bit-exact; irreversible (9/7) ones are within
±1 of OpenJPEG on about 0.2% of samples (float vs fixed-point rounding).
Output is 8-bit interleaved samples with the component count from the
codestream: when the image dictionary has no `/ColorSpace` (allowed for JPX,
PDF 32000-1 7.4.9) the renderer and image extraction pick Gray/RGB/CMYK from
it, and channels beyond the colour space (alpha) are dropped. `/SMaskInData`
modes 1 and 2 are handled (mode 2 straightened via `npdf_jpx_straight`, test
fixture `tests/fixtures/jpx/alpha.pdf` in `nanopdf_c11_jpx`); remaining not
handled: ICC/palette colour from the JP2 header, and samples deeper than 16
bits (rejected). Fixtures: `tests/fixtures/jpx/` and `jpx.pdf`
(`scripts/gen-jpx-fixtures.sh`, OpenJPEG + Pillow, test-only), test
`nanopdf_c11_jpx`; fuzzed by `fuzz/fuzz_jpx.c`. The C++ `src/jpx-decoder.cc`
is unchanged and still fails on these files.

### Phase 5 — Writer & higher-level features
- `pdf-writer` (creation + incremental updates), `PageBuilder`, forms (fill / FDF), the full
  annotation hierarchy, document structure / outlines, and signatures (on `ncrypto` CMS /
  RFC 3161 / PKCS#12).
- **Exit:** writer + signature round-trip tests pass; signatures verify against `pdfsig`.

**Status: done (core).** `npdf-writer` creates multi-page PDFs (catalog, page tree,
content streams, classic xref, trailer, /Info metadata, embedded TrueType fonts) and
appends incremental updates to a loaded PDF (new pages; `/Prev` + `/ID`). It also adds
and replaces arbitrary objects in an update (`npdf_writer_add_object` /
`npdf_writer_replace_object`, bodies from `npdf_value_serialize`).

**Forms (done):** `npdf/internal/npdf-forms.{h,c}` (Safe-C checked, public via
`npdf.h`): `npdf_document_form_field_count` / `npdf_document_get_form_field`
(fully qualified name, inherited `/FT` and `/Ff`, `/V` as UTF-8) and
`npdf_writer_set_field_value`, which sets `/V` (text as PDFDocEncoding ASCII or
UTF-16BE with surrogates; buttons as a state name also applied to each widget's `/AS`
when it has that appearance). Text and choice widgets get an `/AP` stream that shows the
value, drawn by `npdf-annot-appearance`; characters the field's font lacks use Helvetica or
the subset font given with `npdf_writer_set_form_font`. `/NeedAppearances true` is set only
where a picture is incomplete: characters without a font, or buttons without pictures.
`npdf_document_export_fdf` writes all values as FDF (not signatures, push buttons or
NoExport fields) and `npdf_writer_import_fdf` fills a form from an FDF file, with
nested or full field names, and counts what had no field to go to. XFDF is
read by the same import and written by `npdf_document_export_xfdf` (field values only, no
comments). Not ported: FDF annotations. Tests `nanopdf_c11_form_data` and `fuzz_fdf`, and `nanopdf_c11_forms`
(`tests/fixtures/forms/form.pdf` from `scripts/gen-forms-fixture.py`); a filled file
passes `qpdf --check`. The document fuzz harness fills the first field.

**Stroking (done):** `npdf/internal/npdf-stroke.{h,c}` turns lines into polygons
(dashes, caps, joins, miter limit, pens under uneven matrices), gives rules and
boxes whole pixels, and computes antialiased coverage by the nonzero rule. Lines
are at least one pixel wide.

**Font embedding in the writer (done):** `npdf_writer_add_unicode_font` takes any
TrueType or OpenType/CFF font and `npdf_writer_font_text` turns UTF-8 into the
string for `Tj`; only the characters used are embedded (`npdf-font-subset`), with
a ToUnicode map. `npdf_writer_add_font` (WinAnsi) cuts TrueType fonts down too and
refuses damaged ones. Glyphs are renumbered; CFF subsets are CID-keyed. Not yet:
shaping, vertical text, font collections, subsets of CFF fonts for WinAnsi text.

**Smooth fills, clips and text modes (done):** fills and clips use the coverage
code of `npdf-stroke`; clips hold 0 to 255 per pixel. Upright rectangles take
whole pixels, so touching tiles show no seams. `W` takes effect after the path
is painted. Text rendering modes 1 to 7, text and lines in pattern colors, huge
glyphs and negative font sizes are drawn from glyph outlines. Fixture:
`scripts/gen-smooth-text-fixture.py`.

**Pattern colors (done):** a tiling pattern's cell is drawn over white and over
black, which tells what is transparent, at the resolution it appears at, with
its overlapping neighbors, and is kept for the next use. Uncolored patterns
(`/PaintType 2`) take the color given with them. Image masks and Type 3 glyphs that
are shapes take their colors from a sheet, the pattern painted over the whole page
once. A pattern keeps the resources and coordinate system it was set in. Fixture:
`scripts/gen-pattern-fixture.py`.

**Soft masks and optional content (done):** `/SMask` in graphics state
dictionaries (alpha and luminosity, `/BC`, `/TR`) is rendered into a per-pixel
mask that q/Q save with the clip; every painter and transparency group applies
it. `npdf/internal/npdf-layers.{h,c}` evaluates `/OC` on marked content, forms,
images and annotations against the default configuration (`/BaseState`, `/ON`,
`/OFF`, membership policies and `/VE` expressions). Applications
can list and switch layers (`npdf_document_layer_info`,
`npdf_document_set_layer_visible`; radio button groups are kept to) and hide markup
or form fields (`npdf_document_hide_annotations`); rendering, export and, for
layers, text extraction go by it. Not evaluated: usage application (`/AS`). Fixtures:
`scripts/gen-softmask-layers-fixture.py`.

`npdf/internal/npdf-text-page.{h,c}` gives the characters of a page as they are shown, for
search and selection: in the order of the file, with the spaces and line ends added that it
leaves out, without text drawn twice or outside the page. Matches go over line ends and
hyphens. The web viewer uses it for search, selection and the Markdown, table and layout
exports. Fonts without `/Widths` get those of Helvetica and Times
(`scripts/gen-std-font-widths.py`); vertical text follows `/DW2` and `/W2`. Test:
`test_nanopdf_text_page.c`.

**Split page contents (done):** `npdf_page_decode_contents` joins the streams of
a `/Contents` array before rendering, text extraction and image listing, since
a split may fall between operands and their operator.

**Inline images and Type 3 fonts on rendered pages (done):**
`npdf_content_inline_image` (`npdf-content.c`) turns `BI`..`EI` into an image
stream; `npdf-render.c` runs Type 3 glyphs as content streams. Image masks,
color-key and stencil `/Mask` entries and padded sample rows follow the spec.
Inline images are included in `npdf_page_collect_images` (resource `ColorSpace` names resolved). Patterns as a stencil's color are not yet used.

**Annotations and form fields on rendered pages (done):** `npdf-render.c` draws
appearance streams; `npdf-annot-appearance.{h,c}` makes a drawing for fields and
markup annotations that have none, and for text fields under /NeedAppearances.

**Annotations (done):** `npdf/internal/npdf-annot-write.{h,c}`:
`npdf_writer_add_annotation` (Text, Square, Circle, Highlight, Underline,
StrikeOut, Squiggly, FreeText; normalized /Rect, /P, /F 4, optional /C and UTF-8
/Contents, /QuadPoints for text markup, /Name /Note for Text, /DA for FreeText) and
`npdf_writer_remove_annotation`. A direct /Annots array is updated by replacing the
page; an indirect one by replacing the array object. Edits read the writer's current
state (`npdf_writer_current_bytes`: loaded bytes plus the pending update), so several
edits to one page or field accumulate. No /AP streams are generated; poppler renders a
written Highlight and the output passes `qpdf --check`. Test `nanopdf_c11_annot_write`;
the document fuzz harness adds and removes an annotation.

**Signatures (done):** `npdf/internal/npdf-sign.{h,c}`, a two-step API with no crypto in
the core: `npdf_writer_prepare_signature` appends an update with a /Sig dictionary
(`/Filter /Adobe.PPKLite /SubFilter /adbe.pkcs7.detached`, optional /Reason /Location /Name
/M), a fixed-width `/ByteRange` (patched in place after writing) and a zeroed `/Contents`
placeholder, an invisible merged signature field/widget on the page, and the field in
/AcroForm /Fields with /SigFlags 3 (the AcroForm is created when missing). It returns the
bytes and the byte range; the caller builds a detached CMS over that range and
`npdf_signature_embed` writes it into the placeholder. Test `nanopdf_c11_sign` signs with
ncrypto (CMS/RSA/X.509 built as a host-compiled test helper, `tests/c/sign_cms_helper.c`),
verifies the embedded CMS, and checks that tampering breaks it; poppler `pdfsig` reports
"Signature is Valid" / "Total document signed" for both fixtures (the self-signed test
certificate is untrusted, as expected).

`npdf_writer_prepare_signature_ex` also signs an empty signature field of the form and
draws the signature: signer, date, reason and location, or the caller's lines, sized to
fit. With a font from `npdf_writer_add_unicode_font` any script works; without one,
Helvetica shows characters outside Latin-1 as `?`. `npdf_writer_font_object` gives other
added objects access to embedded fonts.

`npdf_signature_verify` (`npdf-sign-verify.h`, in `nanopdf-c-sign`) checks a signature with
the key of the signer's certificate: RSA (PKCS#1, PSS) and ECDSA (P-256, P-384), SHA-1 to
SHA-512, timestamps in signatures and for documents. The gap in the signed range may hold
only the signature. `npdf_signature_check_trust` follows the certificate to a given list of
trusted ones. Certificates must have been valid when it was signed if a trusted timestamp
proves that time, in the signature or a later one for the document (which also vouches for
older timestamps); else now. They must not have been revoked by then, according to the CRLs
and OCSP responses in the signature and in the document (`npdf_document_validation_data`);
nothing is fetched, and the result says if nothing is known. `npdf_signature_fetches` lists
what an app can download for that, and `npdf_writer_add_validation_data` stores the answers
in the document (its /DSS) without breaking signatures. `npdf-timestamp.h` adds a timestamp
for the whole document, so that all this can still be checked when the certificates have
ended; the app sends the request to the authority. It can also put a timestamp into a signature
after signing. The web viewer uses them for
"Validate" and "Check trust". Test
`nanopdf_c11_sign_verify` (files signed by OpenSSL and forgeries,
`scripts/gen-signature-fixtures.py`), harness `fuzz_cms`. The C++
`validate_signature()` still compares digests only.

`npdf_writer_sign_pkcs12` (`npdf-sign-pkcs12.h`) signs with a .p12 file in one call. It
is a library of its own, `nanopdf-c-sign`, with ncrypto's CMS and RSA code, so nanopdf-c
stays free of public-key code. RSA, P-256 or P-384 keys; .p12 files may use AES, 3DES or RC2
encryption. The .p12 checksum, the certificate's dates and its issuer are not checked.
DocMDP is set with `options.certify` (forwarded to `npdf_writer_prepare_signature_ex`). A
trusted timestamp is added by setting `timestamp_capacity` and calling
`npdf_signature_timestamp_request` afterwards. Images in the appearance are not supported.
Test `nanopdf_c11_form_data`.

**Metadata and PDF/A (done):** `npdf-xmp.{h,c}`, on a small XML reader
(`npdf-xml.{h,c}`: namespaces, UTF-8/16/32, no DTDs), reads XMP into `npdf_xmp`
(`npdf_document_get_xmp`), builds packets, and replaces a file's metadata together
with the matching information entries (`npdf_writer_set_metadata`).
`npdf_pdfa_check` (`npdf-pdfa.{h,c}`) checks a file against PDF/A-1, -2, -3 or -4 at
level A, B or U and lists each issue with rule, object and page. It goes well beyond
the C++ `validate_pdfa`: it checks all objects and follows page content, so fonts and
colors count where they are used. Against the public veraPDF corpus it raises no
false alarm on the 688 valid files for these parts and finds 593 of the 962 invalid
ones, and 169 of the 205 Isartor files. Not checked: glyph widths, missing glyphs and
`.notdef`, CharSet/CIDSet contents, low-level syntax, JPEG 2000 details, most
structure-tree rules and the value types of some XMP properties. A pass is therefore
no certificate. `npdf_writer_set_pdfa` makes new files PDF/A-2 or -3 (B or U), with
a generated sRGB profile (`npdf-icc.{h,c}`); content must use added fonts and no
CMYK. `npdf_writer_set_pdfa(w, 4, 0)` writes PDF/A-4
(PDF 2.0, no information dictionary). The rules for part 4 follow veraPDF's published profile;
veraPDF itself was not run. Not ported: output intents other than sRGB. Test
`nanopdf_c11_pdfa`, fuzzers `fuzz_pdfa` and `fuzz_xmp`.
`npdf_pdfa_check_password` looks into files that need a password. They cannot pass, as
PDF/A forbids encryption; without the password that is all the report says (`locked`).

**Editing encrypted files (done):** `npdf_writer_load_existing_password` opens them for
new pages, form values, annotations, metadata and signatures. The writer encrypts the
whole update in one pass before it writes the xref table; only the signature itself stays
readable, as the format demands. Checking the permissions is up to the caller. Test
`nanopdf_c11_encrypted_edit`.

**Resolution chart (done):** `nanopdf_c11_resolution_chart` renders
`data/iso-12233-resolution-chart-a4.pdf` at five sizes and measures grays, slanted edges,
fine lines and a ruler against their known geometry. The chart is not in git, and the test is
skipped without it (source in `docs/THIRD_PARTY.md`). It showed that fills, strokes and
text cut colors down to 8 bits instead of rounding them, up to one level too dark.
Since then, pixel rows in which a side ends or runs flat are sampled 20 times instead of
4, so that thin lying lines keep their ink as well as upright ones.

**Damaged files (done):** if the xref sections are missing or of no use, or the catalog
cannot be read through them, `npdf_document_open` makes the index from the objects it finds
in the file, object streams included; of several versions the last one counts. If only
some entries are wrong, just those are replaced. `npdf_document_is_repaired` tells. Streams
with a wrong `/Length` and objects without `endobj` are read as well. An update
cannot refer to a lost index, so the writer first makes a sound copy of such a file
(`npdf_shrink` with `keep_streams`, which is fast) and updates that;
`npdf_writer_is_rewritten` tells. What cannot be read is left out, and damaged files that
are signed are refused. Test
`nanopdf_c11_repair`.

**Web viewer (done):** `examples/wasm` asks for the password of a locked PDF and lists its
layers. `nanopdf_unlock_pdf` in `src/wasm-api.cc` makes a decrypted copy in memory with
`npdf_shrink_password` (`remove_encryption`), as the C++ reader takes no owner passwords and
any password for AES-128. Crash recovery stores the locked original only; exports are
protected with the same password by default, and other saves say that they are not. Of
locked files that are signed, the signatures are checked against the locked original
(`nanopdf_set_signed_original`), as `npdf_shrink` with `allow_signed` voids them in the
copy; the viewer says so when the copy is saved. Both modules need `-sSTACK_SIZE=5MB`:
Emscripten's 64 KB are too little for the renderer. Tests `examples/wasm/test`.

**Cut-off files (done):** of a file that ends too early, every page whose object is still
there is shown. The lost nodes of the page tree, its root and the catalog are made again
from what the pages say about their parents, under the original numbers where those are
known, with the pages in the order of the file. Pages that an intact node no longer
mentions were deleted and stay out. A stream without an end is read as far as it goes.

**Lost fonts (done):** if the object of a font is missing, `npdf-lost-font.[ch]` looks at
all text its content stream shows with it. If that reads like ASCII (words of letters with
a fair share of vowels) it is drawn with the substitute for Times, exported and extracted;
otherwise (two-byte codes, symbols, codes made up for a subset, too little text) it is left
out, and extraction reports the characters as unmapped. Of the other codes only quotes,
dashes and bullets at 0x91 to 0x97 are used: ligatures and accents differ from font to
font. On 2,750 intact files with the fonts hidden, 1,213,813 characters came out right, 85
wrong, and 14% of what is ASCII was left out. Test `nanopdf_c11_lost_font`.

**Copying pages (done):** `npdf_copy_pages` (`npdf-pages.{h,c}`) makes a new file from pages of
one or several open documents: merge, split, reorder, repeat, turn and crop. Unlike the C++
`PdfWriter::import_pages_from` it keeps annotations, links between the chosen pages, form
fields, bookmarks, page labels and layers. Fields and form fonts whose names are taken get new
ones. Objects are copied as they are reached from the chosen pages and references to other
pages become null, so nothing else gets in; shared resource lists are cut to what each page
uses. Signatures are emptied; the tag structure, attached files, document scripts and XFA stay
behind and are reported (`npdf_pages_loss`). Test `nanopdf_c11_pages`, fuzzer `fuzz_pages`.
The web viewer uses it for Create PDF, Organize, Extract and every other save of whole pages.

**Pictures for form fields (done):** `npdf_writer_draw_fields` (`npdf-forms.{h,c}`) stores a look
for each field that has none, including every state of check boxes and radio buttons, so that
programs which do not draw fields themselves show them.

**Signing with more kinds of keys, and certifying (done):** certificate files may have P-256 and
P-384 keys (`nc_ecc`, deterministic as in RFC 6979) and be encrypted with 3DES or RC2 as by old
programs (`nc_pbe`; RC4 is not supported, and reading does not check the file's MAC).
`npdf_signature_options.certify` makes the first signature limit later changes (DocMDP);
documents certified against any change are not signed again. `npdf-changes.{h,c}` compares the
state that a signature covers to the file as it is, and tells which kinds of changes were made and
whether DocMDP and FieldMDP allow them. It does not judge how a permitted change looks: a comment
can still cover text. Signatures that lock fields are checked but not made. Tests
`nanopdf_c11_certify` and `ncrypto/tests/test_ecc.c`, fuzzers `fuzz_changes` and `fuzz_pkcs12`.

**Chinese, Japanese and Korean encodings (done):** `npdf-cmap.{h,c}` has all 61 predefined
encodings of PDF 32000-1 (Shift-JIS, EUC, GBK, Big5, KS X 1001, Unicode and their variants) and
the characters of the glyphs of Adobe-Japan1, GB1, CNS1, Korea1 and KR, in 283 KB of packed
tables (`npdf-cmap-data.h`, written by `scripts/gen-cmap-tables.py`). Encodings that are embedded
in a file are read too, with what they are based on. Codes now lead to the right glyphs and
widths of embedded fonts, not only to text. Test `nanopdf_c11_cmap`.

**Marks as comments (done):** `npdf_writer_add_marks` (`npdf-annot-write.{h,c}`) adds
rectangles, ovals, lines, arrows, drawings, text markup, text, notes, images and links as
annotations that programs can still move, change and delete. Each has its picture stored, with
an embedded font if its text needs one; text and images are upright on turned pages. The web
viewer saves what is drawn this way in every save except "Save", which draws it into the pages.
Test `nanopdf_c11_marks`, fuzzer `fuzz_marks`.

**Redaction (done):** `npdf_redact` (`npdf-redact.{h,c}`) removes what is in areas of pages:
characters (also invisible ones), pixels of images and their masks, the parts of lines and
shapes, annotations, field values, and replacement texts for screen readers. The rest of a page
stays as it is and can be searched. Forms and images are copied if they change, and the originals
are taken out of resource lists that other pages share, unless one of them shows the original.
The file is always rewritten, so nothing of an earlier revision is left. A page is refused if it
is not certain what is in an area: damaged content, fonts without widths, images that cannot be
decoded, tiling patterns with text or pictures, meshes. Backgrounds that run on under an area
stay. Not removed: the same words in bookmarks, metadata or attached files; the list of
characters of an embedded font. Dashes begin anew where a line was cut. Checked with Poppler on
about 300 pages of 52 PDFs: areas without a box are blank, and the rest is as before. Test
`nanopdf_c11_redact`, fuzzer `fuzz_redact`.

**Smaller files (done):** `npdf_shrink` (`npdf-shrink.{h,c}`) replaces the structural
mode of `src/pdf-diet.cc`. It keeps what the catalog and `/Info` reach, merges equal
streams, fonts and color spaces, packs streams again (with PNG prediction where that
helps images) and writes object streams, or a classic file for PDF/A-1 and on request.
That is lossless. With `image_dpi`, images are also averaged down to the resolution
pages show them at, and photos stored without loss become JPEGs
(`npdf-jpeg-write.{h,c}`, a baseline encoder); images drawn by patterns, annotations,
soft masks or Type 3 glyphs, and CMYK, indexed, 1-bit, JPEG 2000 and color-key masked
ones are left alone. Signed files and files with unreadable objects are refused. An
encrypted file stays encrypted, with the same key, passwords and permissions
(`npdf_security_encrypt`); `npdf_shrink_password` takes files that need a password.
Checking the permissions is up to the caller. Not ported: flattening pages to images.
Embedded fonts lose the outlines nothing in the file shows (`npdf_font_trim`; glyph
numbers stay the same), unless `keep_fonts` is set. This covers TrueType fonts, and
CFF ones in composite fonts with Identity encodings. Fonts of a form's `/DR` stay
whole, and all do if some text cannot be tied to its font. Type 1 fonts and simple
CFF ones, whose glyphs have names, lose unused glyphs and names altogether
(`npdf_font_trim_names`, `npdf-type1-trim.c`; unused Type 1 subroutines just return).
Such a font stays whole if a code shows no glyph we can name, or if it is an OpenType
font whose widths or character map the PDF relies on.
The renderer now finds glyphs of simple CFF fonts by name and by the font's own
encoding, not only by character, and knows the whole Adobe Glyph List; its table of
StandardEncoding was wrong from code 161 on, which gave Type 1 letters wrong accents.
It also reads fractions in CFF numbers: fonts with other than 1000 units per em were
drawn at the wrong size.
In files with several cross-reference streams the loader now takes the newest version
of each object, and a missing last digit of a hexadecimal string in content is 0.
The loader now honors an indirect `/Length`, so stream data that ends in a line break
or contains `endstream` is no longer cut. Test `nanopdf_c11_shrink`, fuzzer
`fuzz_shrink`.

**SVG and canvas export (done):** `npdf_export_page` (`npdf-export.h`) replaces
`src/canvas-exporter.cc`. It writes a page as an SVG file, as a JavaScript function
that draws on a canvas, or as an HTML page holding that function. The page renderer
itself runs, with `npdf-vector.{h,c}` taking its paint operations in place of pixels,
so both support the same content. Curves, strokes, clips, tiling patterns, axial and
most radial shadings, groups, blend modes and soft masks stay vectors; mesh, function
and the other radial shadings become pictures. Glyphs are outlines defined once, so no
fonts are needed; SVG also gets invisible text to select and search (`no_text` leaves
it out). JPEGs are kept as they are where a browser shows them the same, other images
become PNGs. A photo with a soft mask stays a JPEG, next to a gray PNG. Output stops at `max_size`. Not covered: links, several pages in one
file, text selection on canvas. Test `nanopdf_c11_export`, fuzzer `fuzz_export`.

Rendering changed along with it: `v` and `y` curves used wrong control points, tiling
patterns moved with the current matrix and were cut off when a cell was larger than
1024 pixels, axial and radial shadings ignored a `/Domain` other than 0 to 1, and a
pattern that uses itself no longer recurses without end. Still open: tiles whose
`/BBox` is larger than their step do not overlap when rendered (they do when
exported).

### Phase 6 — Cutover
- Delete the C++ `src/` core and the `src/c/*_bridge.cc` shims.
- Rename the C core to the canonical library; `npdf.h` becomes the single public header.
- Collapse the `NANOPDF_PURE_C` flag (now the only path).
- **Exit:** the C++ core is gone; CI builds and tests the pure-C library only.


**Attachments (done):** `npdf/internal/npdf-attachments.{h,c}` (Safe-C
checked; public via `npdf.h`) reads the `/Names /EmbeddedFiles` name tree:
`npdf_document_attachment_count`, `npdf_document_get_attachment_info` (key,
`/UF`/`/F` filename and `/Desc` as UTF-8, MIME `/Subtype`,
`/AFRelationship`, `/Params` size, dates and MD5 checksum as hex) and
`npdf_document_get_attachment_data` (decoded through the filter pipeline).
Kids are followed once each to depth 64. `npdf_document_find_attachment` finds by exact UTF-8 name-tree key and `npdf_document_get_annotation_attachment_info` / `npdf_document_get_annotation_attachment_data` read a FileAttachment annotation's own `/FS`. Fixture `tests/fixtures/attachments/attachments.pdf` (`scripts/gen-attachment-fixture.py`), test `nanopdf_c11_attachments`; the document fuzz harness reads every attachment.

**Table export (done):** table detection already lives in the C layout
pipeline (`npdf_page_layout.tables`, ruled and whitespace-aligned grids with
spans, header rows, captions and cross-page continuation). `npdf-rag.h` now
adds per-table `npdf_table_to_csv` (RFC 4180, CRLF), `npdf_table_to_html`
(`<th>` header rows, rowspan/colspan, escaped text), `npdf_table_to_json` and
`npdf_table_to_markdown`, matching the C++ `Table::to_*` set. Covered in
`nanopdf_rag_tests` (quoting and escaping through a generated ruled table).

**Structure tree (done):** `npdf/internal/npdf-structure.{h,c}` (Safe-C
checked; public via `npdf.h`): `npdf_document_is_tagged`, and
`npdf_document_load_struct_tree` returning an owned handle with the tree
flattened in document order (parent index, depth, child count), the `/S`
type and its `/RoleMap`-resolved standard type (bounded hops, so role cycles
end), `/Pg` page inherited from ancestors, MCID count and first MCID (integer
and MCR kids), OBJR count, and `/ID /T /Lang /Alt /ActualText /E` as UTF-8
in one text arena. Kids are followed once each, depth 256, at most 262144
elements. `npdf_document_struct_attributes` (`/C` through `/ClassMap`, then `/A`), `npdf_document_struct_parent` (ParentTree by MCID) and `npdf_document_struct_id` (IDTree by exact PDF byte string) are public via `npdf.h` and tested in `tests/c/test_nanopdf_structure.c`. Fixture
`tests/fixtures/structure/tagged.pdf` (`scripts/gen-structure-fixture.py`),
test `nanopdf_c11_structure`; the document fuzz harness walks the tree.

**LZW parameters (item 8, done):** `src/tiff-decoder.cc` is a standalone TIFF
*file* reader with no PDF filter callers, so nothing needed porting from it.
The audit found that the C `LZWDecode` ignored its parameters: it widened
codes at the `/EarlyChange 0` point while PDF's default is 1 (so default LZW
streams failed with "invalid code" once the table reached 511 entries), and it
never applied `/Predictor`. Both are fixed in `npdf-filter.c` (the predictor
step reuses the Flate path's TIFF/PNG predictor code). Test `nanopdf_c11_lzw`
uses `tests/fixtures/lzw/` from `scripts/gen-lzw-fixtures.py`, whose encoder
is checked bit-for-bit against libtiff, and covers table clears, both
EarlyChange values and both predictor families. The C++ decoder
(`src/nanopdf.cc` `LZWDecoder`) has the same `/EarlyChange` bug and is left
unchanged here (C++ core is out of scope).

## Build targets

| Target | Description | Status |
| --- | --- | --- |
| `nanopdf` | C++17 core (`src/`) | unchanged, green |
| `nanopdf-capi` | C++-backed C API wrapper (renamed from `nanopdf-c`) | unchanged, green |
| `nanopdf-c` | **pure-C11 core** (`npdf/` + `ncrypto` AES/SHA + miniz) | new; compiles ~4.7× faster and in ~1/7 the RAM of the C++ parse+security TUs |

With default `NANOPDF_PURE_C=ON` only the C11 targets exist (`nanopdf-c`, `nanopdf-extract-core`, `nanopdf-c-sign`, and CMake ALIAS `nanopdf` → `nanopdf-c`, which cannot be passed to `cmake --build --target`); the `nanopdf` C++17 core and `nanopdf-capi` in the table require `-DNANOPDF_PURE_C=OFF`.

The pure-C core also builds with Safe C (`safecc`) bounds/nullability/ownership
checking; see [SAFE_C.md](SAFE_C.md).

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
| JPX (Phase 4) | JP2 ICC/palette colour not handled |
| Writer + signatures (Phase 5) | Byte-exact output + cryptographic correctness |

## Scope note

This is a multi-person-year effort, far larger than `ncrypto` (which covered crypto only).
It should be resourced and scheduled deliberately; the phases above are designed to ship
incrementally so the library stays shippable (C++ core intact) until the final cutover.

**Web module without the C++ library (done):** `src/wasm-api.cc` now uses nothing but
nanopdf-c, and the `nanopdf` web target links none of the C++ library. The module went from 9.6 MB
to 1.6 MB, 3 MB of that by fetching fonts when a page needs them. New in the library for this:
marks drawn into a page (`npdf_writer_draw_marks`), JPEGs stored as they are, new passwords
(`npdf_new_passwords` in the shrinker's options, AES-256), and the versions in a file with the
objects that each adds, replaces or deletes (`npdf_revisions`, `npdf_document_new_objects`,
`npdf_document_deleted_objects`). Compared with the old
module on all fixtures and 16 other files, the answers are the same or better, except that:
- tables are detected by the C library's rules, which find fewer false ones,
- search has no fuzzy matching (the viewer never used it).

The viewer's Save, Protect and size reduction no longer turn pages into pictures, apart from
"Render pages as JPEG" and pages with redaction boxes over content that cannot be cut.

## Background drawing worker (done)

Large files draw below the page in `examples/wasm/src/page-drawer.js`
(`createPageDrawer`, `PRIORITY = { main: 0, next: 1, prev: 2, organize: 3, thumb: 3 }`,
`MANY = {'organize', 'thumb'}`, `PATIENCE_MS = 700`, `MOST_FAILURES = 3`),
`page-server.js` (`createPageServer`), `page-worker.js` and `vite.config.js`, which
emits ES workers. `draw(kind, { page, width, height, dpi })` supersedes earlier
jobs of a non-`MANY` kind and resolves to `null` for dropped jobs; `watch()`
replaces the worker when a more urgent job waits 700 ms. After 3 consecutive
failures (or when `createWorker` is absent or throws) the `drawHere` callback
renders in the page's thread. `viewer-utils.js` `paintPixels(canvas, {
pixels, w, h })` replaces `renderPageIntoCanvas` and the old time budgets;
`fallback-fonts.js` `createFontSupply(Module, basePath, fetchFile, onFont)` feeds
loaded faces to `setFont` in the worker. Main page, neighbours, thumbnails and
Organize pictures use the drawer; printing, saved pictures, the signature
preview and revision comparison still draw on the main thread. Measured on the
four largest local PDFs while turning 12 pages: longest freeze 687/1639/50/139 ms
→ 47/116/29/33 ms; first picture 771/1565 ms → 900/1116 ms.

## Browser tests (done)

`examples/wasm/test/browser/chrome.js` drives the installed Chrome headless over
the DevTools protocol with nothing downloaded. `viewer.test.js` contains 6 tests:
worker drawing after turning, zooming and thumbnails; fallback without workers;
layer switch; locked PDF password and save; form values through save, organize
and sign; text under a redaction box in the saved file. Run in `examples/wasm`
with `npm run test:browser`; env `CHROME`, `NANOPDF_TEST_TMP`,
`NANOPDF_NEED_CHROME=1` (fail instead of skip). CI runs it with
`NANOPDF_NEED_CHROME=1` in `.github/workflows/viewer-tests.yml` and watches
`examples/wasm/**` plus `tests/fixtures/**`.
