#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
export KOVA="${KOVA_BIN:-$(command -v kova)}"
mkdir -p build
"$KOVA" build tests/headless_session/main.kova -o build/test_headless
build/test_headless
python3 scripts/test_headless_abi.py
PAL="${1:-$PWD/build/libkova_ui_sys_pal_static.a}"
test -f "$PAL" || { echo "Build kova_ui_sys_pal_static first or pass its archive path" >&2; exit 1; }
"$KOVA" build tests/real_pty/main.kova --system-libs --link-lib="$PAL" --link-lib=-ldl --link-lib=-lutil -o build/test_real_pty
timeout 10 build/test_real_pty
