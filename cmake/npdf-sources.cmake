# Shared manifest for the pure C11 profiles. Reader code does not depend on
# font rasterizers, image codecs, writing, C++ runtime, or embedded fonts.
#
# Vendored third-party C (miniz, ttf_parse, rasterize, ncrypto) is listed
# separately so safe-c builds can compile it with a host C compiler (safecc
# forces safe-c checks; those sources are not ported).
set(NPDF_READER_SOURCES_OWNED
  npdf/internal/npdf-log.c npdf/internal/npdf-stream.c
  npdf/internal/npdf-imap.c npdf/internal/npdf-object.c
  npdf/internal/npdf-parser.c npdf/internal/npdf-content.c
  npdf/internal/npdf-filter.c npdf/internal/npdf-flate.c
  npdf/internal/npdf-security.c npdf/internal/npdf-document.c
  npdf/internal/npdf-text-util.c npdf/internal/npdf-cmap.c npdf/internal/npdf-font.c
  npdf/internal/npdf-text.c npdf/internal/npdf-layout.c
  npdf/internal/npdf-rag.c npdf/internal/npdf-attachments.c
  npdf/internal/npdf-structure.c npdf/internal/npdf-lost-font.c
  npdf/internal/npdf-fallback-font.c
  npdf/internal/npdf-forms.c
  npdf/internal/npdf-annot-write.c
  npdf/internal/npdf-sign.c npdf/internal/npdf-dss.c npdf/internal/npdf-xml.c
  npdf/internal/npdf-xmp.c npdf/internal/npdf-pdfa.c npdf/internal/npdf-icc.c
  npdf/internal/npdf-shrink.c npdf/internal/npdf-jpeg-write.c
  npdf/internal/npdf-pages.c
  npdf/internal/npdf-changes.c npdf/internal/npdf-redact.c)
# Image codecs ported from PDFium/OpenJPEG-style C (JBIG2, JPX) are nanopdf
# code but NOT yet Safe-C-annotated ("pending Safe-C port"); they build with
# the host compiler in safe-c mode, like vendored code. Safe-C callers see only
# the annotated npdf-*-api.h entry points. Fuzzed (fuzz/) as mitigation.
set(NPDF_CODEC_SOURCES_PENDING_SAFE_C
  npdf/internal/npdf-codec.c npdf/internal/npdf-jbig2.c npdf/internal/npdf-jpx.c)
set(NPDF_READER_SOURCES_VENDORED
  ncrypto/src/nc_aes.c ncrypto/src/nc_hash.c src/third_party/miniz.c)
set(NPDF_READER_SOURCES ${NPDF_READER_SOURCES_OWNED} ${NPDF_READER_SOURCES_VENDORED})

set(NPDF_RASTER_SOURCES_OWNED
  npdf/internal/npdf-ccitt.c npdf/internal/npdf-cff.c
  npdf/internal/npdf-image.c npdf/internal/npdf-dct.c npdf/internal/npdf-jpeg.c
  npdf/internal/npdf-color.c
  npdf/internal/npdf-function.c npdf/internal/npdf-type1.c
  npdf/internal/npdf-render.c npdf/internal/npdf-sfnt.c
  npdf/internal/npdf-annot-appearance.c
  npdf/internal/npdf-stroke.c npdf/internal/npdf-vector.c
  npdf/internal/npdf-layers.c npdf/internal/npdf-text-page.c
  # Instantiates stb_truetype (legacy-pragma header). Builds under safecc as
  # long as stbtt__buf::data stays unannotated: a __counted_by on it crashes
  # Safe C 0.5.25 (issues/safe-c/001, local draft).
  npdf/internal/npdf-truetype.c)
set(NPDF_RASTER_SOURCES_VENDORED
  ${NPDF_CODEC_SOURCES_PENDING_SAFE_C}
  src/third_party/ttf_parse.c src/third_party/rasterize.c)
set(NPDF_RASTER_SOURCES ${NPDF_RASTER_SOURCES_OWNED} ${NPDF_RASTER_SOURCES_VENDORED})
