# C11 extraction, RAG, and rendering

The standalone C11 build does not configure a C++ compiler or embed fallback
font files. The C11 build is now the default in CMake (`NANOPDF_PURE_C=ON`) and Meson (`pure_c` defaults to true). Existing C++ targets and the older C bridge are built with CMake `-DNANOPDF_PURE_C=OFF` or Meson `-Dpure_c=false`.

```sh
cmake -S . -B build-c11 -DNANOPDF_PURE_C=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-c11 -j
ctest --test-dir build-c11 --output-on-failure
# nanopdf-c only, native (libnanopdf-c.a) or WASM (nanopdf-c.js/.wasm):
cmake -S . -B build-c11-only -DNANOPDF_C_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-c11-only --target nanopdf-c
emcmake cmake -S . -B build-c11-wasm-only -DNANOPDF_C_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-c11-wasm-only --target nanopdf-c-wasm
# Alternative native build:
meson setup build-c11-meson -Dpure_c=true -Dbuild_tests=true
meson compile -C build-c11-meson
scripts/run-meson-tests.sh -C build-c11-meson
```

Meson writes the full inherited environment into `meson-logs/testlog.txt` and
each `testlog.json` record. Use `scripts/run-meson-tests.sh` (not raw
`meson test`) so only the minimal variables the tests need (`PATH`, `HOME`,
`TMPDIR`) are exposed and secrets are not copied into the build directory.

`nanopdf-extract-core` excludes rasterizers, image codecs, and the writer.
`nanopdf-c` adds those components. Choose one library per executable. Both
expose `#include <npdf.h>` through their package metadata. The smaller library
implements the read and extraction subset, including layout and RAG.

## Installing and linking

For CMake, run `cmake --install build-c11 --prefix "$PWD/install"`. In a
separate C project, use the imported target to get the include path and
required libraries, including OpenMP when enabled.

```cmake
find_package(nanopdf CONFIG REQUIRED)
add_executable(reader reader.c)
target_link_libraries(reader PRIVATE nanopdf::nanopdf-extract-core)
# For writing or rendering, use nanopdf::nanopdf-c instead.
```

Configure that project with `-DCMAKE_PREFIX_PATH=/absolute/path/to/install`.
For Meson, build a relocatable pkg-config installation as follows.

```sh
meson setup build-package -Dpure_c=true -Dbuild_tests=false \
  --prefix="$PWD/install-meson" --libdir=lib -Dpkgconfig.relocatable=true
meson install -C build-package
export PKG_CONFIG_PATH="$PWD/install-meson/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
```

```meson
reader_lib = dependency('nanopdf-extract-core', method: 'pkg-config', static: true)
executable('reader', 'reader.c', dependencies: reader_lib)
# For writing or rendering, use dependency('nanopdf-c', static: true).
```

The [installed consumer examples](../tests/c/installed/) exercise both
profiles. The packages do not install fallback fonts. Native builds default
to the checkout's `fonts/` directory. For deployment, set a directory with
`npdf_fallback_font_set_dir()` before rendering or provide faces in memory.

## CLI

```sh
build-c11/npdf-extract-text --metadata data/dcsdd.pdf
build-c11/npdf-extract-text --format jsonl data/dcsdd.pdf > document.jsonl
build-c11/npdf-extract-text --format markdown --pages 13-14 data/dcsdd.pdf
build-c11/npdf-extract-text --chunks --chunk-characters 2000 --overlap 200 data/dcsdd.pdf
build-c11/npdf-extract-text --render-pages /tmp/page --pages 2,7,13-14 \
  --max-dimension 1536 data/dcsdd.pdf
build-c11/npdf-extract-text --render-pages /tmp/crop --pages 7 \
  --crop 50,80,510,300 --max-dimension 1024 data/dcsdd.pdf
```

Page selections are one-based in the CLI and zero-based in C/JSON/JavaScript.
Batch rendering writes `prefix-0001.ppm` files; the prefix directory must exist.
Crop coordinates are displayed page points, from the top-left after CropBox,
Rotate, and UserUnit. Maximum dimension limits both output axes.
The legacy plain-text and single-page `--render` commands remain available.

## Owned results and provenance

`npdf-rag.h` exposes metadata, page layouts, tables, chunks, and serializers.
Each result has a matching destructor. Serialized strings use
`npdf_rag_free()`. Documents borrow their input bytes; keep those bytes alive
until closing the document. Sessions and rendering contexts borrow documents
and must be destroyed first. Separate documents/contexts can be used by separate
threads; do not share a mutable session or renderer concurrently.

Initialize owned output pointers to `NULL` and counts to zero. Keep each
returned array paired with the count from the same call.

| Result | Release |
|---|---|
| `npdf_page_extract_text_runs(doc, &page, &runs, &count)` | `npdf_text_runs_destroy(runs, count)` |
| `images = npdf_page_collect_images(doc, &page, &count)` | `npdf_images_destroy(images, count)` |

