"""Audit terminal ABI consumers and detect drift against a repository revision."""

import argparse
from collections import defaultdict
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
BRIDGE = "x/terminal/ffi/c_abi_exports.kova"
SIGNATURE = re.compile(r"@export(?:\(\"(\w+)\"\))?\s+(?:@\w+\s+)*pub fn\s+(\w+)\s*\(([^)]*)\)\s*(?:->\s*([^\{\n]+))?")


def exports(source):
    found = {}
    for alias, name, params, result in SIGNATURE.findall(source):
        name = alias or name
        types = [item.split(":", 1)[-1].strip() for item in params.split(",") if item.strip()]
        if name in found:
            raise ValueError(f"duplicate export {name}")
        found[name] = (types, result.strip() or "void")
    if not found or len(found) != len(re.findall(r"(?m)^@export\b", source)):
        raise ValueError("unrecognized export form, review the ABI scanner")
    return found


def consumers():
    uses = defaultdict(set)
    for folder in ("benchmarks", "cmd", "tests", "x/terminal"):
        for path in (ROOT / folder).rglob("*"):
            if path.suffix not in (".kova", ".c", ".m", ".py"):
                continue
            relative = path.relative_to(ROOT).as_posix()
            if relative == BRIDGE:
                continue
            source = path.read_text(encoding="utf8")
            for name in re.findall(r"\b(kova_\w+)\b", source):
                uses[name].add(relative)
    return uses


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", help="fail on changed or removed exported signatures")
    parser.add_argument("--list", action="store_true", help="TSV of possible local consumers")
    args = parser.parse_args()
    current = exports((ROOT / BRIDGE).read_text())
    uses = consumers()
    if args.list:
        for name in sorted(current):
            print(name, ",".join(sorted(uses[name])) or "external-or-unknown", sep="\t")
    print(f"{len(current)} exports, {sum(bool(uses[k]) for k in current)} with local references",
          file=sys.stderr)
    if args.base:
        old = exports(subprocess.check_output(["git", "show", f"{args.base}:{BRIDGE}"],
                                              cwd=ROOT, text=True))
        changed = [k for k in old if old[k] != current.get(k)]
        for k in changed:
            print(f"{k}: {old[k]} -> {current.get(k)}", file=sys.stderr)
        return bool(changed)
    return False


if __name__ == "__main__":
    sys.exit(main())
