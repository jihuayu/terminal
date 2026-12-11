<!-- BEGIN KOVA-ORG-GOVERNANCE v1 -->
## Org Governance & Contribution Contract
- **License**: Outbound `Apache-2.0 OR MIT` (inbound `Apache-2.0 AND MIT`); brand assets excluded (`TRADEMARK.md`).
- **IP Hygiene**: Never copy confidential, proprietary, or incompatible copyleft (GPL/AGPL/LGPL/MPL) code; identify permissive third-party material before merge.
- **Accountability & Provenance**: Every PR requires an accountable human submitter/reviewer before merge. Never emit `Signed-off-by:` for any `[bot]` or model; record agent tooling via `Co-authored-by: <agent>[bot] <...>` or `Assisted-by: <tool>`.
- **Canonical Policy**: https://github.com/kova-pl/.github (`GOVERNANCE.md`, `AI_POLICY.md`, `CONTRIBUTING.md`, `TRADEMARK.md`).
<!-- END KOVA-ORG-GOVERNANCE v1 -->

## Toolchain Version
- **Kova Compiler & Stdlib**: This repository builds and tests against **`kova` branch `dev/0.4.6`** (`kova 0.5.0-breaking` / RC2: explicit numeric cast builtins `builtin.truncate`/`builtin.bitcast`/`builtin.lossy_to`/`builtin.to` and explicit `@io` effect annotations on FFI boundaries).
- **UI Dependency**: Consumes public APIs from `kova-pl/ui` (`x.ui`, `x.infra`, `kova/ffi/kova_app_infra_abi.h`) aligned to the same `dev/0.4.6` Kova toolchain.
- **Windows Build & Verification**: Use `pwsh scripts/test.ps1` (ConPTY PAL with optional app-local `conpty.dll` + `OpenConsole.exe` and fallback to `kernel32.dll`, Direct2D/DirectWrite + inbox ICU via `kova-pl/ui`, `core.autocrlf=false` with LF endings).