Reusing the same text-run output pair releases the previous array and its
strings. After manually destroying an array, reset its pointer and count
before reusing the variables. Both array destructors accept a null pointer.

The header also supports the older four-argument call
`npdf_page_collect_images(doc, &page, &images, &count)`. It returns success
for a valid page with no images. Recompile older clients against this header.
For function pointers, use `npdf_page_collect_images_into` for the four-argument
form and `npdf_page_collect_images` for the three-argument form.

Use `npdf_metadata_outline_at(metadata, i)` and
`npdf_metadata_page_label_at(metadata, i)` to read entries. Each returns a
borrowed pointer valid until metadata destruction, or `NULL` for a missing
entry. Metadata titles are decoded UTF-8. The lower-level
`npdf_document_get_outline` returns raw PDF bytes with an explicit length.

Pass the session's original
document to `npdf_rag_next_page_for_document(session, doc, &page)`. It
returns 1 for a page, 0 at the end and −1 on error. With a matching document,
advancing releases the previous page in that slot, including at end of input.
If you stop early, release the last page with `npdf_page_layout_destroy()`.

`npdf_page_make_chunk_list(page, metadata, NULL, &list)` returns an owned
`npdf_chunks *`. Iterate over `list->items[i]` for `i < list->count`.
An empty page can produce a successful result with zero chunks. Chunks
outlive the page. Release the list with `npdf_chunk_list_destroy(list)`.
The compatibility functions `npdf_rag_next_page()` and `npdf_page_make_chunks()`
remain available. Release each legacy page before advancing and release the
contiguous chunk array with `npdf_chunks_destroy(array, count)`.

* Metadata includes normalized Info/XMP fields, raw decoded Info and XMP,
  language, outlines, page-label ranges, and SHA-256 of the original PDF bytes.
* ToUnicode preserves ligatures/multiple Unicode scalars and surrogate pairs.
  Invalid UTF-16 becomes U+FFFD. Missing mappings are counted. Explicit glyph
  names in simple-font Differences or cleartext Type 1 encodings can fill holes
  in ToUnicode; existing ToUnicode entries always take precedence. Unknown names
  remain U+FFFD. No PostScript is executed. ActualText
  replaces marked-content text while retaining its union geometry.
* Spans preserve source order, source index, font identity, quads, and bounds.
  For two-column prose, at least five lines must share a wide gap. The
  extractor tests positions from 30% to 70% of page width and favors the
  center on ties. It skips table text when counting gaps. Adjacent Han
  characters and kana join across wrapped lines without an added space.
  Table blocks link to `tables[table_index]` and carry source span indices.
  Full-width blocks separate column reading regions; text, Markdown, and chunks
  use this shared block order.
  Raw content order is always available separately. Soft hyphens join across
  lines; joining visible hyphens requires `--join-hyphens`.
* Tables retain cell bounds and row/column spans. Ruled grids and nearby
  captioned borderless candidates are supported. Adjacent-page continuation
  requires matching headers and column geometry; source pages remain separate.
* Sessions scan page margins before iteration to label repeated headers and
  footers. Only margin signatures and the previous page's table summaries are
  retained, but the initial scan visits every page, including for a page range.
* Chunks carry document/page/block/table identity, bounds, and table row ranges.
  Text splitting counts Unicode scalars, not bytes or model tokens. The default
  target is 2,000 characters with 200-character overlap inside a prose block.
  Table chunks repeat headers and captions; indivisible large rows are marked
  `oversized`. Blocks are not combined across pages. Repeated margins are omitted.

Schema version is `1`. JSONL emits metadata followed by one record per page;
`--chunks` emits only chunk records. JSON emits a metadata object plus a pages
array. Markdown uses HTML for tables containing merged cells. Reconstructed
plain text interleaves table text and prose in block order. Non-table blocks
have a null `table_index` in JSON (UINT32_MAX in C).

## Rendering

Embedded TrueType/CFF/Type 1 fonts share the C11 font decoding and PDF advance
metrics. Rendering honors complete text matrices, character/word spacing,
horizontal scale, rise, leading, Form matrices/BBox clipping, and page geometry.
Type 1 cleartext encodings and thin filled rules are handled explicitly.

Text whose font is not embedded is drawn with a substitute: Arimo, Tinos or
Cousine for the text faces, STIX Two Math for Symbol and ZapfDingbats, Noto
Sans/Serif JP for CJK. The files are read from `fonts/` in the source tree
(CMake: `NANOPDF_FONT_DIR`; empty means none). Change that per document, before
rendering, with `npdf_fallback_font_set_dir(doc, dir)`, or register a font from
memory with `npdf_fallback_font_set(doc, face, data, size)`. WASM builds have
no font files and need the latter (`nanopdf_set_fallback_font`). Without a
substitute the text is left out. Known gaps: STIX has only 40 of the
ZapfDingbats glyphs, and CJK codes that neither `/ToUnicode` nor the Adobe-Japan1/GB1/CNS1/Korea1 collection character tables map are not
mapped. Text render modes 3 and 7 are invisible; the others are drawn filled.

