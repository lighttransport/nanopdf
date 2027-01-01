# Tests and fuzz harnesses for the standalone C11 build.

if(NANOPDF_BUILD_TESTS)
foreach(test IN ITEMS core hardening cmap vertical_text render text_render color_function writer jbig2 jpx attachments structure lzw forms annot_write marks flate fallback_font encryption sfnt_cmap annot_render inline_type3 stroke_render softmask_layers split_contents smooth_text text_page font_embed pdfa shrink export patterns resolution_chart repair lost_font outline pages redact)
  add_executable(nanopdf_c11_${test} tests/c/test_nanopdf_${test}.c)
  target_link_libraries(nanopdf_c11_${test} PRIVATE nanopdf-c)
  target_include_directories(nanopdf_c11_${test} PRIVATE ${PROJECT_SOURCE_DIR}/npdf/internal ${PROJECT_SOURCE_DIR}/third_party/npdf)
  add_test(NAME nanopdf_c11_${test} COMMAND nanopdf_c11_${test})
  set_tests_properties(nanopdf_c11_${test} PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
endforeach()
# Its chart is not in git (docs/THIRD_PARTY.md).
set_tests_properties(nanopdf_c11_resolution_chart PROPERTIES SKIP_RETURN_CODE 77)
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
file(GLOB _npdf_fuzz_pdf_seeds CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/data/*.pdf
  ${PROJECT_SOURCE_DIR}/tests/fixtures/visual/*.pdf
  ${PROJECT_SOURCE_DIR}/tests/fixtures/jbig2/*.pdf
  ${PROJECT_SOURCE_DIR}/tests/fixtures/jpx/*.pdf
  ${PROJECT_SOURCE_DIR}/tests/fixtures/forms/*.pdf
  ${PROJECT_SOURCE_DIR}/fuzz/corpus/document/*)
file(GLOB _npdf_fuzz_jbig2_seeds CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/fuzz/corpus/jbig2/*)
file(GLOB _npdf_fuzz_jpx_seeds CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/fuzz/corpus/jpx/*)
file(GLOB _npdf_fuzz_jpeg_seeds CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/fuzz/corpus/jpeg/*)
file(GLOB _npdf_fuzz_sfnt_seeds CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/fuzz/corpus/sfnt/*)
file(GLOB _npdf_fuzz_fdf_seeds CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/fuzz/corpus/fdf/*)
file(GLOB _npdf_fuzz_xmp_seeds CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/fuzz/corpus/xmp/*)
file(GLOB _npdf_fuzz_cms_seeds CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/fuzz/corpus/cms/*)
file(GLOB _npdf_fuzz_revocation_seeds CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/fuzz/corpus/revocation/*)
file(GLOB _npdf_fuzz_pkcs12_seeds CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/fuzz/corpus/pkcs12/*)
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
  # miniz's LZ77 match-search loop spends most cycles calling trace-cmp hooks on
  # hash-chain probes for multi-MB streams; keep edge coverage and ASan/UBSan.
  set_property(SOURCE third_party/npdf/miniz.c APPEND PROPERTY
    COMPILE_OPTIONS -fno-sanitize-coverage=trace-cmp)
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
