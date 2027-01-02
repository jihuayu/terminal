#!/usr/bin/env bash
# Build and test Terminal v2 using pure `kova build` (zero CMake/Ninja/CTest).
# Environment overrides: KOVA_UI_DIR, KOVA_BIN, KOVA_SDK_DIR, PYTHON.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${ROOT_DIR}"

KOVA_UI_DIR="${KOVA_UI_DIR:-${ROOT_DIR}/deps/kova-ui}"
if [[ ! -d "${KOVA_UI_DIR}/x/ui" ]]; then
    if [[ -d "${ROOT_DIR}/../kova-ui/x/ui" ]]; then
        KOVA_UI_DIR="$(cd "${ROOT_DIR}/../kova-ui" && pwd)"
    elif [[ -d "${ROOT_DIR}/../keel-ui/x/ui" ]]; then
        KOVA_UI_DIR="$(cd "${ROOT_DIR}/../keel-ui" && pwd)"
    else
        echo "ERROR: kova-pl/ui checkout not found. Set KOVA_UI_DIR or clone https://github.com/kova-pl/ui into deps/kova-ui." >&2
        exit 1
    fi
fi
export KOVA_UI_DIR="$(cd "${KOVA_UI_DIR}" && pwd)"

KOVA_BIN="${KOVA_BIN:-$(command -v kova || true)}"
if [[ -z "${KOVA_BIN}" && -n "${KOVA_SDK_DIR:-}" && -x "${KOVA_SDK_DIR}/bin/kova" ]]; then
    KOVA_BIN="${KOVA_SDK_DIR}/bin/kova"
fi
if [[ -z "${KOVA_BIN}" ]]; then
    echo "ERROR: kova compiler not found in PATH, KOVA_BIN, or KOVA_SDK_DIR." >&2
    exit 1
fi
export KOVA_BIN
export KOVA_CGU_MODE="${KOVA_CGU_MODE:-consistent-hash}"
export KOVA_CGU_COUNT="${KOVA_CGU_COUNT:-32}"
export KOVA_CGU_ARENA_MIB="${KOVA_CGU_ARENA_MIB:-512}"
export PATH="$(cd "$(dirname "${KOVA_BIN}")" && pwd):${PATH}"

PYTHON_BIN="${PYTHON:-$(command -v python3 || command -v python || true)}"
if [[ -z "${PYTHON_BIN}" ]]; then
    echo "ERROR: python3 interpreter not found in PATH or PYTHON." >&2
    exit 1
fi

OUT_DIR="${KOVA_OUT_DIR:-${ROOT_DIR}/kova-out}"
if [[ "${KOVA_SKIP_BUILD:-0}" != "1" ]]; then
    echo "=== Terminal v2 build (build_native_pal.py --build-all) ==="
    "${PYTHON_BIN}" src/pal/build_native_pal.py --build-all
fi
export KOVA_NO_CACHE=1

BIN_DIR="${OUT_DIR}/bin"
LIB_DIR="${OUT_DIR}/lib"
PAL_LIB="${LIB_DIR}/libkova_terminal_pal.a"
UI_SYS_PAL_LIB="${LIB_DIR}/libkova_terminal_ui_sys_pal.a"
SSH_SHIM_LIB="${LIB_DIR}/libkova_terminal_ssh_e01_shim.a"
SSH_STUBS_LIB="${LIB_DIR}/libkova_terminal_ssh_e01_stubs.a"
MUX_STUBS_LIB="${LIB_DIR}/libkova_terminal_mux_test_stubs.a"

PASSED=0
run_suite() {
    local name="$1"
    shift
    echo "--- [${name}] ---"
    "$@"
    PASSED=$((PASSED + 1))
}

echo "=== Running Terminal v2 test suites ==="
for suite in dev_isolation core_vt core_obs mux_ssh_lens surface_ui app_workbench dev_hotreload e2e_pipeline; do
    # macOS Bash 3.2 treats empty arrays as unbound under set -u.
    suite_args=(--sanitize=mem)
    case "${suite}" in
        mux_ssh_lens)
            suite_args+=("--link-lib=${MUX_STUBS_LIB}")
            ;;
        dev_isolation|surface_ui|app_workbench|dev_hotreload|e2e_pipeline)
            suite_args+=("--link-lib=${UI_SYS_PAL_LIB}")
            if [[ "$(uname -s)" == "Darwin" ]]; then
                suite_args+=("--link-lib=-lc++")
            elif [[ "$(uname -s)" == "Linux" ]]; then
                suite_args+=("--link-lib=-lstdc++")
            fi
            ;;
    esac
    run_suite "kova_terminal_v2_${suite}" \
        "${KOVA_BIN}" test "${suite_args[@]}" "tests/test_terminal_v2_${suite}.kova"
