#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${1:-${ROOT_DIR}/kova-out/bin}"
OUT_DIR="${2:-${ROOT_DIR}/kova-out/visual-report}"

BIN="${BUILD_DIR}/kova-terminal-visual-report"
if [[ ! -x "${BIN}" ]]; then
    echo "ERROR: visual report binary not found: ${BIN} (run 'kova build --release' first)" >&2
    exit 1
fi

"${BIN}" --out-dir "${OUT_DIR}"
echo "Visual evidence report ready: ${OUT_DIR}/report.md"
