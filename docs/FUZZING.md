# Fuzzing the pure-C library

Harnesses live in `fuzz/` and use the libFuzzer entry point
`LLVMFuzzerTestOneInput`:

| Harness | Exercises |
| --- | --- |
| `fuzz_document.c` | open, xref/repair, object resolution, every stream filter (incl. JBIG2/CCITT/DCT), page text, search, image collection |
| `fuzz_render.c` | page 0 rasterization at 0.1 px/pt (content interpreter, paths, clipping, fonts, images, shadings) |
| `fuzz_jbig2.c` | the JBIG2 codec directly; input = `[u16 BE globals_len][globals][page stream]` |
| `fuzz_jpeg.c` | the owned JPEG (DCTDecode) decoder at full, 1/2 and 1/8 size; seeds in `fuzz/corpus/jpeg/` are small generated variants (baseline/progressive, subsampling, gray/RGB/CMYK, restart markers) |
| `fuzz_jpx.c` | the JPX (JPEG 2000) codec directly; input = a JP2 file or raw J2K codestream. Seeds in `fuzz/corpus/jpx/` come from `scripts/gen-jpx-fixtures.sh` |
| `fuzz_sfnt.c` | the checks in front of stb_truetype (`npdf-sfnt.c`): input = a TrueType or OpenType-CFF font, loaded and drawn as the renderer does, then cut down and embedded by the writer (`npdf-font-subset.c`); CFF and Type 1 fonts are also trimmed by glyph name (`npdf-type1-trim.c`), what follows `eexec` being taken as plain text |
| `fuzz_fdf.c` | FDF import: input = an FDF file that fills a small built-in form; the result must open again |
| `fuzz_pdfa.c` | the PDF/A checker for parts 1 to 3, with the document seeds |
| `fuzz_pages.c` | copying pages: the result must open undamaged, have the pages asked for and be good for copying again |
| `fuzz_redact.c` | removing what is in two areas of page 0: the result must open undamaged with as many pages, and have no character or comment left there |
| `fuzz_marks.c` | adding every kind of mark to page 0, at places and with texts from the last 64 bytes: the update must open, and the page must have all of them |
| `fuzz_changes.c` | what was changed after signing: the file up to each `%%EOF`, compared to all of it |
| `fuzz_pkcs12.c` | reading certificate files (.p12) and signing with them; selector bit `0x40` selects PEM RSA private-key parsing via `nc_rsa_parse_privkey_pem` (password `"test"` when bit 0 is clear, `""` when bit 0 is set) |
| `fuzz_shrink.c` | making PDFs smaller: the result must open, keep its pages and shrink again |
| `fuzz_export.c` | page 0 as SVG or as a canvas script (by input size), limited to 16 MB of output |
| `fuzz_xmp.c` | XMP metadata: what is read must be written so that it reads the same again |
| `fuzz_cms.c` | checking signatures: input = the CMS signature of a small file, or the answer of a timestamp authority |
| `fuzz_revocation.c` | revocation lists and OCSP responses: input = two certificates and what is said about the second |

## Replay (always on, every build)

With `NANOPDF_BUILD_TESTS=ON`, each harness is linked with
`fuzz/replay_main.c` and registered as a ctest: all 18 of
`npdf_fuzz_replay_{document,render,jbig2,jpx,jpeg,sfnt,fdf,pdfa,xmp,shrink,export,pages,redact,marks,changes,cms,revocation,pkcs12}`.
`revocation` is skipped in Safe-C builds (plain C, `cmake/nanopdf-c-tests.cmake`).
The tests replay the seed corpus: the PDF seed set (`data/*.pdf`,
`tests/fixtures/{visual,jbig2,jpx,forms}/*.pdf` and `fuzz/corpus/document/*`)
feeds `document render pdfa shrink export pages redact marks changes` (with
`data/` excluded for `shrink`, `pages` and `redact`); the other 9
(`jbig2 jpx jpeg sfnt fdf xmp cms revocation pkcs12`) use
`fuzz/corpus/<name>/*`, and `pkcs12` includes the PEM mode seeds
`pem-pkcs8`, `pem-pkcs1` and `pem-pbes2-aes`. All `file(GLOB)` seed lists use
`CONFIGURE_DEPENDS`, so adding a seed re-runs replay without manual reconfiguration.

In the **Safe-C build** the replay runs under Safe-C's runtime bounds and
nullability checks. A panic there fails the test. On its first run this
replay found six bounds bugs on empty or zero-length data. They made the Safe-C
build panic on most real PDFs.

