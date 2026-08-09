cmake_minimum_required(VERSION 3.16)

project(nanopdf_c_writer_example C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(NANOPDF_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(NANOPDF_BUILD_DIR ${NANOPDF_ROOT}/build)

include_directories(${NANOPDF_ROOT}/src/c)

add_executable(nanopdf_c_writer_demo c_writer_demo.c)
set_property(TARGET nanopdf_c_writer_demo PROPERTY LINKER_LANGUAGE CXX)

if(EXISTS ${NANOPDF_BUILD_DIR}/libnanopdf-capi.a AND EXISTS ${NANOPDF_BUILD_DIR}/libnanopdf.a)
  target_link_libraries(nanopdf_c_writer_demo
    ${NANOPDF_BUILD_DIR}/libnanopdf-capi.a
    ${NANOPDF_BUILD_DIR}/libnanopdf.a)
else()
  message(FATAL_ERROR "nanopdf C libraries not found. Please build nanopdf and nanopdf-capi first.")
endif()

find_package(ZLIB REQUIRED)
target_link_libraries(nanopdf_c_writer_demo ZLIB::ZLIB)

if(UNIX AND NOT APPLE)
  target_link_libraries(nanopdf_c_writer_demo pthread)
endif()

install(TARGETS nanopdf_c_writer_demo DESTINATION bin)
