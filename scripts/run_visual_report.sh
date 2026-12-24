#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${1:-${ROOT_DIR}/build}"
OUT_DIR="${2:-${BUILD_DIR}/visual-report}"

BIN="${BUILD_DIR}/kova-terminal-visual-report"
if [[ ! -x "${BIN}" ]]; then
    echo "ERROR: visual report binary not found: ${BIN} (build target kova_terminal_visual_report first)" >&2
    exit 1
fi

"${BIN}" --out-dir "${OUT_DIR}"
echo "Visual markdown report ready: ${OUT_DIR}/report.md"

if command -v python3 >/dev/null 2>&1 && [[ -f "${ROOT_DIR}/scripts/generate_html_test_report.py" ]]; then
    if (( $# > 2 )); then
        python3 "${ROOT_DIR}/scripts/generate_html_test_report.py" \
            --repo-root "${ROOT_DIR}" \
            --build-dir "${BUILD_DIR}" \
            --vt-dir "${OUT_DIR}" \
            --out "${OUT_DIR}/report.html" \
            "${@:3}"
    else
        python3 "${ROOT_DIR}/scripts/generate_html_test_report.py" \
            --repo-root "${ROOT_DIR}" \
            --build-dir "${BUILD_DIR}" \
            --vt-dir "${OUT_DIR}" \
            --out "${OUT_DIR}/report.html"
    fi
fi