## libFuzzer (clang)

safecc ships no fuzzer runtime, so fuzz with a regular clang (ASan + UBSan):

```bash
cmake -S . -B build-fuzz -DNANOPDF_PURE_C=ON -DNANOPDF_BUILD_TESTS=OFF \
  -DNANOPDF_BUILD_FUZZERS=ON -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build build-fuzz --target npdf-fuzzers -j
```

Run libFuzzer on a scratch copy of seeds outside the repo (libFuzzer writes new
corpus inputs into its first corpus directory, which would otherwise add
untracked files to `fuzz/corpus/`):

```bash
for d in document jbig2 jpx jpeg sfnt fdf xmp cms revocation pkcs12; do
  mkdir -p "/tmp/npdf-corpus/$d" && cp "fuzz/corpus/$d"/* "/tmp/npdf-corpus/$d/"
done
for d in pdfa shrink export pages redact marks changes; do
  mkdir -p "/tmp/npdf-corpus/$d" && cp data/*.pdf fuzz/corpus/document/* "/tmp/npdf-corpus/$d/"
done
for h in document pdfa shrink export pages redact marks changes; do
  ./build-fuzz/npdf_fuzz_$h "/tmp/npdf-corpus/$h" -timeout=10 -rss_limit_mb=4096 -max_len=1048576
done
./build-fuzz/npdf_fuzz_jbig2 /tmp/npdf-corpus/jbig2 -timeout=10
./build-fuzz/npdf_fuzz_jpx /tmp/npdf-corpus/jpx -timeout=10 -max_len=65536
./build-fuzz/npdf_fuzz_jpeg /tmp/npdf-corpus/jpeg -timeout=10 -max_len=16384
./build-fuzz/npdf_fuzz_sfnt /tmp/npdf-corpus/sfnt -timeout=10 -max_len=16384
./build-fuzz/npdf_fuzz_fdf /tmp/npdf-corpus/fdf -timeout=10 -max_len=16384
./build-fuzz/npdf_fuzz_xmp /tmp/npdf-corpus/xmp -timeout=10 -max_len=16384
./build-fuzz/npdf_fuzz_cms /tmp/npdf-corpus/cms -timeout=10 -max_len=8192
./build-fuzz/npdf_fuzz_revocation /tmp/npdf-corpus/revocation -timeout=10 -max_len=8192
./build-fuzz/npdf_fuzz_pkcs12 /tmp/npdf-corpus/pkcs12 -timeout=10 -max_len=65536
```

The JPX harness is slow (about 20 runs/s under ASan on 64 KB inputs), so it
needs long runs; the session that added it ran 10 minutes (about 12k inputs)
clean after the four fixes below.

Two UBSan checks (`shift-base`, `float-cast-overflow`) are off for the vendored
stb_truetype only; see the comment in `cmake/nanopdf-c-tests.cmake`. `trace-cmp` value
profiling is off for vendored `miniz.c` in `nanopdf-c-fuzz` (edge coverage and
ASan/UBSan stay on) because its LZ77 match loop otherwise spends most cycles in
trace-cmp hooks on multi-MB streams.

When a crash, leak or timeout is found:

1. Fix it.
2. Copy the reproducer into `fuzz/corpus/<harness>/regress-<what>`.
3. Confirm the replay ctest passes in both `build-pure` and `build-safe-c`.

## Findings so far