done

SSH_E01_LINK_ARGS=(
    "--link-lib=${SSH_SHIM_LIB}"
    "--link-lib=${SSH_STUBS_LIB}"
    "--link-lib=${PAL_LIB}"
)
if [[ "$(uname -s)" == "Linux" ]]; then
    SSH_E01_LINK_ARGS+=("--link-lib=-lutil")
fi
run_suite "kova_terminal_ssh_e01_cabi" \
    "${KOVA_BIN}" test --sanitize=mem \
    "${SSH_E01_LINK_ARGS[@]}" \
    "tests/ssh/test_ssh_e01_cabi.kova"

run_suite "kova_terminal_layers" "${PYTHON_BIN}" scripts/check_terminal_layers.py

CMD_EDITOR_LINK_ARGS=("--link-lib=${PAL_LIB}")
if [[ "$(uname -s)" == "Linux" ]]; then
    CMD_EDITOR_LINK_ARGS+=("--link-lib=-lutil")
fi
run_suite "kova_terminal_v2_command_editor" \
    "${KOVA_BIN}" test --sanitize=mem "${CMD_EDITOR_LINK_ARGS[@]}" "tests/test_terminal_v2_command_editor.kova"

RENDER_LINK_ARGS=()
while IFS= read -r arg; do
    [[ -n "${arg}" ]] && RENDER_LINK_ARGS+=("${arg}")
done < <("${PYTHON_BIN}" src/pal/build_native_pal.py --print-render-link-args)
run_suite "kova_terminal_v2_warp_surface" \
    "${KOVA_BIN}" test --sanitize=mem "${RENDER_LINK_ARGS[@]}" "tests/test_terminal_v2_warp_surface.kova"

run_suite "kova_warp_sidebar_and_reactive" \
    "${KOVA_BIN}" test --sanitize=mem "${RENDER_LINK_ARGS[@]}" "tests/test_warp_sidebar_and_reactive.kova"

run_suite "kova_daily_driver" \
    "${KOVA_BIN}" test --sanitize=mem "${RENDER_LINK_ARGS[@]}" "tests/daily/test_daily_driver.kova"

run_suite "kova_terminal_desktop_version" "${BIN_DIR}/kova-terminal-desktop" --version
run_suite "kova_terminal_desktop_smoke" "${BIN_DIR}/kova-terminal-desktop" --smoke
run_suite "kova_terminal_perf_bench_smoke" "${BIN_DIR}/kova-terminal-perf-bench" --quick
run_suite "kova_terminal_mux_cli_smoke" "${BIN_DIR}/kova-terminal-mux" --version
run_suite "kova_terminal_cli_smoke" "${BIN_DIR}/kova-terminal" --version
run_suite "kova_terminal_cli_headless_smoke" "${BIN_DIR}/kova-terminal" --smoke
run_suite "kova_terminal_visual_report_tests" "${BIN_DIR}/kova-terminal-visual-report" --out-dir "${OUT_DIR}/visual-report-test-out"

# POSIX-only Python PTY E2E suites.
if [[ "$(uname -s)" != MINGW* && "$(uname -s)" != MSYS* && "$(uname -s)" != CYGWIN* ]]; then
    run_suite "kova_terminal_pty_e2e" "${PYTHON_BIN}" tests/e2e/test_terminal_pty_e2e.py -v
    run_suite "kova_terminal_stage3_e2e" "${PYTHON_BIN}" tests/e2e/test_terminal_stage3_e2e.py -v
fi

echo "All ${PASSED} test suites passed."

echo "=== Type check terminal modules and command entrypoints ==="
KOVA_FILES=()
while IFS= read -r f; do
    KOVA_FILES+=("$f")
done < <(find x/terminal cmd -name '*.kova' | sort)
"${KOVA_BIN}" check "${KOVA_FILES[@]}"
