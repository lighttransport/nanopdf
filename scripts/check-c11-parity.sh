#!/usr/bin/env bash
# check-c11-parity.sh — standing differential gate for the pure-C11 core.
#
# Runs the parse differential over every data/*.pdf and the text differential
# over a representative page matrix, asserting parity with the C++ core.
# Exit 0 when all pass.
#
# Usage: scripts/check-c11-parity.sh [build_dir]
set -euo pipefail

BUILD_DIR="${1:-build}"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
DATA_DIR="${ROOT_DIR}/data"

echo "[parity] building differential targets..."
cmake --build "${BUILD_DIR}" --target nanopdf_differential nanopdf_text_differential -j"$(nproc)" >/dev/null

echo "[parity] parse differential over data/*.pdf..."
fails=0
for f in "${DATA_DIR}"/*.pdf; do
  if ! "${BUILD_DIR}/nanopdf_differential" "$f" >/dev/null 2>&1; then
    echo "  FAIL $(basename "$f")"
    fails=$((fails + 1))
  fi
done
if [ "$fails" -ne 0 ]; then
  echo "[parity] parse differential: ${fails} failure(s)"
  exit 1
fi
echo "[parity] parse differential: OK (0 failures)"

echo "[parity] text differential over page matrix..."
TEXT_MATRIX=(
  "data/dcsdd.pdf 0"
  "data/dcsdd.pdf 4"
  "data/utofu.pdf 0"
  "data/optalix_reference.pdf 0"
  "data/A64FX_Specification_HPC_Extension_v1_EN.pdf 0"
)
for t in "${TEXT_MATRIX[@]}"; do
  set -- $t
  pdf="${ROOT_DIR}/$1"
  page="$2"
  if ! "${BUILD_DIR}/nanopdf_text_differential" "$pdf" "$page" >/dev/null 2>&1; then
    echo "  FAIL $1 page $page"
    exit 1
  fi
done
echo "[parity] text differential: OK"

echo "[parity] ALL GATES PASS"
