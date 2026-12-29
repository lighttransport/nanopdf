include(${PROJECT_SOURCE_DIR}/cmake/npdf-sources.cmake)
option(NANOPDF_BUILD_WASM "Build standalone WASM modules" ${EMSCRIPTEN})
option(NANOPDF_BUILD_TESTS "Build C11 tests" ${BUILD_TESTING})
option(NANOPDF_SYNC_WASM_DEMO "Copy built WASM artifacts into the demo" OFF)
option(NANOPDF_SAFE_C "Build the pure-C library with Safe-C (safecc) checks" OFF)
set(NPDF_HOST_C_COMPILER "" CACHE FILEPATH
  "Host C compiler for vendored third-party TUs when NANOPDF_SAFE_C=ON (safecc forces safe-c)")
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

add_library(nanopdf-extract-core STATIC ${NPDF_READER_SOURCES_EFFECTIVE})
target_compile_definitions(nanopdf-extract-core PRIVATE NPDF_NO_IMAGES=1)
npdf_configure_c(nanopdf-extract-core)

npdf_add_core(${NPDF_READER_SOURCES_EFFECTIVE} ${NPDF_RASTER_SOURCES_EFFECTIVE})
add_library(nanopdf ALIAS nanopdf-c)
npdf_configure_c(nanopdf-c)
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

# Signing with a certificate file (npdf-sign-pkcs12.h) and checking signatures
# (npdf-sign-verify.h), apart from nanopdf-c so
# that the core carries no public-key code.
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
  # Keep the pixel loops optimized for throughput without forcing the reader
  # and Unicode/layout code to carry the O2/O3 size cost.
  set_source_files_properties(${NPDF_RASTER_SOURCES_EFFECTIVE} PROPERTIES COMPILE_OPTIONS "-O2")
  foreach(profile IN ITEMS c extract)
    add_executable(nanopdf-${profile}-wasm npdf/wasm/npdf-wasm-api.c)
    if(profile STREQUAL "extract")
      target_link_libraries(nanopdf-${profile}-wasm PRIVATE nanopdf-extract-core)
      target_compile_definitions(nanopdf-${profile}-wasm PRIVATE NPDF_NO_RENDER=1)
    else()
      target_link_libraries(nanopdf-${profile}-wasm PRIVATE nanopdf-c)
    endif()
    set_target_properties(nanopdf-${profile}-wasm PROPERTIES OUTPUT_NAME nanopdf-${profile} SUFFIX .js)
    target_compile_options(nanopdf-${profile}-wasm PRIVATE -Oz -flto)
    target_link_options(nanopdf-${profile}-wasm PRIVATE -Oz -flto --no-entry
      -sMODULARIZE=1 -sEXPORT_ES6=1 -sALLOW_MEMORY_GROWTH=1 -sFILESYSTEM=0
      -sSTACK_SIZE=5MB # the default of 64 KB is too little for drawing pages
      "-sEXPORTED_RUNTIME_METHODS=['UTF8ToString','HEAPU8']"
      "-sEXPORTED_FUNCTIONS=['_malloc','_free']")
    if(NANOPDF_SYNC_WASM_DEMO)
      add_custom_command(TARGET nanopdf-${profile}-wasm POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:nanopdf-${profile}-wasm> ${PROJECT_SOURCE_DIR}/examples/wasm/src/
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_BINARY_DIR}/nanopdf-${profile}.wasm ${PROJECT_SOURCE_DIR}/examples/wasm/src/)
    endif()
  endforeach()
