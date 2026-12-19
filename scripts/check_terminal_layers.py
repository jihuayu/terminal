"""Check terminal imports and retired build symbols without following UI links."""

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
HEADLESS = ("x.ui", "x.dev", "x.app", "x.terminal.surface", "x.terminal.app")
FORBIDDEN = {
    "core": HEADLESS,
    "mux": HEADLESS,
    "lens": HEADLESS,
    "surface": ("x.terminal.app",),
}
RETIRED_MODULES = ("x.terminal.view", "x.terminal.workbench")
VT_ABI = re.compile(r'extern\s+"c"\s+fn\s+kova_vt_session_\w+')
RETIRED = re.compile(r"c_abi_exports|kova_kview_rt")
IMPORT = re.compile(r"^\s*(?:pub\s+)?import\s+([\w.]+)")


def violations(path):
    parts = path.parts
    blocked = RETIRED_MODULES
    if parts[:2] == ("x", "terminal") and path.suffix == ".kova":
        blocked += FORBIDDEN.get(parts[2], ())
    source = (ROOT / path).read_text(errors="replace")
    if parts[0] == "cmd" and path.suffix == ".kova":
        for abi in VT_ABI.finditer(source):
            number = source.count("\n", 0, abi.start()) + 1
            yield f"{path}:{number}: retired VT session ABI"
    for number, line in enumerate(source.splitlines(), 1):
        for symbol in RETIRED.findall(line):
            yield f"{path}:{number}: retired symbol {symbol}"
        match = IMPORT.match(line)
        if match:
            module = match[1].rstrip(".")
            if any(module == prefix or module.startswith(prefix + ".") for prefix in blocked):
                yield f"{path}:{number}: cannot import {module}"


def main():
    paths = [Path("CMakeLists.txt")]
    paths.extend(p.relative_to(ROOT) for p in (ROOT / "tests").rglob("*.kova"))
    for tree in ("x/terminal", "cmd"):
        paths.extend(p.relative_to(ROOT) for p in (ROOT / tree).rglob("*")
                     if not p.is_symlink() and p.is_file())
    errors = [error for path in sorted(paths) for error in violations(path)]
    for module in RETIRED_MODULES:
        directory = Path(*module.split("."))
        if (ROOT / directory).exists():
            errors.append(f"{directory}: retired terminal layer")
    for error in errors:
        print(error, file=sys.stderr)
    print(f"Terminal layers: {len(errors)} violations")
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
