# One source manifest shared with Meson. Each row is a profile and a file.
set(_manifest "${CMAKE_CURRENT_LIST_DIR}/../npdf/sources.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_manifest}")
file(STRINGS "${_manifest}" _rows)
foreach(_row IN LISTS _rows)
  if(NOT _row MATCHES "^([A-Z_]+) ([^ ]+[.]c)$")
    message(FATAL_ERROR "Bad npdf source row: ${_row}")
  endif()
  list(APPEND NPDF_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
endforeach()
set(NPDF_READER_SOURCES ${NPDF_READER_SOURCES_OWNED} ${NPDF_READER_SOURCES_VENDORED})
set(NPDF_RASTER_SOURCES ${NPDF_RASTER_SOURCES_OWNED} ${NPDF_RASTER_SOURCES_VENDORED})

# Mixed builds retain the legacy targets, but use the same C11 core.
function(npdf_add_core)
  add_library(nanopdf-c STATIC ${ARGN} ${NPDF_WRITER_SOURCES})
  add_library(nanopdf::nanopdf-c ALIAS nanopdf-c)
  set_target_properties(nanopdf-c PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
  target_include_directories(nanopdf-c
    PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/npdf> $<INSTALL_INTERFACE:include/nanopdf>
    PRIVATE ${PROJECT_SOURCE_DIR}/ncrypto/include ${PROJECT_SOURCE_DIR}/third_party/npdf)
endfunction()
