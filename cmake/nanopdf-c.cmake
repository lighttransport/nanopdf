# Standalone C11 build (NANOPDF_PURE_C=ON). Needs only a C11 compiler.
# NANOPDF_C_ONLY=ON narrows the build to the nanopdf-c library (native:
# libnanopdf-c.a; wasm: nanopdf-c.js/.wasm) without extraction/signing/CLI/tests.

include(${PROJECT_SOURCE_DIR}/cmake/npdf-sources.cmake)

option(NANOPDF_BUILD_WASM "Build standalone WASM modules" ${EMSCRIPTEN})
option(NANOPDF_BUILD_TESTS "Build C11 tests" ${BUILD_TESTING})
option(NANOPDF_SYNC_WASM_DEMO "Copy built WASM artifacts into the demo" OFF)
option(NANOPDF_SAFE_C "Build the pure-C library with Safe-C (safecc) checks" OFF)
option(NANOPDF_NO_RENDER "Leave out the page rasterizer and image codecs" OFF)
option(NANOPDF_NO_EDIT "Leave out writer, redaction, forms and page-edit modules" OFF)
option(NANOPDF_NO_PDFA "Leave out PDF/A validation" OFF)
option(NANOPDF_NO_CMAP_COLLECTIONS "Leave out predefined CJK CMaps and glyph collections" OFF)
option(NANOPDF_NO_JPX "Leave out the JPEG 2000 decoder" OFF)
option(NANOPDF_NO_JBIG2 "Leave out the JBIG2 decoder" OFF)
set(NPDF_HOST_C_COMPILER "" CACHE FILEPATH
  "Host C compiler for vendored third-party TUs when NANOPDF_SAFE_C=ON (safecc forces safe-c)")

if(NANOPDF_C_ONLY)
  set(NANOPDF_BUILD_TESTS OFF CACHE BOOL "Build C11 tests" FORCE)
  set(NANOPDF_BUILD_FUZZERS OFF CACHE BOOL "Build libFuzzer harnesses for the pure-C library" FORCE)
endif()

# Without a build type CMake compiles with no optimization at all, which makes
# rendering about 5x slower. WASM targets set their own size flags.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES AND NOT EMSCRIPTEN)
  message(STATUS "No CMAKE_BUILD_TYPE given: using RelWithDebInfo")
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# Auto-detect safe-c compiler.
set(NPDF_IS_SAFE_C FALSE)
if(CMAKE_C_COMPILER MATCHES "safecc" OR NANOPDF_SAFE_C)
  set(NPDF_IS_SAFE_C TRUE)
  # safecc is an unknown compiler to CMake, so Ninja cannot relink on install.
  set(CMAKE_BUILD_WITH_INSTALL_RPATH TRUE)
  # CMake does not recognize safecc as Clang. Track header changes for ABI tags.
  if(NOT CMAKE_DEPFILE_FLAGS_C)
    set(CMAKE_DEPFILE_FLAGS_C "-MD -MT <DEP_TARGET> -MF <DEP_FILE>")
  endif()
endif()

function(npdf_configure_c target)
  if(NOT target STREQUAL "nanopdf-c")
    target_include_directories(${target} PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/npdf>
    $<INSTALL_INTERFACE:include/nanopdf>
    PRIVATE ${PROJECT_SOURCE_DIR}/ncrypto/include ${PROJECT_SOURCE_DIR}/third_party/npdf)
  endif()
  if(NOT MSVC)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    if(NOT NPDF_IS_SAFE_C)
      target_compile_options(${target} PRIVATE -ffunction-sections -fdata-sections)
      if(NOT EMSCRIPTEN AND NOT APPLE)
        target_link_options(${target} PUBLIC -Wl,--gc-sections)
      endif()
    endif()
    if(NPDF_IS_SAFE_C)
      # Safe-C keywords (_Owned, _Nullable, [[...]] annotations) are reported as
      # dialect extensions under -Wpedantic; that is noise, not a safety signal.
      target_compile_options(${target} PRIVATE -Wno-c23-extensions -Wno-nullability-extension)
      # CMake does not know safecc, so its per-build-type flags are empty.
      # Bounds checks stay on at -O2.
      target_compile_options(${target} PRIVATE $<$<NOT:$<CONFIG:Debug>>:-O2>)
    endif()
    target_link_libraries(${target} PUBLIC m)
    if(NOT EMSCRIPTEN AND NOT NPDF_IS_SAFE_C)
      find_package(OpenMP QUIET)
      if(OpenMP_C_FOUND)
        target_compile_options(${target} PRIVATE -fopenmp)
        target_link_libraries(${target} PUBLIC OpenMP::OpenMP_C)
      endif()
    endif()
    if(SANITIZE_ADDRESS)
      target_compile_options(${target} PUBLIC -fsanitize=address -fno-omit-frame-pointer)
      target_link_options(${target} PUBLIC -fsanitize=address)
    endif()
    if(SANITIZE_UNDEFINED)
      target_compile_options(${target} PUBLIC -fsanitize=undefined -fno-omit-frame-pointer)
      target_link_options(${target} PUBLIC -fsanitize=undefined)
    endif()
  endif()
  if(EMSCRIPTEN)
    target_compile_options(${target} PRIVATE -Oz -flto -sUSE_ZLIB=1)
    target_compile_definitions(${target} PRIVATE NPDF_USE_SYSTEM_ZLIB=1)
    target_link_options(${target} PUBLIC -flto -sUSE_ZLIB=1)
  endif()
