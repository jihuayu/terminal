<!-- BEGIN KOVA-ORG-GOVERNANCE v1 -->
## Org Governance & Contribution Contract
- **License**: Outbound `Apache-2.0 OR MIT` (inbound `Apache-2.0 AND MIT`); brand assets excluded (`TRADEMARK.md`).
- **IP Hygiene**: Never copy confidential, proprietary, or incompatible copyleft (GPL/AGPL/LGPL/MPL) code; identify permissive third-party material before merge.
- **Accountability & Provenance**: Every PR requires an accountable human submitter/reviewer before merge. Never emit `Signed-off-by:` for any `[bot]` or model; record agent tooling via `Co-authored-by: <agent>[bot] <...>` or `Assisted-by: <tool>`.
- **Canonical Policy**: https://github.com/kova-pl/.github (`GOVERNANCE.md`, `AI_POLICY.md`, `CONTRIBUTING.md`, `TRADEMARK.md`).
<!-- END KOVA-ORG-GOVERNANCE v1 -->

## Toolchain Version
- **Kova Compiler & Stdlib**: This repository builds and tests against Kova 0.5.0 nightly **`0.0.0-nightly.202612242142`** using pure `kova build --release` (`mod.kova` + `src/pal/build_native_pal.py`, zero CMake/Ninja/CTest; outputs in `kova-out/bin/` and `kova-out/lib/`). Pass `-Dobs=false` to build with `--obs=off`.
- **UI Dependency**: Consumes public APIs from `kova-pl/ui` (`a68f85b419f898bd17dc0d34c7c80b1b4535ea0a`) via `deps/kova-ui` (or `$KOVA_UI_DIR`) and `x/{app,dev,infra,pal,ui}` symlinks/junctions created automatically by `src/pal/build_native_pal.py`.
- **Build & Verification**:
  - POSIX (Linux/macOS): `bash scripts/test.sh` (runs `kova build --release`, all 19 cross-platform suites + 2 POSIX PTY E2E suites, and `kova check`).
  - Windows: `pwsh scripts/test.ps1` (auto-imports VS 2022 `vcvars64.bat`, ConPTY PAL with fallback to `kernel32.dll`, Direct2D/DirectWrite + inbox ICU via `kova-pl/ui`, `core.autocrlf=false` with LF endings).