`npdf_render_context_create(doc, budget)` retains font programs, Unicode maps,
and glyph bitmaps between pages. Retained allocations (excluding allocator
bookkeeping) are measured against the supplied budget; zero disables retention.
The budget does not bound the document object cache, active page processing, or
caller-owned output pixels. The batch CLI uses 32 MiB. Scale changes invalidate
glyph bitmaps. Cache keys use indirect font identity, never just resource names.

## WASM

With Emscripten activated:

```sh
emcmake cmake -S . -B build-c11-wasm -DNANOPDF_PURE_C=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-c11-wasm -j
node tests/wasm/test_c11_rag.mjs build-c11-wasm
```

This produces `nanopdf-extract.js/.wasm` and `nanopdf-c.js/.wasm`, with LTO,
filesystem support disabled, and no C++ runtime. Extraction uses size optimization;
rasterizer loops use `-O2`. The local WASM test enforces 512 KiB extraction and
1 MiB combined budgets; the character tables for Chinese, Japanese and Korean take about 200 KiB
of each. Builds do not overwrite demo artifacts unless
`-DNANOPDF_SYNC_WASM_DEMO=ON` is explicitly selected.

```js
import createModule from './nanopdf-extract.js';
import {NanoPDF} from './nanopdf.mjs'; // npdf/wasm/nanopdf.mjs
const pdf = new NanoPDF(await createModule()).open(pdfBytes);
const metadata = pdf.metadata();
for (const page of pdf.pages()) console.log(page);
const chunks = pdf.chunks(0);
pdf.close();
```

One document is open per module instance. The wrapper copies serialized results
and rendered pixels into JavaScript-owned memory before the next call can
invalidate a WASM pointer. The extraction profile explicitly rejects rendering.
Use separate module instances for independent documents/workers.

## Validation and current limits

```sh
python3 tests/c/check_rag_corpus.py build-c11/npdf-extract-text
cc -O2 -I npdf tests/c/benchmark_rag.c build-c11/libnanopdf-c.a -lm -o /tmp/bench-rag
/tmp/bench-rag data/A64FX_Microarchitecture_Manual_en_1.8.1.pdf 13 30 92 93
/tmp/bench-rag data/dcsdd.pdf 2 7 13 14
```

The local corpus gate covers all 136 A64FX pages and all 14 dcsdd pages. It checks
UTF-8/JSON, provenance indices, A64FX's 12-by-2 table on page 13 and 12-column
continuation on pages 92–93, dcsdd's 25-row and 20-row six-column tables on page 14, and rejects
page 7 plots as tables. The fixture PDFs are not bundled into new tests.
Synthetic tests cover ligatures, supplementary Unicode, malformed surrogates,
ActualText, inherited resources, transforms, metadata entities, table cells,
chunk ownership, session lifecycle, cached/uncached pixel equality, partial
ToUnicode fallback and precedence, malformed glyph names, and column/table order.

This is geometric reconstruction, not OCR or semantic understanding. Arbitrary
multi-column layouts, mathematical reading order, borderless tables without
captions, complex merged cells, and wrapped table headers still need review.
Both supplied PDFs currently report zero unmapped characters; this does not
guarantee correct semantic or mathematical reading order. No OCR or LLM
runtime is included. XMP parsing is a bounded field extractor, not a general XML
implementation. Dates retain their source representation. Rendering remains
limited for some transparency groups, arbitrary soft masks, and shadings. Cache speedups depend on shared fonts and page content; the 20% batch
speedup target has not been demonstrated consistently across both documents.

### Local measurements

Release Emscripten build measured during this change (bytes):

| Profile | WASM | gzip |
| --- | ---: | ---: |
| Extraction | 156,124 | 76,974 |
| Extraction + rendering | 321,336 | 144,096 |

Both profiles passed the Node API/lifecycle/corpus checks. Native CMake and
Meson each passed seven tests. ASan/UBSan passed the synthetic suite and the
150-page extraction gate; LeakSanitizer was disabled because the sandbox's
ptrace environment prevents it from running. Installed-header C11 compilation
and C++ parse/text differential checks also passed.

The cache benchmark now verifies pixels before timing and alternates cached and
uncached order across seven trials. Each trial starts with a new render context
and renders three passes over the four selected pages at 1.5 pixels/point,
capped at 1536 pixels. Both modes use the same warmed document object cache.
Median CPU times were A64FX: 0.360 s uncached / 0.258 s cached (28.2% faster),
and dcsdd: 1.675 s / 1.483 s (11.5% faster). Cached output matched uncached output
byte-for-byte. Retained font caches were about 1.14 MB and 0.78 MB. These are
local measurements, not performance guarantees; the 20% target remains unmet
for dcsdd.
