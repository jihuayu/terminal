<!-- BEGIN KOVA-ORG-GOVERNANCE v1 -->
## Org Governance & Contribution Contract
- **License**: Outbound `Apache-2.0 OR MIT` (inbound `Apache-2.0 AND MIT`); brand assets excluded (`TRADEMARK.md`).
- **IP Hygiene**: Never copy confidential, proprietary, or incompatible copyleft (GPL/AGPL/LGPL/MPL) code; identify permissive third-party material before merge.
- **Accountability & Provenance**: Every PR requires an accountable human submitter/reviewer before merge. Never emit `Signed-off-by:` for any `[bot]` or model; record agent tooling via `Co-authored-by: <agent>[bot] <...>` or `Assisted-by: <tool>`.
- **Canonical Policy**: https://github.com/kova-pl/.github (`GOVERNANCE.md`, `AI_POLICY.md`, `CONTRIBUTING.md`, `TRADEMARK.md`).
<!-- END KOVA-ORG-GOVERNANCE v1 -->

## Architecture

Read [ARCHITECTURE.md](ARCHITECTURE.md) and the [migration map](docs/migration-map.md). Run `python3 scripts/check_architecture.py` and `python3 scripts/test_architecture.py` before review.

## Toolchain Version
- **Kova Compiler & Stdlib**: Resolve exact compiler and UI commits from scripts/toolchain.lock.json. See docs/build-baseline.md for the seed build and dialect probe.
- **UI Dependency**: Use public Kova UI exports. Existing private imports and native host calls are migration debt.
- **Windows Build & Verification**: Use `pwsh scripts/test.ps1` (ConPTY PAL with optional app-local `conpty.dll` + `OpenConsole.exe` and fallback to `kernel32.dll`, Direct2D/DirectWrite + inbox ICU via `kova-pl/ui`, `core.autocrlf=false` with LF endings).
