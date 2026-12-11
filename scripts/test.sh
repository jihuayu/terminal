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

mkdir -p "${ROOT_DIR}/deps"
if [[ ! -e "${ROOT_DIR}/deps/kova-ui" && "${KOVA_UI_DIR}" != "${ROOT_DIR}/deps/kova-ui" ]]; then
    ln -s "${KOVA_UI_DIR}" "${ROOT_DIR}/deps/kova-ui"
fi
ln -sfn "${KOVA_UI_DIR}/x/ui" "${ROOT_DIR}/x/ui"
ln -sfn "${KOVA_UI_DIR}/x/infra" "${ROOT_DIR}/x/infra"

KOVA_BIN="${KOVA_BIN:-$(command -v kova || true)}"
if [[ -z "${KOVA_BIN}" && -n "${KOVA_SDK_DIR:-}" && -x "${KOVA_SDK_DIR}/bin/kova" ]]; then
    KOVA_BIN="${KOVA_SDK_DIR}/bin/kova"
fi
if [[ -z "${KOVA_BIN}" ]]; then
    echo "ERROR: kova compiler not found in PATH or KOVA_SDK_DIR." >&2
    exit 1
fi

echo "=== 1. Pure-Kova Engine + Thin C11 PTY PAL, Warp Benchmarks & POSIX PTY E2E ==="
cmake -S "${ROOT_DIR}" -B "${ROOT_DIR}/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DKOVA_UI_DIR="${KOVA_UI_DIR}" \
    -DKOVA_TERMINAL_KOVA_BIN="${KOVA_BIN}"
cmake --build "${ROOT_DIR}/build" --parallel
ctest --test-dir "${ROOT_DIR}/build" --output-on-failure

echo "=== 2. Pure-Kova x/terminal/** (incl. workbench) & cmd/kova_terminal/** Type & Semantic Check ==="
KOVA_FILES=()
WORKBENCH_COUNT=0
while IFS= read -r f; do
    KOVA_FILES+=("$f")
    if [[ "$f" == x/terminal/workbench/* ]]; then
        WORKBENCH_COUNT=$((WORKBENCH_COUNT + 1))
    fi
done < <(find x/terminal cmd/kova_terminal -name '*.kova' | sort)
if [[ "${WORKBENCH_COUNT}" -eq 0 ]]; then
    echo "ERROR: expected x/terminal/workbench/*.kova modules to be discovered for kova check." >&2
    exit 1
fi
"${KOVA_BIN}" check "${KOVA_FILES[@]}"

echo "=== 3. Pure-Kova Conformance Test Suites (Stage 1 / Stage 2 / Stage 3 via kova test) ==="
for suite in \
    tests/conformance/ui_terminal_stage1.kova \
    tests/conformance/ui_terminal_stage2.kova \
    tests/conformance/ui_terminal_stage3.kova; do
    if [[ "$(uname -s)" == "Linux" ]]; then
        echo "testing ${suite}"
        "${KOVA_BIN}" test "${suite}"
    else
        echo "checking ${suite} (kova test execution is Linux-only on current macOS nightly SDK)"
        "${KOVA_BIN}" check "${suite}"
    fi
done

echo "=== All Kova Terminal checks passed ==="
