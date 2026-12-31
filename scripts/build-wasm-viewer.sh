#!/usr/bin/env bash
# Builds the two WebAssembly modules of the viewer in examples/wasm/ and puts
# nanopdf.{js,wasm} and nanopdf-c.{js,wasm} into a folder.
#
#   scripts/build-wasm-viewer.sh <output folder> [build folder]
#
# The viewer reads them from examples/wasm/src. Needs emcmake in the PATH.
# The Pages workflow uses it too, with the version of Emscripten named there.
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
out=${1:?usage: build-wasm-viewer.sh <output folder> [build folder]}
build=${2:-$root/build-wasm-viewer}

if ! command -v emcmake > /dev/null; then
  echo "emcmake not found: install and activate the Emscripten SDK" >&2
  exit 1
fi
jobs=$(nproc 2> /dev/null || sysctl -n hw.ncpu)

emcmake cmake -S "$root" -B "$build/viewer" -DCMAKE_BUILD_TYPE=Release \
  -DNANOPDF_PURE_C=OFF -DNANOPDF_BUILD_WASM=ON -DNANOPDF_BUILD_TESTS=OFF \
  -DNANOPDF_NO_EXCEPTIONS=ON -DNANOPDF_NO_RTTI=ON
cmake --build "$build/viewer" --target nanopdf -j "$jobs"
emcmake cmake -S "$root" -B "$build/c" -DCMAKE_BUILD_TYPE=Release -DNANOPDF_PURE_C=ON
cmake --build "$build/c" --target nanopdf-c-wasm -j "$jobs"

mkdir -p "$out"
cp "$build/viewer/nanopdf.js" "$build/viewer/nanopdf.wasm" \
  "$build/c/nanopdf-c.js" "$build/c/nanopdf-c.wasm" "$out/"
ls -l "$out"/nanopdf.js "$out"/nanopdf.wasm "$out"/nanopdf-c.js "$out"/nanopdf-c.wasm
