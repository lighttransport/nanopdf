#!/usr/bin/env bash
# run-meson-tests.sh — run `meson test` with a minimal, sanitized environment.
#
# Meson writes its entire inherited environment into
# meson-logs/testlog.txt ("Inherited environment: ...") and every testlog.json
# record ("env"). Running `meson test` directly from a shell that exports
# credentials (API tokens, keys, ...) therefore copies those secrets into the
# build directory. This wrapper clears the environment first and exposes only
# the variables the tests need.
#
# Usage: scripts/run-meson-tests.sh -C <builddir> [meson test options...]
set -euo pipefail

if [ "$#" -eq 0 ]; then
  echo "usage: $0 -C <builddir> [meson test options...]" >&2
  exit 2
fi

MESON_BIN="${MESON:-}"
if [ -z "${MESON_BIN}" ]; then
  MESON_BIN="$(command -v meson || true)"
fi
if [ -z "${MESON_BIN}" ]; then
  echo "run-meson-tests.sh: meson not found in PATH" >&2
  exit 127
fi

# Minimal allowlist: only what the tests need to run.
env_args=(
  "PATH=${PATH:-/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin}"
  "HOME=${HOME:-/tmp}"
  "TMPDIR=${TMPDIR:-/tmp}"
)

exec env -i "${env_args[@]}" "${MESON_BIN}" test "$@"