| Reproducer | Bug | Fix |
| --- | --- | --- |
| `document/regress-imap-iter-hang-{1,2}.pdf` | xref repair: `while (npdf_imap_first(...))` re-started the iteration every pass, so the catalog search and the object-count loop never terminated (more than 2 minutes on a 1.6 KB file) | proper `first`/`++slot`/`next` iteration (`npdf-document.c`) |
| `document/seed-encrypted-*.pdf` | Safe-C build only: listing the images of a page stopped the program at any image with a palette, whose pointer counted as one byte | `npdf-image.c` gives the palette its size |
| `document/regress-shrink-wrong-root.pdf` | a trailer whose `/Root` is wrong: the loader finds the catalog, but `npdf_shrink` followed the trailer and wrote a file without pages | `npdf_shrink` starts from the catalog the loader found |
| `document/regress-strings-labels.pdf` | Safe-C build only: annotation text, destination names and page labels were measured before they were written, which could stop the program | `npdf_new_string` copies first |
| `document/regress-cff-dict-loop.pdf` | a byte without a meaning in the Top DICT of a CFF font was read forever; an exponent could also ask for billions of steps | `npdf_cff_parse` stops at such a byte and limits exponents |
| `document/regress-sfnt-{table,glyph}-bounds.pdf` | stb_truetype follows table offsets and glyph data without checking them, so a damaged embedded font read past its buffer | `npdf_sfnt_prepare` before loading, `npdf_sfnt_glyph_ok` before drawing (`npdf-sfnt.c`) |
| `sfnt/regress-off-curve-last-contour` | stb_truetype reads the point after a contour that starts off-curve, also when it is the glyph's last point | such glyphs are not drawn |
| `sfnt/regress-cff-bounds-{1,2,3}` | stb_truetype takes every CFF table to be 512 MB long, so damaged offsets read anywhere behind the font | `npdf-sfnt.c` follows its CFF parser with the real length first, and limits charstring length |
| `sfnt/regress-cff-subr-bomb` | nested CFF subroutines multiply into hundreds of millions of operators (hand-made, not found by fuzzing) | `npdf_sfnt_glyph_ok` stops after 200,000 |
| `sfnt/regress-overlapping-tables-{1,2}` | `npdf_sfnt_prepare` lowers counts in the font, which changed table offsets it had already checked when tables overlap | it checks again after a change |
| `jbig2/regress-mq-marker-16m-rows` | MQ arithmetic decoder kept decoding fill bits at the end-of-data marker: a 16M-row region from 90 bytes took 40 s | stop after 2^22 decisions past the marker, 8× what a valid stream can need (`npdf-jbig2.c`) |
| `jbig2/regress-compose-int32-truncation` | region composition clipped a 64-bit page offset through `int32_t`, so the origin wrapped and the loop crawled over the whole out-of-page span (11 s) | 64-bit clipping in `npdf_jbig2_image_compose_from` |
| `jpx/regress-bitdepth-shift` | SIZ bit depth above 31 reached a 32-bit shift in sample conversion (UB) | reject components deeper than 16 bits at SIZ (coefficients are int32 in 24.8 fixed point); shifts guarded (`npdf-jpx.c`) |
| `jpx/regress-duplicate-siz-leak` | a second SIZ marker reallocated `components` but overwrote the per-component COD/QCD/RGN tables, leaking them | reject a duplicate SIZ (T.800 A.5.1 allows one) |
| `jpx/regress-siz-huge-alloc` | untrusted SIZ dimensions asked for an 11.7 GB output buffer | cap width × height × components at `NPDF_JPX_MAX_SAMPLES` (100M, as in `npdf-image.c`) |
| `jpx/regress-lblock-shift` | packet-header length fields grow with Lblock on every packet; a corrupt stream asked for a 32+ bit field (signed shift overflow) | fields wider than 31 bits mark the header malformed |
| `document/regress-function-type-leak.pdf` | an unsupported `/FunctionType` (and a calculator function without a program) returned before freeing the parsed `/Domain`/`/Range` | go through the common failure path (`npdf-function.c`) |
| `document/regress-clip-edge-scratch-uaf.pdf` | clip-mask filling freed the path's cached edge buffer on early exits; the next clip or fill used freed memory | the buffer belongs to the path; stop freeing it (`npdf_fill_mask`) |
| `document/regress-radial-short-coords.pdf` | a radial shading with 4 `/Coords` passed the check meant for axial and the painter read entries 4 and 5 (NULL) | radial needs 6 |
| `document/regress-content-array-leak.pdf` | a content-stream array whose element failed to parse returned without freeing the elements already read | free the partial array on failure (`npdf-content.c`) |
| `document/regress-kids-dag-collect.pdf` | `/Kids [2 0 R 2 0 R]`: the page-index collector (`npdf_collect_page_objects`) re-walked repeated kids, 2^depth work (>50 s for 1.6 KB) | skip visited kids, the same rule `npdf_pages_walk` already used |
| `document/regress-mesh-huge-extent.pdf` | a Coons/tensor mesh patch with enormous device-space extent overflowed `(int)ceil(extent / 3.0)` when choosing the subdivision count (float-to-int UB, UBSan) | clamp in `double` before converting; NaN takes the minimum |
| `jpeg/regress-idct-overflow` | corrupt coefficients overflowed the integer IDCT (signed overflow, UBSan) | IDCT in `uint32_t` (wraps exactly like stb's `int`, no UB) |
| `jpeg/regress-huge-progressive-header` | a 1.1 KB progressive JPEG declaring 65501x239x4 (62M samples) decoded garbage for 18 s under ASan | reject headers claiming more than 64x the blocks the input can encode; DC-only blocks skip the IDCT |
| `document/regress-type4-inputs.pdf` | `npdf_function_eval` takes no counts; an axial shading passed 1 input to a calculator function whose `/Domain` declared 2, and `eval_type4` read past the caller's stack array (ASan, render harness) | `npdf_function_eval_n` pads/clips through function-sized scratch; all library callers use it |
| `document/regress-flate-ratio.pdf` | miniz loops on an out-of-window deflate distance, emitting output without consuming input; the inflate loop grew to the 256 MiB cap (5 s per stream, 12 s instrumented) | stop once output exceeds the deflate expansion bound, 1100:1 + 64 KiB (`npdf-flate.c`); `nanopdf_c11_flate` |
| `document/regress-tile-clip-leak.pdf`, `document/regress-tile-image-leak.pdf` | the tiling-pattern renderer freed only part of its state: a tile that set a clip or drew a Flate image leaked on every use (found by reading, confirmed with LSan) | pages and tiles share `npdf_renderer_release` (`npdf-render.c`) |
| `document/regress-stroke-huge-coords.pdf` | stroking a segment with device coordinates outside the range of `int` converted them with `(int)floor(...)` (float-to-int UB, UBSan) | clamp the bounding box to the framebuffer in `double` first (`npdf_stroke_path`) |
| `document/regress-image-decode-range.pdf` | exporting an image whose `/Decode` leads outside 0..1 converted out-of-range colors to bytes (float-to-int UB, UBSan) | clamp decoded components (`npdf_unit` in `npdf-image.c`) |
| `document/regress-dash-count.pdf` | a pen 1e9 units wide made a fine dash pattern visible for 1e8 units: 48 s spent on dashes, most of them off the page | limit dashes per path, then draw solid (`NPDF_OUTLINE_MAX_DASHES`) |
| `document/regress-font-no-name.pdf` | cutting down a font without a `/BaseFont` followed a null pointer | check that the entry is there |
| `document/regress-mesh-overpaint.pdf` | damaged coordinates made thousands of page-sized triangles in a mesh gradient: 30 s | visit only pixels in the triangle, and limit the pixels a mesh may paint |
| Safe-C replay (seed PDFs) | zero-length buffers converted to single-element pointers: empty password, empty filter output, empty page text, empty content stream, empty stream data, empty parser input | targeted fixes in security, document, text, object and parser |
| `jpx/regress-decomposition-levels.j2k` | COD decomposition levels above 30 reached shifts/divisors beyond 32 bits (`1 << (num_levels - r)` UBSan shift error) | reject `num_decomp_levels > 30` in tile-component setup (`npdf-jpx.c`; guard in `154b98c`, seed added now) |
| `pkcs12/pem-pkcs8`, `pkcs12/pem-pkcs1`, `pkcs12/pem-pbes2-aes` (also `ncrypto` UBSan tests) | `nc_rsa.c` `pem_to_der` base64 loop accumulated in signed `int val` (`val << 6` signed-shift UB on normal PEM bodies); `ncrypto` UBSan suite also found signed-shift UB in `nc_x25519.c` `car25519` and `test_pkcs12.c` base64 `acc` | accumulate in `uint32_t` (`nc_rsa.c`, `test_pkcs12.c`) and shift via `uint64_t` (`nc_x25519.c`); PEM mode in `fuzz_pkcs12` and `ncrypto-ubsan` CI job |
| `document/regress-shrink-large-stream-deflate.pdf` (not in git: 1 MiB prefix of `pdfa_font_encoding.pdf`; libFuzzer `timeout` artifact) | multi-MB decoded image streams were deflated twice per pass (plain and PNG-filtered rows) at miniz level 10 (1500 lazy probes), and `fuzz_shrink` runs `npdf_shrink` twice: 107 s user CPU for one unit, libFuzzer `-timeout=10` timeout | streams over 1 MiB decoded get one level-4 pass (16 probes) without the second PNG-filter pass (`pack_stream` in `npdf-shrink.c`), and `trace-cmp` is disabled on vendored `miniz.c` in the fuzz build: same unit now runs in ~2.4 s CPU |