endfunction()

# When building with Safe-C (safecc), vendored third-party C sources are not
# ported to Safe-C annotations. safecc forces safe-c checks, so compile those
# TUs with a host C compiler and link the resulting objects.
if(NPDF_IS_SAFE_C)
  if(NOT NPDF_HOST_C_COMPILER)
    find_program(_npdf_host_cc NAMES cc clang gcc)
    set(NPDF_HOST_C_COMPILER "${_npdf_host_cc}")
  endif()
  if(NOT NPDF_HOST_C_COMPILER)
    message(FATAL_ERROR "NANOPDF_SAFE_C=ON requires a host C compiler for vendored TUs (set NPDF_HOST_C_COMPILER)")
  endif()
  message(STATUS "Safe-C build: using ${CMAKE_C_COMPILER} for nanopdf-owned C, ${NPDF_HOST_C_COMPILER} for vendored TUs")
  set(_reader_objs "")
  set(_raster_objs "")
  set(_npdf_vendored_srcs ${NPDF_READER_SOURCES_VENDORED} ${NPDF_RASTER_SOURCES_VENDORED})
  file(GLOB _npdf_vendored_headers ${PROJECT_SOURCE_DIR}/ncrypto/include/ncrypto/*.h
    ${PROJECT_SOURCE_DIR}/npdf/internal/*.h ${PROJECT_SOURCE_DIR}/third_party/npdf/*.h)
  foreach(_src ${_npdf_vendored_srcs})
    get_filename_component(_name ${_src} NAME_WE)
    get_filename_component(_abs ${PROJECT_SOURCE_DIR}/${_src} ABSOLUTE)
    set(_obj ${CMAKE_CURRENT_BINARY_DIR}/npdf_vendored_${_name}.o)
    add_custom_command(OUTPUT ${_obj}
      COMMAND ${NPDF_HOST_C_COMPILER} -O2 -fPIC -std=c11
        -DNANOPDF_PURE_C=1
        -I${PROJECT_SOURCE_DIR}/npdf
        -I${PROJECT_SOURCE_DIR}/npdf/internal
        -I${PROJECT_SOURCE_DIR}/ncrypto/include
        -I${PROJECT_SOURCE_DIR}/third_party/npdf
        -c ${_abs} -o ${_obj}
      DEPENDS ${_abs} ${_npdf_vendored_headers}
      COMMENT "Host-CC (vendored, safe-c build) ${_src}"
      VERBATIM)
    if(_src IN_LIST NPDF_READER_SOURCES_VENDORED)
      list(APPEND _reader_objs ${_obj})
    else()
      list(APPEND _raster_objs ${_obj})
    endif()
  endforeach()
  set(NPDF_READER_SOURCES_EFFECTIVE ${NPDF_READER_SOURCES_OWNED} ${_reader_objs})
  set(NPDF_RASTER_SOURCES_EFFECTIVE ${NPDF_RASTER_SOURCES_OWNED} ${_raster_objs})
else()
  set(NPDF_READER_SOURCES_EFFECTIVE ${NPDF_READER_SOURCES})
  set(NPDF_RASTER_SOURCES_EFFECTIVE ${NPDF_RASTER_SOURCES})
endif()

# Plain C (no Safe-C annotations) as a library; host-compiled in Safe-C builds.
function(npdf_add_plain_c_library target)
  if(NPDF_IS_SAFE_C)
    set(_objs "")
    file(GLOB _headers ${PROJECT_SOURCE_DIR}/ncrypto/include/ncrypto/*.h ${PROJECT_SOURCE_DIR}/tests/c/*.h)
    foreach(_src ${ARGN})
      get_filename_component(_name ${_src} NAME_WE)
      set(_abs ${PROJECT_SOURCE_DIR}/${_src})
      set(_obj ${CMAKE_CURRENT_BINARY_DIR}/${target}_${_name}.o)
      add_custom_command(OUTPUT ${_obj}
        COMMAND ${NPDF_HOST_C_COMPILER} -O2 -fPIC -std=c11
          -I${PROJECT_SOURCE_DIR}/ncrypto/include -I${PROJECT_SOURCE_DIR}/tests/c
          -c ${_abs} -o ${_obj}
        DEPENDS ${_abs} ${_headers}
        COMMENT "Host-CC (plain C) ${_src}"
        VERBATIM)
      list(APPEND _objs ${_obj})
    endforeach()
    add_library(${target} STATIC ${_objs})
    set_target_properties(${target} PROPERTIES LINKER_LANGUAGE C)
  else()
    add_library(${target} STATIC ${ARGN})
    target_include_directories(${target} PRIVATE
      ${PROJECT_SOURCE_DIR}/ncrypto/include ${PROJECT_SOURCE_DIR}/tests/c)
  endif()
endfunction()

if(NANOPDF_NO_RENDER)
  list(REMOVE_ITEM NPDF_RASTER_SOURCES_EFFECTIVE
    npdf/internal/npdf-ccitt.c npdf/internal/npdf-cff.c npdf/internal/npdf-image.c
    npdf/internal/npdf-dct.c npdf/internal/npdf-jpeg.c npdf/internal/npdf-color.c
    npdf/internal/npdf-function.c npdf/internal/npdf-type1.c npdf/internal/npdf-render.c
    npdf/internal/npdf-sfnt.c npdf/internal/npdf-annot-appearance.c
    npdf/internal/npdf-stroke.c npdf/internal/npdf-vector.c
    npdf/internal/npdf-truetype.c npdf/internal/npdf-codec.c
    npdf/internal/npdf-jbig2.c npdf/internal/npdf-jpx.c
    third_party/npdf/ttf_parse.c third_party/npdf/rasterize.c)
  add_compile_definitions(NPDF_NO_RENDER=1 NPDF_NO_IMAGES=1)
endif()
if(NANOPDF_NO_EDIT)
  list(REMOVE_ITEM NPDF_READER_SOURCES_EFFECTIVE
    npdf/internal/npdf-forms.c npdf/internal/npdf-annot-write.c
    npdf/internal/npdf-dss.c npdf/internal/npdf-shrink.c
    npdf/internal/npdf-jpeg-write.c npdf/internal/npdf-pages.c
    npdf/internal/npdf-changes.c npdf/internal/npdf-redact.c)
  list(REMOVE_ITEM NPDF_WRITER_SOURCES
    npdf/internal/npdf-writer.c npdf/internal/npdf-font-subset.c
    npdf/internal/npdf-type1-trim.c)
  list(REMOVE_ITEM NPDF_RASTER_SOURCES_EFFECTIVE npdf/internal/npdf-annot-appearance.c)
  add_compile_definitions(NPDF_NO_EDIT=1)
endif()
if(NANOPDF_NO_PDFA)
  list(REMOVE_ITEM NPDF_READER_SOURCES_EFFECTIVE npdf/internal/npdf-pdfa.c)
  add_compile_definitions(NPDF_NO_PDFA=1)
endif()
if(NANOPDF_NO_CMAP_COLLECTIONS)
  add_compile_definitions(NPDF_NO_CMAP_COLLECTIONS=1)
endif()
if(NANOPDF_NO_JPX)
  list(REMOVE_ITEM NPDF_RASTER_SOURCES_EFFECTIVE npdf/internal/npdf-jpx.c)
  add_compile_definitions(NPDF_NO_JPX=1)
endif()
if(NANOPDF_NO_JBIG2)
  list(REMOVE_ITEM NPDF_RASTER_SOURCES_EFFECTIVE npdf/internal/npdf-jbig2.c)
  add_compile_definitions(NPDF_NO_JBIG2=1)
endif()

npdf_add_core(${NPDF_READER_SOURCES_EFFECTIVE} ${NPDF_RASTER_SOURCES_EFFECTIVE})
add_library(nanopdf ALIAS nanopdf-c)
npdf_configure_c(nanopdf-c)

add_library(nanopdf-extract-core STATIC ${NPDF_READER_SOURCES_EFFECTIVE})
target_compile_definitions(nanopdf-extract-core PRIVATE NPDF_NO_IMAGES=1)
npdf_configure_c(nanopdf-extract-core)

# Signing with a certificate file (npdf-sign-pkcs12.h) and checking signatures
# (npdf-sign-verify.h), apart from nanopdf-c so that the core carries no
# public-key code.
npdf_add_plain_c_library(npdf-sign-crypto ${NPDF_SIGN_CRYPTO_SOURCES})
target_link_libraries(npdf-sign-crypto PUBLIC nanopdf-c) # AES and hashes
add_library(nanopdf-c-sign STATIC ${NPDF_SIGN_SOURCES})
npdf_configure_c(nanopdf-c-sign)
target_link_libraries(nanopdf-c-sign PUBLIC npdf-sign-crypto nanopdf-c)

# Substitute fonts for text that is not embedded (npdf-fallback-font.h).
if(EMSCRIPTEN)
  set(NANOPDF_FONT_DIR "" CACHE PATH "Default fallback font directory (empty: none)")
else()
  set(NANOPDF_FONT_DIR "${PROJECT_SOURCE_DIR}/fonts" CACHE PATH
    "Default fallback font directory (empty: none)")
endif()
set_source_files_properties(npdf/internal/npdf-fallback-font.c PROPERTIES
  COMPILE_DEFINITIONS "NPDF_DEFAULT_FONT_DIR=\"${NANOPDF_FONT_DIR}\"")

if(EMSCRIPTEN)
  include(cmake/nanopdf-c-wasm.cmake)
else()
  include(cmake/nanopdf-c-native.cmake)
endif()
