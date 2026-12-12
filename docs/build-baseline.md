# Desktop reference build

[TERMINA-60](https://linear.app/jihuayu/issue/TERMINA-60) pins the compiler source, bitcode seed, LLVM lock manifests and UI checkout in [toolchain.lock.json](../scripts/toolchain.lock.json). The reference is a candidate until the native runner matrix passes. The current desktop build still uses CMake. TERMINA-37 owns its replacement.

## Failure evidence

[Terminal run 48920807148](https://github.com/jihuayu/terminal/actions/runs/48920807148) checked out terminal 4857aaf and UI fb2469d58aee4b79f1377285c6402dceba1756d4. The setup action logged only the nightly selector. The exact terminal SDK version cannot be recovered from this log. [UI run 48981956204](https://github.com/kova-pl/ui/actions/runs/48981956204) logged Linux SDK 0.4.5-nightly.202612120913 with archive SHA-256 6c7ae0df8156861cdcc145790809c6e6e54eaa90074d3648253ba874b67810c2. Both runs rejected @io with E0800. The current source pin includes io in compiler/annotations.kova. Build directly from its checked seed. KOV-1567 remains a separate migration.

## Reproduce

Use a clean checkout with Python 3.12, CMake, Ninja, zstd and the system packages in [.github/actions/terminal-sdk/action.yml](../.github/actions/terminal-sdk/action.yml). On Windows use the MSVC x64 developer shell with VCPKG_INSTALLATION_ROOT and Git LF checkouts. The script uses upstream checksummed toolchain downloads.

```sh
python3 scripts/test_toolchain.py
python3 scripts/toolchain.py pins
for pair in compiler:kova ui:ui; do
  name="${pair%:*}"
  ref=$(python3 scripts/toolchain.py pins | sed -n "s/^$name=//p")
  dest="deps/kova-$name"
  git init "$dest"
  git -C "$dest" fetch --depth 1 "https://github.com/kova-pl/${pair#*:}.git" "$ref"
  git -C "$dest" checkout --detach FETCH_HEAD
done
python3 scripts/toolchain.py bootstrap
export KOVA_SDK_DIR="$PWD/deps/terminal-sdk"
export PATH="$KOVA_SDK_DIR/bin:$PATH"
python3 scripts/toolchain.py verify
bash scripts/test.sh
python3 scripts/toolchain.py report
```

Windows uses pwsh -File scripts/test.ps1 in place of bash scripts/test.sh. Verify executes a standalone @io check and prints compiler identity before building. The scheduled nightly job keeps the UI revision fixed and records SDK version and digest independently. A rejected annotation fails the job.

After the build, inspect build/terminal-provenance.json and build/Testing/Temporary/LastTest.log. The report requires the desktop executable, mux, askpass and SDK test binary. The POSIX PTY suite checks echo, exit and resize against real OS children. Those checks and headless smoke cannot certify native window presentation. Windows ConPTY evidence must be recorded separately.

Upgrade both source pins and rehash all three files using SHA-256 in one PR. Require the compiler probe, three desktop CI jobs and a matching artifact report before promoting a candidate. Compare the same PTY fixtures and retain failing reports. Roll back to a previously validated lock as a unit, then rebuild from a clean checkout.

## 0.5 migration

The pinned UI commit is from kova-pl/ui#219. The compiler requires the C ABI spelling `extern "C"`, String and public std.bytes and std.task APIs. The obsolete inline hints were removed, retaining no_alloc, no_suspend and io checks. Vi mode imports key codes from the input encoder to avoid conflicting private declarations. On Linux the source compiler checked the command entry points and produced a desktop entry object. The OSC 7501 and 7577 suites passed seven cases. These are partial checks and do not establish desktop linking or frame timing.
