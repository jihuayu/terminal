#!/usr/bin/env bash
# Linux release packager for Kova Terminal (.tar.zst + .deb + SHA256SUMS.txt)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

BINARY_PATH="${1:-${ROOT_DIR}/build/kova-terminal}"
VERSION="${2:-0.1.0}"
ARCH="${3:-$(uname -m)}"
OUTPUT_DIR="${4:-${ROOT_DIR}/dist/linux-${ARCH}}"

if [[ ! -x "${BINARY_PATH}" ]]; then
    echo "ERROR: kova-terminal binary not found or not executable: ${BINARY_PATH}" >&2
    exit 1
fi

case "${ARCH}" in
    x86_64|amd64)
        TAR_ARCH="x86_64"
        DEB_ARCH="amd64"
        ;;
    aarch64|arm64)
        TAR_ARCH="aarch64"
        DEB_ARCH="arm64"
        ;;
    *)
        TAR_ARCH="${ARCH}"
        DEB_ARCH="${ARCH}"
        ;;
esac

mkdir -p "${OUTPUT_DIR}"
STAGE_ROOT="${OUTPUT_DIR}/stage-kova-terminal-${VERSION}-linux-${TAR_ARCH}"
rm -rf "${STAGE_ROOT}"
mkdir -p \
    "${STAGE_ROOT}/usr/bin" \
    "${STAGE_ROOT}/usr/share/applications" \
    "${STAGE_ROOT}/usr/share/icons/hicolor/scalable/apps" \
    "${STAGE_ROOT}/usr/share/icons/hicolor/256x256/apps" \
    "${STAGE_ROOT}/usr/share/kio/servicemenus" \
    "${STAGE_ROOT}/usr/share/nautilus-python/extensions" \
    "${STAGE_ROOT}/usr/share/kova-terminal/terminfo" \
    "${STAGE_ROOT}/usr/share/terminfo"

install -m 0755 "${BINARY_PATH}" "${STAGE_ROOT}/usr/bin/kova-terminal"
install -m 0644 "${ROOT_DIR}/packaging/linux/kova-terminal.desktop" \
    "${STAGE_ROOT}/usr/share/applications/kova-terminal.desktop"
install -m 0644 "${ROOT_DIR}/packaging/linux/kova-terminal-open-here.desktop" \
    "${STAGE_ROOT}/usr/share/kio/servicemenus/kova-terminal-open-here.desktop"
install -m 0644 "${ROOT_DIR}/packaging/linux/nautilus-open-kova-terminal.py" \
    "${STAGE_ROOT}/usr/share/nautilus-python/extensions/nautilus-open-kova-terminal.py"
install -m 0644 "${ROOT_DIR}/packaging/icons/kova-terminal.svg" \
    "${STAGE_ROOT}/usr/share/icons/hicolor/scalable/apps/kova-terminal.svg"
install -m 0644 "${ROOT_DIR}/packaging/icons/kova-terminal-256.png" \
    "${STAGE_ROOT}/usr/share/icons/hicolor/256x256/apps/kova-terminal.png"
install -m 0644 "${ROOT_DIR}/packaging/terminfo/kova-terminal.terminfo" \
    "${STAGE_ROOT}/usr/share/kova-terminal/terminfo/kova-terminal.terminfo"

if command -v tic >/dev/null 2>&1; then
    tic -x -o "${STAGE_ROOT}/usr/share/terminfo" \
        "${ROOT_DIR}/packaging/terminfo/kova-terminal.terminfo"
fi

# Verify binary sanity right out of staged root
"${STAGE_ROOT}/usr/bin/kova-terminal" --version
"${STAGE_ROOT}/usr/bin/kova-terminal" --smoke

# 1. Portable compressed tarball (.tar.zst preferred, .tar.gz fallback)
TAR_BASE="kova-terminal-${VERSION}-linux-${TAR_ARCH}"
if command -v zstd >/dev/null 2>&1; then
    tar -C "${STAGE_ROOT}" -cf - usr | zstd -19 -T0 -o "${OUTPUT_DIR}/${TAR_BASE}.tar.zst"
else
    tar -C "${STAGE_ROOT}" -czf "${OUTPUT_DIR}/${TAR_BASE}.tar.gz" usr
fi

# 2. Debian .deb package (when dpkg-deb is available)
if command -v dpkg-deb >/dev/null 2>&1; then
    DEB_DIR="${OUTPUT_DIR}/deb-root"
    rm -rf "${DEB_DIR}"
    cp -a "${STAGE_ROOT}" "${DEB_DIR}"
    mkdir -p "${DEB_DIR}/DEBIAN"
    cat > "${DEB_DIR}/DEBIAN/control" <<EOF
Package: kova-terminal
Version: ${VERSION#v}
Section: utils
Priority: optional
Architecture: ${DEB_ARCH}
Maintainer: Kova Terminal Team <noreply@kova.dev>
Description: GPU-accelerated Pure-Kova terminal emulator and developer workbench
 Fast, native GPU-accelerated terminal emulator with VT220/xterm-256color/TrueColor,
 Kitty graphics, split panes, command blocks, SSH askpass integration, and built-in
 developer inspector.
EOF
    dpkg-deb --build --root-owner-group "${DEB_DIR}" \
        "${OUTPUT_DIR}/kova-terminal_${VERSION#v}_${DEB_ARCH}.deb"
    rm -rf "${DEB_DIR}"
fi

rm -rf "${STAGE_ROOT}"

# 3. Emit SHA-256 checksums
(
    cd "${OUTPUT_DIR}"
    rm -f SHA256SUMS.txt
    sha256sum kova-terminal* > SHA256SUMS.txt
)

echo "Linux artifacts created in ${OUTPUT_DIR}:"
cat "${OUTPUT_DIR}/SHA256SUMS.txt"
