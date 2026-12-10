#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${ROOT_DIR}"

KOVA_UI_DIR="${KOVA_UI_DIR:-${ROOT_DIR}/deps/kova-ui}"
if [[ ! -d "${KOVA_UI_DIR}/x/ui" ]]; then
    if [[ -d "${ROOT_DIR}/../kova-ui/x/ui" ]]; then
        KOVA_UI_DIR="$(cd "${ROOT_DIR}/../kova-ui" && pwd)"
    else
        echo "ERROR: kova-pl/ui checkout not found. Set KOVA_UI_DIR or clone https://github.com/kova-pl/ui into deps/kova-ui." >&2
        exit 1
    fi
fi

# Expose read-only public x.ui and x.infra packages from kova-pl/ui without copying ui internals.
mkdir -p "${ROOT_DIR}/deps"
if [[ ! -e "${ROOT_DIR}/deps/kova-ui" && "${KOVA_UI_DIR}" != "${ROOT_DIR}/deps/kova-ui" ]]; then
    ln -s "${KOVA_UI_DIR}" "${ROOT_DIR}/deps/kova-ui"
fi
ln -sfn "${KOVA_UI_DIR}/x/ui" "${ROOT_DIR}/x/ui"
ln -sfn "${KOVA_UI_DIR}/x/infra" "${ROOT_DIR}/x/infra"

echo "=== 1. C++ C11 ABI Engine & Real POSIX PTY E2E (CMake + CTest) ==="
cmake -S "${ROOT_DIR}" -B "${ROOT_DIR}/build" -DKOVA_UI_DIR="${KOVA_UI_DIR}"
cmake --build "${ROOT_DIR}/build" --parallel
ctest --test-dir "${ROOT_DIR}/build" --output-on-failure

KOVA_BIN="${KOVA_BIN:-$(command -v kova || true)}"
if [[ -z "${KOVA_BIN}" ]]; then
    echo "ERROR: kova compiler not found in PATH or KOVA_BIN." >&2
    exit 1
fi

echo "=== 2. Pure-Kova x/terminal/** Type & Semantic Check ==="
KOVA_FILES=()
while IFS= read -r f; do
    KOVA_FILES+=("$f")
done < <(find x/terminal -name '*.kova' | sort)
"${KOVA_BIN}" check "${KOVA_FILES[@]}"

echo "=== 3. Pure-Kova Conformance Suites (Stage 1 / Stage 2 / Stage 3) ==="
for suite in \
    tests/conformance/ui_terminal_stage1.kova \
    tests/conformance/ui_terminal_stage2.kova \
    tests/conformance/ui_terminal_stage3.kova; do
    if [[ "$(uname -s)" == "Linux" ]]; then
        echo "running ${suite}"
        "${KOVA_BIN}" run "${suite}"
    else
        echo "checking ${suite} (kova run is Linux-only on current macOS nightly SDK)"
        "${KOVA_BIN}" check "${suite}"
    fi
done

echo "=== All Kova Terminal checks passed ==="