else()
  add_executable(npdf-extract-text examples/npdf-extract-text/npdf-extract-text.c examples/npdf-extract-text/npdf-rag-cli.c)
  target_link_libraries(npdf-extract-text PRIVATE nanopdf-c)
  target_include_directories(npdf-extract-text PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal)
  include(GNUInstallDirs)
  install(TARGETS npdf-extract-text)
  install(TARGETS nanopdf-c nanopdf-c-sign npdf-sign-crypto nanopdf-extract-core
          EXPORT nanopdfTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
  set(_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/nanopdf")
  install(EXPORT nanopdfTargets NAMESPACE nanopdf:: DESTINATION ${_package_dir})
  get_target_property(_deps nanopdf-c INTERFACE_LINK_LIBRARIES)
  set(NPDF_NEEDS_OPENMP OFF)
  if("OpenMP::OpenMP_C" IN_LIST _deps)
    set(NPDF_NEEDS_OPENMP ON)
  endif()
  configure_file(cmake/nanopdfConfig.cmake.in nanopdfConfig.cmake @ONLY)
  install(FILES "${CMAKE_CURRENT_BINARY_DIR}/nanopdfConfig.cmake" DESTINATION ${_package_dir})
  install(FILES npdf/npdf.h npdf/npdf-rag.h npdf/npdf-signing.h DESTINATION include/nanopdf)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/npdf/headers.txt")
  file(STRINGS npdf/headers.txt _headers)
  install(FILES ${_headers} DESTINATION include/nanopdf/internal)
  if(NANOPDF_BUILD_TESTS)
    foreach(test IN ITEMS core cmap vertical_text render text_render color_function writer jbig2 jpx attachments structure lzw forms annot_write marks flate fallback_font encryption sfnt_cmap annot_render inline_type3 stroke_render softmask_layers split_contents smooth_text text_page font_embed pdfa shrink export patterns resolution_chart repair lost_font outline pages redact)
      add_executable(nanopdf_c11_${test} tests/c/test_nanopdf_${test}.c)
      target_link_libraries(nanopdf_c11_${test} PRIVATE nanopdf-c)
      target_include_directories(nanopdf_c11_${test} PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal ${PROJECT_SOURCE_DIR}/third_party/npdf)
      add_test(NAME nanopdf_c11_${test} COMMAND nanopdf_c11_${test})
      set_tests_properties(nanopdf_c11_${test} PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    endforeach()
    # Test-only CMS helper on ncrypto, host-compiled like vendored sources.
    npdf_add_plain_c_library(npdf-sign-test-helper tests/c/sign_cms_helper.c)
    target_link_libraries(npdf-sign-test-helper PUBLIC nanopdf-c-sign)
    add_executable(nanopdf_c11_sign tests/c/test_nanopdf_sign.c)
    target_link_libraries(nanopdf_c11_sign PRIVATE npdf-sign-test-helper nanopdf-c)
    target_include_directories(nanopdf_c11_sign PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal
      ${PROJECT_SOURCE_DIR}/third_party/npdf ${PROJECT_SOURCE_DIR}/tests/c)
    add_test(NAME nanopdf_c11_sign COMMAND nanopdf_c11_sign)
    set_tests_properties(nanopdf_c11_sign PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

    add_executable(nanopdf_c11_form_data tests/c/test_nanopdf_form_data.c)
    target_link_libraries(nanopdf_c11_form_data PRIVATE npdf-sign-test-helper nanopdf-c-sign nanopdf-c)
    target_include_directories(nanopdf_c11_form_data PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal
      ${PROJECT_SOURCE_DIR}/tests/c)
    add_test(NAME nanopdf_c11_form_data COMMAND nanopdf_c11_form_data)
    set_tests_properties(nanopdf_c11_form_data PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

    add_executable(nanopdf_c11_certify tests/c/test_nanopdf_certify.c)
    target_link_libraries(nanopdf_c11_certify PRIVATE nanopdf-c-sign nanopdf-c)
    target_include_directories(nanopdf_c11_certify PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal)
    npdf_configure_c(nanopdf_c11_certify)
    add_test(NAME nanopdf_c11_certify COMMAND nanopdf_c11_certify)
    set_tests_properties(nanopdf_c11_certify PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    add_executable(nanopdf_c11_encrypted_edit tests/c/test_nanopdf_encrypted_edit.c)
    target_link_libraries(nanopdf_c11_encrypted_edit PRIVATE npdf-sign-test-helper nanopdf-c-sign nanopdf-c)
    target_include_directories(nanopdf_c11_encrypted_edit PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal
      ${PROJECT_SOURCE_DIR}/tests/c)
    add_test(NAME nanopdf_c11_encrypted_edit COMMAND nanopdf_c11_encrypted_edit)
    set_tests_properties(nanopdf_c11_encrypted_edit PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

    add_executable(nanopdf_c11_sign_verify tests/c/test_nanopdf_sign_verify.c)
    target_link_libraries(nanopdf_c11_sign_verify PRIVATE nanopdf-c-sign nanopdf-c)
    target_include_directories(nanopdf_c11_sign_verify PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal)
    add_test(NAME nanopdf_c11_sign_verify COMMAND nanopdf_c11_sign_verify)
    set_tests_properties(nanopdf_c11_sign_verify PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

    add_executable(nanopdf_c11_validation_data tests/c/test_nanopdf_validation_data.c)
    target_link_libraries(nanopdf_c11_validation_data PRIVATE nanopdf-c-sign nanopdf-c)
    target_include_directories(nanopdf_c11_validation_data PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal)
    add_test(NAME nanopdf_c11_validation_data COMMAND nanopdf_c11_validation_data)
    set_tests_properties(nanopdf_c11_validation_data PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

    add_executable(nanopdf_c11_timestamp tests/c/test_nanopdf_timestamp.c)
    target_link_libraries(nanopdf_c11_timestamp PRIVATE npdf-sign-test-helper nanopdf-c-sign nanopdf-c)
    target_include_directories(nanopdf_c11_timestamp PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal
      ${PROJECT_SOURCE_DIR}/tests/c)
    add_test(NAME nanopdf_c11_timestamp COMMAND nanopdf_c11_timestamp)
    set_tests_properties(nanopdf_c11_timestamp PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})

    add_executable(nanopdf_c11_image tests/c/test_nanopdf_image.c)
    target_link_libraries(nanopdf_c11_image PRIVATE nanopdf-c)
    target_include_directories(nanopdf_c11_image PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal)
    add_test(NAME nanopdf_c11_image COMMAND nanopdf_c11_image tests/fixtures/visual/test_image_transform.pdf)
    set_tests_properties(nanopdf_c11_image PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    # Visual-regression gate (C11 migration W7): poppler references are
    # rendered into the build tree by a setup test, so the gate needs
    # pdftoppm at test time; without it the gate is not registered.
    find_program(NPDF_PDFTOPPM pdftoppm)
    if(NPDF_PDFTOPPM)
      set(_npdf_visual_refs ${CMAKE_CURRENT_BINARY_DIR}/visual-refs)
      set(_npdf_visual_cases blank test_linestyles test_curves test_winding
        test_transforms test_image_transform test_blendmodes test_softmask
        test_blendmodes_all test_shadings test_groups)
      add_test(NAME nanopdf_c11_visual_refs
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_npdf_visual_refs})
      set_tests_properties(nanopdf_c11_visual_refs PROPERTIES FIXTURES_SETUP npdf_visual_dir)
      foreach(c IN LISTS _npdf_visual_cases)
        add_test(NAME nanopdf_c11_visual_ref_${c}
          COMMAND ${NPDF_PDFTOPPM} -r 150 -f 1 -l 1 -singlefile
            ${PROJECT_SOURCE_DIR}/tests/fixtures/visual/${c}.pdf ${_npdf_visual_refs}/${c})
        set_tests_properties(nanopdf_c11_visual_ref_${c} PROPERTIES
          FIXTURES_REQUIRED npdf_visual_dir FIXTURES_SETUP npdf_visual_refs)
      endforeach()
      add_executable(nanopdf_c11_visual tests/c/test_nanopdf_visual.c)
      target_link_libraries(nanopdf_c11_visual PRIVATE nanopdf-c)
      target_include_directories(nanopdf_c11_visual PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal)
      add_test(NAME nanopdf_c11_visual COMMAND nanopdf_c11_visual
        ${PROJECT_SOURCE_DIR}/tests/fixtures/visual ${_npdf_visual_refs})
      set_tests_properties(nanopdf_c11_visual PROPERTIES FIXTURES_REQUIRED npdf_visual_refs)
    endif()
    # Fuzz-harness replay: run each harness over its seed corpus (and any
    # checked-in crash reproducers) without libFuzzer. In the Safe-C build
    # this replays under Safe-C runtime bounds/nullability checks.
    file(GLOB _npdf_fuzz_pdf_seeds ${PROJECT_SOURCE_DIR}/data/*.pdf
      ${PROJECT_SOURCE_DIR}/tests/fixtures/visual/*.pdf
      ${PROJECT_SOURCE_DIR}/tests/fixtures/jbig2/*.pdf
      ${PROJECT_SOURCE_DIR}/tests/fixtures/jpx/*.pdf
      ${PROJECT_SOURCE_DIR}/tests/fixtures/forms/*.pdf
      ${PROJECT_SOURCE_DIR}/fuzz/corpus/document/*)
    file(GLOB _npdf_fuzz_jbig2_seeds ${PROJECT_SOURCE_DIR}/fuzz/corpus/jbig2/*)
    file(GLOB _npdf_fuzz_jpx_seeds ${PROJECT_SOURCE_DIR}/fuzz/corpus/jpx/*)
    file(GLOB _npdf_fuzz_jpeg_seeds ${PROJECT_SOURCE_DIR}/fuzz/corpus/jpeg/*)
    file(GLOB _npdf_fuzz_sfnt_seeds ${PROJECT_SOURCE_DIR}/fuzz/corpus/sfnt/*)
    file(GLOB _npdf_fuzz_fdf_seeds ${PROJECT_SOURCE_DIR}/fuzz/corpus/fdf/*)
    file(GLOB _npdf_fuzz_xmp_seeds ${PROJECT_SOURCE_DIR}/fuzz/corpus/xmp/*)
    file(GLOB _npdf_fuzz_cms_seeds ${PROJECT_SOURCE_DIR}/fuzz/corpus/cms/*)
    file(GLOB _npdf_fuzz_revocation_seeds ${PROJECT_SOURCE_DIR}/fuzz/corpus/revocation/*)
    file(GLOB _npdf_fuzz_pkcs12_seeds ${PROJECT_SOURCE_DIR}/fuzz/corpus/pkcs12/*)
    foreach(harness IN ITEMS document render jbig2 jpx jpeg sfnt fdf pdfa xmp shrink export pages redact marks changes cms revocation pkcs12)
      if(harness STREQUAL "revocation" AND NPDF_IS_SAFE_C)
        continue() # plain C, which is the same in both builds
      endif()
      add_executable(npdf_fuzz_replay_${harness} fuzz/fuzz_${harness}.c fuzz/replay_main.c)
      if(harness STREQUAL "revocation" OR harness STREQUAL "pkcs12")
        target_link_libraries(npdf_fuzz_replay_${harness} PRIVATE npdf-sign-crypto)
        target_include_directories(npdf_fuzz_replay_${harness} PRIVATE
          ${PROJECT_SOURCE_DIR}/ncrypto/include)
      endif()
      if(harness STREQUAL "pkcs12")
        target_compile_definitions(npdf_fuzz_replay_pkcs12 PRIVATE NC_PBE_MAX_ITERATIONS=4096u)
      endif()
      if(harness STREQUAL "cms")
        target_link_libraries(npdf_fuzz_replay_${harness} PRIVATE nanopdf-c-sign)
        target_include_directories(npdf_fuzz_replay_${harness} PRIVATE
          ${PROJECT_SOURCE_DIR}/ncrypto/include)
      endif()
      target_link_libraries(npdf_fuzz_replay_${harness} PRIVATE nanopdf-c)
      target_include_directories(npdf_fuzz_replay_${harness} PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal)
      if(harness STREQUAL "jbig2")
        set(_seeds ${_npdf_fuzz_jbig2_seeds})
      elseif(harness STREQUAL "jpx")
        set(_seeds ${_npdf_fuzz_jpx_seeds})
      elseif(harness STREQUAL "jpeg")
        set(_seeds ${_npdf_fuzz_jpeg_seeds})
      elseif(harness STREQUAL "sfnt")
        set(_seeds ${_npdf_fuzz_sfnt_seeds})
      elseif(harness STREQUAL "fdf")
        set(_seeds ${_npdf_fuzz_fdf_seeds})
      elseif(harness STREQUAL "xmp")
        set(_seeds ${_npdf_fuzz_xmp_seeds})
      elseif(harness STREQUAL "cms")
        set(_seeds ${_npdf_fuzz_cms_seeds})
      elseif(harness STREQUAL "revocation")
        set(_seeds ${_npdf_fuzz_revocation_seeds})
      elseif(harness STREQUAL "pkcs12")
        set(_seeds ${_npdf_fuzz_pkcs12_seeds})
      else()
        set(_seeds ${_npdf_fuzz_pdf_seeds})
      endif()
      if(harness MATCHES "^(shrink|pages|redact)$") # packs each file twice: too slow for the large ones
        list(FILTER _seeds EXCLUDE REGEX "/data/")
      endif()
      add_test(NAME npdf_fuzz_replay_${harness} COMMAND npdf_fuzz_replay_${harness} ${_seeds})
    endforeach()
    if(EXISTS ${PROJECT_SOURCE_DIR}/tests/c/test_nanopdf_rag.c)
      add_executable(nanopdf_rag_tests tests/c/test_nanopdf_rag.c)
      target_link_libraries(nanopdf_rag_tests PRIVATE nanopdf-c)
      add_test(NAME nanopdf_rag_tests COMMAND nanopdf_rag_tests)
    endif()
    if(EXISTS ${PROJECT_SOURCE_DIR}/tests/c/test_nanopdf_render_dcsdd.c)
      add_executable(nanopdf_c11_render_dcsdd_regression tests/c/test_nanopdf_render_dcsdd.c)
      target_link_libraries(nanopdf_c11_render_dcsdd_regression PRIVATE nanopdf-c)
      target_include_directories(nanopdf_c11_render_dcsdd_regression PRIVATE ${PROJECT_SOURCE_DIR}/npdf ${PROJECT_SOURCE_DIR}/npdf/internal ${PROJECT_SOURCE_DIR}/tests)
      set_property(TARGET nanopdf_c11_render_dcsdd_regression PROPERTY C_STANDARD 11)
      add_test(NAME nanopdf_c11_render_dcsdd_regression COMMAND nanopdf_c11_render_dcsdd_regression ${PROJECT_SOURCE_DIR}/data/dcsdd.pdf)
      set_tests_properties(nanopdf_c11_render_dcsdd_regression PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    endif()
  endif()
endif()

# libFuzzer targets (clang only, not with safecc: it ships no fuzzer runtime).
# cmake -S . -B build-fuzz -DNANOPDF_PURE_C=ON -DNANOPDF_BUILD_FUZZERS=ON \
#   -DCMAKE_C_COMPILER=clang && cmake --build build-fuzz --target npdf-fuzzers
# ./build-fuzz/npdf_fuzz_document fuzz/corpus/document data/  (see docs/FUZZING.md)
option(NANOPDF_BUILD_FUZZERS "Build libFuzzer harnesses for the pure-C library" OFF)
if(NANOPDF_BUILD_FUZZERS)
  if(NPDF_IS_SAFE_C OR NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "NANOPDF_BUILD_FUZZERS needs a regular clang (not safecc)")
  endif()
  set(_npdf_fuzz_flags -fsanitize=address,undefined -fno-sanitize-recover=undefined -g -O1)
  add_library(nanopdf-c-fuzz STATIC ${NPDF_READER_SOURCES} ${NPDF_RASTER_SOURCES} ${NPDF_WRITER_SOURCES})
  npdf_configure_c(nanopdf-c-fuzz)
  target_compile_options(nanopdf-c-fuzz PRIVATE -fsanitize=fuzzer-no-link ${_npdf_fuzz_flags})
  # stb_truetype assembles 32-bit values with `byte << 24` on int, which UBSan
  # reports for bytes above 127, and converts scaled composite coordinates to
  # short, which only misshapes a damaged glyph. Other checks stay on for it.
  set_property(SOURCE npdf/internal/npdf-truetype.c APPEND PROPERTY
    COMPILE_OPTIONS -fno-sanitize=shift-base,float-cast-overflow)
  add_custom_target(npdf-fuzzers)
  foreach(harness IN ITEMS document render jbig2 jpx jpeg sfnt fdf pdfa xmp shrink export pages redact marks changes)
    add_executable(npdf_fuzz_${harness} fuzz/fuzz_${harness}.c)
    target_include_directories(npdf_fuzz_${harness} PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal)
    target_compile_options(npdf_fuzz_${harness} PRIVATE -fsanitize=fuzzer ${_npdf_fuzz_flags})
    target_link_options(npdf_fuzz_${harness} PRIVATE -fsanitize=fuzzer ${_npdf_fuzz_flags})
    target_link_libraries(npdf_fuzz_${harness} PRIVATE nanopdf-c-fuzz)
    add_dependencies(npdf-fuzzers npdf_fuzz_${harness})
  endforeach()
  # Checking signatures, with the public-key code of nanopdf-c-sign.
  add_executable(npdf_fuzz_cms fuzz/fuzz_cms.c npdf/internal/npdf-sign-verify.c
    npdf/internal/npdf-timestamp.c ncrypto/src/nc_rfc3161.c
    ncrypto/src/nc_cms.c ncrypto/src/nc_rsa.c ncrypto/src/nc_asn1.c ncrypto/src/nc_bigint.c
    ncrypto/src/nc_x509.c ncrypto/src/nc_revocation.c ncrypto/src/nc_ecc.c ncrypto/src/nc_kdf.c
    ncrypto/src/nc_pbe.c)
  target_include_directories(npdf_fuzz_cms PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal
    ${PROJECT_SOURCE_DIR}/ncrypto/include)
  target_compile_options(npdf_fuzz_cms PRIVATE -fsanitize=fuzzer ${_npdf_fuzz_flags})
  target_link_options(npdf_fuzz_cms PRIVATE -fsanitize=fuzzer ${_npdf_fuzz_flags})
  add_executable(npdf_fuzz_revocation fuzz/fuzz_revocation.c
    ncrypto/src/nc_revocation.c ncrypto/src/nc_x509.c ncrypto/src/nc_rsa.c ncrypto/src/nc_asn1.c
    ncrypto/src/nc_bigint.c ncrypto/src/nc_ecc.c ncrypto/src/nc_kdf.c ncrypto/src/nc_hash.c
    ncrypto/src/nc_aes.c ncrypto/src/nc_pbe.c)
  # Certificate files (.p12); few rounds of key derivation, for speed.
  file(GLOB _npdf_ncrypto_sources ${PROJECT_SOURCE_DIR}/ncrypto/src/*.c)
  list(FILTER _npdf_ncrypto_sources EXCLUDE REGEX "nc_tls")
  add_executable(npdf_fuzz_pkcs12 fuzz/fuzz_pkcs12.c ${_npdf_ncrypto_sources})
  target_include_directories(npdf_fuzz_pkcs12 PRIVATE
    ${PROJECT_SOURCE_DIR}/ncrypto/include ${PROJECT_SOURCE_DIR}/npdf/internal)
  target_compile_definitions(npdf_fuzz_pkcs12 PRIVATE NC_PBE_MAX_ITERATIONS=4096u)
  target_compile_options(npdf_fuzz_pkcs12 PRIVATE -fsanitize=fuzzer ${_npdf_fuzz_flags})
  target_link_options(npdf_fuzz_pkcs12 PRIVATE -fsanitize=fuzzer ${_npdf_fuzz_flags})
  target_include_directories(npdf_fuzz_revocation PRIVATE
    ${PROJECT_SOURCE_DIR}/ncrypto/include ${PROJECT_SOURCE_DIR}/npdf/internal)
  target_compile_options(npdf_fuzz_revocation PRIVATE -fsanitize=fuzzer ${_npdf_fuzz_flags})
  target_link_options(npdf_fuzz_revocation PRIVATE -fsanitize=fuzzer ${_npdf_fuzz_flags})
  target_link_libraries(npdf_fuzz_cms PRIVATE nanopdf-c-fuzz)
  add_dependencies(npdf-fuzzers npdf_fuzz_cms npdf_fuzz_revocation npdf_fuzz_pkcs12)
endif()
