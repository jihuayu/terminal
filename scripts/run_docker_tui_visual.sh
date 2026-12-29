#!/usr/bin/env bash
set -euo pipefail

# Manual-only Docker Linux TUI Visual Showcase Suite for Kova Terminal.
# Disabled by default everywhere (never runs during normal test runs or CI).

ALL_CASES=(
    "markdown_glow"
    "code_bat"
    "image_chafa_kitty"
    "dashboard_btop"
    "multipane_tmux"
    "editor_neovim"
    "process_htop"
)

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/kova-out/bin"
OUT_DIR="reports/docker-tui"
CASES_CSV=""
WIDTH=1280
HEIGHT=800
FONT_SIZE=15
AUTO_EXIT_MS=6000
IMAGE_TAG="kova-tui-lab:latest"
TERM_NAME="xterm-256color"
NO_BUILD=0
DRY_RUN=0
VALIDATE_ONLY=0

usage() {
    cat <<'EOF'
Usage: scripts/run_docker_tui_visual.sh [options]

Manual-only Docker Linux TUI visual showcase runner (disabled by default in CI).

Options:
  --build-dir <dir>      Directory containing kova-terminal (default: ./kova-out/bin)
  --out-dir <dir>        Output report directory (default: reports/docker-tui)
  --cases <c1,c2,...>    Comma-separated case filter (default: all 7 cases)
  --width <px>           Capture width in pixels (default: 1280)
  --height <px>          Capture height in pixels (default: 800)
  --font-size <px>       Font size in pixels (default: 15)
  --auto-exit-ms <ms>    Headless auto-exit timeout in ms (default: 6000)
  --image <tag>          Docker image tag (default: kova-tui-lab:latest)
  --term <name>          TERM value inside container (default: xterm-256color)
  --no-build             Reuse cached Docker image without running docker build
  --dry-run              Validate assets and print commands without running Docker
  --validate-only        Validate Dockerfile, fixtures, and scripts only
  -h, --help             Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --cases) CASES_CSV="$2"; shift 2 ;;
        --width) WIDTH="$2"; shift 2 ;;
        --height) HEIGHT="$2"; shift 2 ;;
        --font-size) FONT_SIZE="$2"; shift 2 ;;
        --auto-exit-ms) AUTO_EXIT_MS="$2"; shift 2 ;;
        --image) IMAGE_TAG="$2"; shift 2 ;;
        --term) TERM_NAME="$2"; shift 2 ;;
        --no-build) NO_BUILD=1; shift ;;
        --dry-run) DRY_RUN=1; shift ;;
        --validate-only) VALIDATE_ONLY=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *)
            echo "ERROR: unknown argument '$1'" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [[ "${OUT_DIR}" != /* ]]; then
    OUT_DIR="${ROOT_DIR}/${OUT_DIR}"
fi
if [[ "${BUILD_DIR}" != /* ]]; then
    BUILD_DIR="${ROOT_DIR}/${BUILD_DIR}"
fi

SELECTED_CASES=()
if [[ -z "${CASES_CSV}" ]]; then
    SELECTED_CASES=("${ALL_CASES[@]}")
else
    IFS=',' read -r -a raw_cases <<< "${CASES_CSV}"
    for item in "${raw_cases[@]}"; do
        trimmed="$(printf '%s' "${item}" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
        if [[ -n "${trimmed}" ]]; then
            SELECTED_CASES+=("${trimmed}")
        fi
    done
fi

is_valid_case() {
    local needle="$1"
    for c in "${ALL_CASES[@]}"; do
        if [[ "${c}" == "${needle}" ]]; then
            return 0
        fi
    done
    return 1
}

for c in "${SELECTED_CASES[@]}"; do
    if ! is_valid_case "${c}"; then
        echo "ERROR: unknown Docker TUI case '${c}'. Valid cases: ${ALL_CASES[*]}" >&2
        exit 2
    fi
done

validate_assets() {
    local required=(
        "tests/docker_tui/Dockerfile"
        "tests/docker_tui/run_case.sh"
        "tests/docker_tui/sample.md"
        "tests/docker_tui/sample.kova"
        "tests/docker_tui/README.md"
        "packaging/terminfo/kova-terminal.terminfo"
        "packaging/icons/kova-terminal-256.png"
    )
    for rel in "${required[@]}"; do
        if [[ ! -f "${ROOT_DIR}/${rel}" ]]; then
            echo "ERROR: required Docker TUI asset missing: ${rel}" >&2
            exit 1
        fi
    done

    for lf_rel in "tests/docker_tui/Dockerfile" "tests/docker_tui/run_case.sh"; do
        if grep -q $'\r' "${ROOT_DIR}/${lf_rel}"; then
            echo "ERROR: CRLF line ending detected in Linux container asset: ${lf_rel}" >&2
            exit 1
        fi
    done

    for needle in "FROM " "ENTRYPOINT " "kova-terminal.terminfo" "run_case.sh"; do
        if ! grep -Fq "${needle}" "${ROOT_DIR}/tests/docker_tui/Dockerfile"; then
            echo "ERROR: tests/docker_tui/Dockerfile missing directive/reference: ${needle}" >&2
            exit 1
        fi
    done

    for case_name in "${ALL_CASES[@]}"; do
        if ! grep -Fq "${case_name})" "${ROOT_DIR}/tests/docker_tui/run_case.sh"; then
            echo "ERROR: tests/docker_tui/run_case.sh missing handler for case: ${case_name}" >&2
            exit 1
        fi
    done
}

read_png_dimensions() {
    local path="$1"
    if [[ ! -f "${path}" ]]; then
        return 1
    fi
    if command -v python3 >/dev/null 2>&1; then
        python3 - "${path}" <<'PY'
import struct, sys
data = open(sys.argv[1], "rb").read(24)
if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n":
    sys.exit(1)
w, h = struct.unpack(">II", data[16:24])
print(f"{w}x{h}")
PY
        return $?
    fi
    # Portable POSIX fallback using od if python3 is unavailable.
    local sig
    sig="$(od -An -tx1 -N8 "${path}" | tr -d ' \n')"
    if [[ "${sig}" != "89504e470d0a1a0a" ]]; then
        return 1
    fi
    local wh_hex
    wh_hex="$(od -An -tx1 -j16 -N8 "${path}" | tr -d ' \n')"
    local w=$((16#${wh_hex:0:8}))
    local h=$((16#${wh_hex:8:8}))
    printf '%dx%d\n' "${w}" "${h}"
}

validate_assets

if [[ "${VALIDATE_ONLY}" -eq 1 ]]; then
    echo "[OK] Docker Linux TUI visual suite validation passed."
    echo "     Dockerfile : ${ROOT_DIR}/tests/docker_tui/Dockerfile"
    echo "     Cases (${#SELECTED_CASES[@]})  : ${SELECTED_CASES[*]}"
    echo "     Viewport   : ${WIDTH}x${HEIGHT} @ ${FONT_SIZE}px (auto-exit ${AUTO_EXIT_MS}ms)"
    exit 0
fi

KOVA_BIN="${BUILD_DIR}/kova-terminal"
if [[ ! -x "${KOVA_BIN}" && -x "${BUILD_DIR}/kova-terminal.exe" ]]; then
    KOVA_BIN="${BUILD_DIR}/kova-terminal.exe"
fi

if [[ "${DRY_RUN}" -eq 1 ]]; then
    echo "[DRY-RUN] Manual Docker Linux TUI Visual Showcase Suite"
    if [[ "${NO_BUILD}" -eq 0 ]]; then
        echo "  build : docker build -t ${IMAGE_TAG} -f tests/docker_tui/Dockerfile ."
    else
        echo "  build : (skipped via --no-build, reusing ${IMAGE_TAG})"
    fi
    for case_name in "${SELECTED_CASES[@]}"; do
        docker_cmd="exec docker run --rm -it -e TERM=${TERM_NAME} -e COLORTERM=truecolor ${IMAGE_TAG} ${case_name}"
        echo "  case  : ${case_name} -> shots/${case_name}.png"
        echo "    cmd : \"${KOVA_BIN}\" --headless --no-shell-integration --width ${WIDTH} --height ${HEIGHT} --font-size ${FONT_SIZE} --shell /bin/sh --cmd \"${docker_cmd}\" --screenshot \"${OUT_DIR}/shots/${case_name}.png\" --auto-exit-ms ${AUTO_EXIT_MS}"
    done
    echo "  report: ${OUT_DIR}/report.md"
    exit 0
fi

if ! command -v docker >/dev/null 2>&1; then
    echo "[SKIP] Docker CLI not found in PATH; install/start Docker and re-run scripts/run_docker_tui_visual.sh."
    exit 0
fi

if ! docker info >/dev/null 2>&1; then
    echo "[SKIP] Docker daemon is not running; start Docker Desktop/Engine and re-run scripts/run_docker_tui_visual.sh."
    exit 0
fi

if [[ ! -x "${KOVA_BIN}" ]]; then
    echo "ERROR: kova-terminal binary not found: ${KOVA_BIN} (run 'kova build --release' first, or pass --build-dir)" >&2
    exit 1
fi

if [[ "${NO_BUILD}" -eq 0 ]]; then
    echo "Building Docker Linux TUI lab image '${IMAGE_TAG}'..."
    docker build -t "${IMAGE_TAG}" -f "${ROOT_DIR}/tests/docker_tui/Dockerfile" "${ROOT_DIR}"
fi

SHOTS_DIR="${OUT_DIR}/shots"
mkdir -p "${SHOTS_DIR}"

REPORT_PATH="${OUT_DIR}/report.md"
SUMMARY_ROWS=()
DETAIL_SECTIONS=()
PASSED=0
TOTAL="${#SELECTED_CASES[@]}"

for case_name in "${SELECTED_CASES[@]}"; do
    shot_path="${SHOTS_DIR}/${case_name}.png"
    rm -f "${shot_path}"

    docker_cmd="exec docker run --rm -it -e TERM=${TERM_NAME} -e COLORTERM=truecolor ${IMAGE_TAG} ${case_name}"
    display_cmd="kova-terminal --headless --no-shell-integration --width ${WIDTH} --height ${HEIGHT} --font-size ${FONT_SIZE} --shell /bin/sh --cmd \"${docker_cmd}\" --screenshot shots/${case_name}.png --auto-exit-ms ${AUTO_EXIT_MS}"

    echo "Capturing [${case_name}] (${WIDTH}x${HEIGHT} @ ${FONT_SIZE}px)..."
    set +e
    "${KOVA_BIN}" \
        --headless \
        --no-shell-integration \
        --width "${WIDTH}" \
        --height "${HEIGHT}" \
        --font-size "${FONT_SIZE}" \
        --shell /bin/sh \
        --cmd "${docker_cmd}" \
        --screenshot "${shot_path}" \
        --auto-exit-ms "${AUTO_EXIT_MS}"
    exit_code=$?
    set -e

    status="FAIL"
    dims="-"
    size_bytes="0"
    if dims_out="$(read_png_dimensions "${shot_path}" 2>/dev/null)"; then
        status="PASS"
        dims="${dims_out}"
        size_bytes="$(wc -c < "${shot_path}" | tr -d ' ')"
        PASSED=$((PASSED + 1))
    fi

    SUMMARY_ROWS+=("| \`${case_name}\` | **${status}** | ${dims} | ${size_bytes} B | ${exit_code} |")
    if [[ "${status}" == "PASS" ]]; then
        DETAIL_SECTIONS+=("$(printf '### `%s` (%s)\n\n- **Command**: `%s`\n- **Dimensions**: `%s` (%s B)\n\n![%s](shots/%s.png)\n' \
            "${case_name}" "${status}" "${display_cmd}" "${dims}" "${size_bytes}" "${case_name}" "${case_name}")")
    else
        DETAIL_SECTIONS+=("$(printf '### `%s` (%s)\n\n- **Command**: `%s`\n- **Dimensions**: `%s` (%s B)\n\n> Screenshot missing or invalid PNG (`shots/%s.png`).\n' \
            "${case_name}" "${status}" "${display_cmd}" "${dims}" "${size_bytes}" "${case_name}")")
    fi
done

TIMESTAMP_UTC="$(date -u '+%Y-%m-%d %H:%M:%S UTC')"
{
    echo "# Kova Terminal — Docker Linux TUI Visual Showcase Report"
    echo ""
    echo "- **Generated**: ${TIMESTAMP_UTC}"
    echo "- **Image**: \`${IMAGE_TAG}\`"
    echo "- **Viewport**: \`${WIDTH}x${HEIGHT}\` @ \`${FONT_SIZE}px\` (\`TERM=${TERM_NAME}\`, \`COLORTERM=truecolor\`)"
    echo "- **Summary**: **${PASSED} / ${TOTAL}** screenshots captured"
    echo ""
    echo "## Checkpoint Summary"
    echo ""
    echo "| Case | Status | Dimensions | PNG Size | Exit Code |"
    echo "| :--- | :---: | :---: | ---: | ---: |"
    for row in "${SUMMARY_ROWS[@]}"; do
        echo "${row}"
    done
    echo ""
    echo "## Captured Screenshots"
    echo ""
    for section in "${DETAIL_SECTIONS[@]}"; do
        printf '%s\n' "${section}"
    done
} > "${REPORT_PATH}"

echo "Docker Linux TUI visual report ready (${PASSED}/${TOTAL} captured): ${REPORT_PATH}"
if [[ "${PASSED}" -lt "${TOTAL}" ]]; then
    exit 1
fi
exit 0
