#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${1:-${ROOT_DIR}/build}"
OUT_DIR="${2:-${BUILD_DIR}/visual-report}"

BIN="${BUILD_DIR}/kova-terminal-visual-report"
if [[ ! -x "${BIN}" && -x "${ROOT_DIR}/kova-out/bin/kova-terminal-visual-report" ]]; then
    BIN="${ROOT_DIR}/kova-out/bin/kova-terminal-visual-report"
fi
if [[ ! -x "${BIN}" ]]; then
    echo "ERROR: visual report binary not found: ${BIN} (build target kova_terminal_visual_report first)" >&2
    exit 1
fi

"${BIN}" --out-dir "${OUT_DIR}"
echo "Visual evidence report ready: ${OUT_DIR}/report.md"
