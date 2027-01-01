# WebAssembly modules for the standalone C11 build. NANOPDF_C_ONLY=ON builds
# only nanopdf-c.js/.wasm; otherwise nanopdf-extract.js/.wasm is built too.

# Keep the pixel loops optimized for throughput without forcing the reader
# and Unicode/layout code to carry the O2/O3 size cost.
set_source_files_properties(${NPDF_RASTER_SOURCES_EFFECTIVE} PROPERTIES COMPILE_OPTIONS "-O2")

if(NANOPDF_C_ONLY)
  set(_nanopdf_c_profiles c)
else()
  set(_nanopdf_c_profiles c extract)
endif()

foreach(profile IN LISTS _nanopdf_c_profiles)
  add_executable(nanopdf-${profile}-wasm npdf/wasm/npdf-wasm-api.c)
  if(profile STREQUAL "extract")
    target_link_libraries(nanopdf-${profile}-wasm PRIVATE nanopdf-extract-core)
    target_compile_definitions(nanopdf-${profile}-wasm PRIVATE NPDF_NO_RENDER=1)
  else()
    target_link_libraries(nanopdf-${profile}-wasm PRIVATE nanopdf-c)
  endif()
  set_target_properties(nanopdf-${profile}-wasm PROPERTIES
    OUTPUT_NAME nanopdf-${profile} SUFFIX .js)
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
