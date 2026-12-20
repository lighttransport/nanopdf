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
  npdf/internal/npdf-text-util.c npdf/internal/npdf-font.c
  npdf/internal/npdf-text.c npdf/internal/npdf-layout.c
  npdf/internal/npdf-rag.c)
set(NPDF_READER_SOURCES_VENDORED
  ncrypto/src/nc_aes.c ncrypto/src/nc_hash.c src/third_party/miniz.c)
set(NPDF_READER_SOURCES ${NPDF_READER_SOURCES_OWNED} ${NPDF_READER_SOURCES_VENDORED})

set(NPDF_RASTER_SOURCES_OWNED
  npdf/internal/npdf-ccitt.c npdf/internal/npdf-cff.c
  npdf/internal/npdf-image.c npdf/internal/npdf-dct.c
  npdf/internal/npdf-color.c
  npdf/internal/npdf-function.c npdf/internal/npdf-type1.c
  npdf/internal/npdf-render.c)
# npdf-truetype.c instantiates the vendored stb_truetype implementation
# (header marked safe-c legacy); compile it with the host C compiler like the
# other vendored sources.
set(NPDF_RASTER_SOURCES_VENDORED
  npdf/internal/npdf-truetype.c
  src/third_party/ttf_parse.c src/third_party/rasterize.c)
set(NPDF_RASTER_SOURCES ${NPDF_RASTER_SOURCES_OWNED} ${NPDF_RASTER_SOURCES_VENDORED})
