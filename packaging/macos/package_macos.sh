#!/usr/bin/env bash
# macOS release packager for Kova Terminal (.app + .dmg + SHA256SUMS.txt)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

BINARY_PATH="${1:-${ROOT_DIR}/build/kova-terminal}"
VERSION="${2:-0.1.0}"
ARCH="${3:-arm64}"
OUTPUT_DIR="${4:-${ROOT_DIR}/dist/macos-${ARCH}}"

if [[ ! -x "${BINARY_PATH}" ]]; then
    echo "ERROR: kova-terminal binary not found or not executable: ${BINARY_PATH}" >&2
    exit 1
fi

CLEAN_VER="${VERSION#v}"
mkdir -p "${OUTPUT_DIR}"
APP_BUNDLE="${OUTPUT_DIR}/Kova Terminal.app"
rm -rf "${APP_BUNDLE}"
mkdir -p \
    "${APP_BUNDLE}/Contents/MacOS" \
    "${APP_BUNDLE}/Contents/Resources/terminfo"

install -m 0755 "${BINARY_PATH}" "${APP_BUNDLE}/Contents/MacOS/kova-terminal"
sed "s/__KOVA_VERSION__/${CLEAN_VER}/g" "${ROOT_DIR}/packaging/macos/Info.plist" \
    > "${APP_BUNDLE}/Contents/Info.plist"
install -m 0644 "${ROOT_DIR}/packaging/icons/kova-terminal.svg" \
    "${APP_BUNDLE}/Contents/Resources/kova-terminal.svg"
install -m 0644 "${ROOT_DIR}/packaging/icons/kova-terminal-256.png" \
    "${APP_BUNDLE}/Contents/Resources/kova-terminal.png"
install -m 0644 "${ROOT_DIR}/packaging/terminfo/kova-terminal.terminfo" \
    "${APP_BUNDLE}/Contents/Resources/terminfo/kova-terminal.terminfo"

if command -v tic >/dev/null 2>&1; then
    tic -x -o "${APP_BUNDLE}/Contents/Resources/terminfo" \
        "${ROOT_DIR}/packaging/terminfo/kova-terminal.terminfo"
fi

# Verify bundled binary before signing/archiving
"${APP_BUNDLE}/Contents/MacOS/kova-terminal" --version
"${APP_BUNDLE}/Contents/MacOS/kova-terminal" --smoke

if [[ -n "${APPLE_SIGN_IDENTITY:-}" ]] && command -v codesign >/dev/null 2>&1; then
    codesign --force --options runtime --timestamp --deep \
        --sign "${APPLE_SIGN_IDENTITY}" "${APP_BUNDLE}"
fi

# Create .app archive and .dmg disk image
TAR_OUT="${OUTPUT_DIR}/kova-terminal-${VERSION}-macos-${ARCH}.app.tar.gz"
tar -C "${OUTPUT_DIR}" -czf "${TAR_OUT}" "Kova Terminal.app"

DMG_OUT="${OUTPUT_DIR}/kova-terminal-${VERSION}-macos-${ARCH}.dmg"
if command -v hdiutil >/dev/null 2>&1; then
    DMG_STAGE="${OUTPUT_DIR}/dmg-stage"
    rm -rf "${DMG_STAGE}" "${DMG_OUT}"
    mkdir -p "${DMG_STAGE}"
    cp -a "${APP_BUNDLE}" "${DMG_STAGE}/"
    ln -s /Applications "${DMG_STAGE}/Applications"
    hdiutil create -volname "Kova Terminal ${CLEAN_VER}" \
        -srcfolder "${DMG_STAGE}" -ov -format UDZO "${DMG_OUT}"
    rm -rf "${DMG_STAGE}"
fi

(
    cd "${OUTPUT_DIR}"
    rm -f SHA256SUMS.txt
    shasum -a 256 kova-terminal-* > SHA256SUMS.txt
)

echo "macOS artifacts created in ${OUTPUT_DIR}:"
cat "${OUTPUT_DIR}/SHA256SUMS.txt"
