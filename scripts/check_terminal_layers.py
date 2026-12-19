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
RETIRED = re.compile(r"c_abi_exports|kova_kview_rt")
IMPORT = re.compile(r"^\s*(?:pub\s+)?import\s+([\w.]+)")


def violations(path):
    parts = path.parts
    blocked = ()
    if parts[:2] == ("x", "terminal") and path.suffix == ".kova":
        blocked = FORBIDDEN.get(parts[2], ())
    for number, line in enumerate((ROOT / path).read_text(errors="replace").splitlines(), 1):
        for symbol in RETIRED.findall(line):
            yield f"{path}:{number}: retired symbol {symbol}"
        match = IMPORT.match(line)
        if match:
            module = match[1].rstrip(".")
            if any(module == prefix or module.startswith(prefix + ".") for prefix in blocked):
                yield f"{path}:{number}: {parts[2]} cannot import {module}"


def main():
    paths = [Path("CMakeLists.txt")]
    for tree in ("x", "cmd"):
        paths.extend(p.relative_to(ROOT) for p in (ROOT / tree).rglob("*")
                     if not p.is_symlink() and p.is_file())
    errors = [error for path in sorted(paths) for error in violations(path)]
    for error in errors:
        print(error, file=sys.stderr)
    print(f"Terminal layers: {len(errors)} violations")
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
