#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${ROOT_DIR}"

KOVA_UI_DIR="${KOVA_UI_DIR:-${ROOT_DIR}/deps/kova-ui}"
if [[ ! -f "${KOVA_UI_DIR}/mod.kova" ]]; then
    if [[ -f "${ROOT_DIR}/../kova-ui/mod.kova" ]]; then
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

mkdir -p "${ROOT_DIR}/deps"
if [[ ! -e "${ROOT_DIR}/deps/kova-ui" && "${KOVA_UI_DIR}" != "${ROOT_DIR}/deps/kova-ui" ]]; then
    ln -s "${KOVA_UI_DIR}" "${ROOT_DIR}/deps/kova-ui"
fi

echo "=== 0a. Stage Exported Kova UI Desktop SDK v1 ==="
(cd "${KOVA_UI_DIR}" && "${KOVA_BIN}" build --release -Dnative=false -Dtools=false -Dobjects=false -Ddesktopsdk=true)
ln -sfn "${KOVA_UI_DIR}/kova-out/desktop-sdk/x/app" "${ROOT_DIR}/x/app"
ln -sfn "${KOVA_UI_DIR}/kova-out/desktop-sdk/x/ui" "${ROOT_DIR}/x/ui"
ln -sfn "${KOVA_UI_DIR}/x/infra" "${ROOT_DIR}/x/infra"
ln -sfn "${KOVA_UI_DIR}/x/pal" "${ROOT_DIR}/x/pal"

echo "=== 0b. Kova-Driven Native Package Build (mod.kova + build.kova) ==="
"${KOVA_BIN}" build --release
"${ROOT_DIR}/kova-out/bin/kova-terminal-mux" --version
test -x "${ROOT_DIR}/kova-out/bin/kova-ssh-askpass"

echo "=== 1. Pure-Kova Engine + Public Desktop Host Binaries, Warp Benchmarks & POSIX PTY E2E ==="
cmake -S "${ROOT_DIR}" -B "${ROOT_DIR}/build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DKOVA_UI_DIR="${KOVA_UI_DIR}" \
    -DKOVA_TERMINAL_KOVA_BIN="${KOVA_BIN}"
if [[ "$(uname -s)" == "Linux" ]]; then
    cmake --build "${ROOT_DIR}/build" --target kova_pal_sys
    KOVA_BIN="$KOVA_BIN" bash scripts/test_session_linux.sh
fi
cmake --build "${ROOT_DIR}/build" --parallel
ctest --test-dir "${ROOT_DIR}/build" --output-on-failure

echo "=== 2. Pure-Kova x/terminal/** (incl. workbench) & cmd/** Type & Semantic Check ==="
KOVA_FILES=()
WORKBENCH_COUNT=0
while IFS= read -r f; do
    KOVA_FILES+=("$f")
    if [[ "$f" == x/terminal/workbench/* ]]; then
        WORKBENCH_COUNT=$((WORKBENCH_COUNT + 1))
    fi
done < <(find x/terminal cmd/kova_terminal cmd/kova_terminal_mux cmd/kova_terminal_report cmd/kova_ssh_askpass -name '*.kova' | sort)
if [[ "${WORKBENCH_COUNT}" -eq 0 ]]; then
    echo "ERROR: expected x/terminal/workbench/*.kova modules to be discovered for kova check." >&2
    exit 1
fi
"${KOVA_BIN}" check "${KOVA_FILES[@]}"

echo "=== 3. Kova-Driven Pure-Kova Conformance & Subsystem Test Suites (via build.kova) ==="
if [[ "$(uname -s)" == "Linux" ]]; then
    "${KOVA_BIN}" test
else
    for suite in \
        tests/conformance/ui_terminal_stage1.kova \
        tests/conformance/ui_terminal_stage2.kova \
        tests/conformance/ui_terminal_stage3.kova; do
        echo "checking ${suite} (kova test execution is Linux-only on current macOS nightly SDK)"
        "${KOVA_BIN}" check "${suite}"
    done
fi

echo "=== All Kova Terminal checks passed ==="
