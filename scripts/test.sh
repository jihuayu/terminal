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

KOVA_BIN="${KOVA_BIN:-$(command -v kova || true)}"
if [[ -z "${KOVA_BIN}" && -n "${KOVA_SDK_DIR:-}" && -x "${KOVA_SDK_DIR}/bin/kova" ]]; then
    KOVA_BIN="${KOVA_SDK_DIR}/bin/kova"
fi
if [[ -z "${KOVA_BIN}" ]]; then
    echo "ERROR: kova compiler not found in PATH or KOVA_SDK_DIR." >&2
    exit 1
fi

echo "=== Terminal v2 build and CTest ==="
cmake -S "${ROOT_DIR}" -B "${ROOT_DIR}/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DKOVA_UI_DIR="${KOVA_UI_DIR}" \
    -DKOVA_TERMINAL_KOVA_BIN="${KOVA_BIN}"
cmake --build "${ROOT_DIR}/build" --parallel
ctest --test-dir "${ROOT_DIR}/build" --output-on-failure

echo "=== Type check terminal modules and command entrypoints ==="
KOVA_FILES=()
while IFS= read -r f; do
    KOVA_FILES+=("$f")
done < <(find x/terminal cmd -name '*.kova' | sort)
"${KOVA_BIN}" check "${KOVA_FILES[@]}"
