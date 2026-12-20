# Toolchain file for building the pure-C nanopdf library with Safe-C (safecc).
#
# Usage:
#   cmake -S . -B build-safe-c -DNANOPDF_PURE_C=ON \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/safe-c.cmake \
#     -DNANOPDF_SAFE_C_TOOLCHAIN=/mnt/data/local/safe-c-linux-x86_64
#   cmake --build build-safe-c
#
# Only the C library (NANOPDF_PURE_C=ON) is supported. C++ targets are not.
set(NANOPDF_SAFE_C_TOOLCHAIN "/mnt/data/local/safe-c-linux-x86_64" CACHE PATH
    "Root of the Safe-C toolchain (contains bin/safecc)")

set(CMAKE_C_COMPILER "${NANOPDF_SAFE_C_TOOLCHAIN}/bin/safecc" CACHE FILEPATH "" FORCE)
# Safe-C is a C compiler; do not use it for C++.
set(CMAKE_CXX_COMPILER "" CACHE FILEPATH "" FORCE)

# safecc defaults to safe-c mode; be explicit for clarity.
set(CMAKE_C_FLAGS_INIT "-fsafe-c")
