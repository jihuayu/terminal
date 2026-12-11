#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${REPO_ROOT}/build"
PASSTHRU=()

while [[ $# -gt 0 ]]; do
  case "$1" in
    --build-dir)
      BUILD_DIR="$2"
      shift 2
      ;;
    --build-dir=*)
      BUILD_DIR="${1#*=}"
      shift
      ;;
    *)
      PASSTHRU+=("$1")
      shift
      ;;
  esac
done

BIN="${BUILD_DIR}/kova_terminal_soak_tests"
if [[ ! -x "${BIN}" ]]; then
  echo "ERROR: ${BIN} not found. Build first: cmake --build \"${BUILD_DIR}\" --target kova_terminal_soak_tests" >&2
  exit 1
fi

if [[ ${#PASSTHRU[@]} -eq 0 ]]; then
  PASSTHRU=(--duration-sec=60 --sample-interval-sec=5)
fi

echo "[run_soak] Executing: ${BIN} ${PASSTHRU[*]}"
exec "${BIN}" "${PASSTHRU[@]}"
