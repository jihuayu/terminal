#!/usr/bin/env python3
"""Check working-tree boundaries without a compiler. Never update debt in CI."""
import argparse
import hashlib
from collections import Counter
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
POLICY = json.loads(Path(__file__).with_name("architecture-policy.json").read_text())
LEDGER = "scripts/architecture-debt.tsv"
TOKEN = re.compile(r"""//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'""")
IMPORT = re.compile(r'\bimport\s+(?:\w+\s*=\s*)?((?:\w+\s*\.\s*)*\w+)')
SYMBOLS = {name: re.compile(r'\b(?:' + POLICY[name + '_symbols'] + r')\b')
           for name in ('host', 'render', 'clipboard')}
BUILD = re.compile(r'(?:deps/kova-ui|\$\{?KOVA_UI_DIR\}?|kova[-_]ui|ui)/(?:src|x|include/kova/(?:pal|ui_host))/[\w./-]+|desktop_host_pal[\w.]*\.(?:c|m)\b', re.I)
NATIVE = {'.c', '.cpp', '.cc', '.h', '.m', '.mm', '.hpp', '.swift'}


def blank(match):
    return re.sub(r'[^\n]', ' ', match.group())


def scan(path, src):
    """Yield line, rule and symbol. Keep source offsets stable across comments."""
    p = Path(path)
    build = (p.name in ('CMakeLists.txt', 'build.kova', 'mod.kova')
             or p.suffix in ('.cmake', '.sh', '.ps1', '.yml', '.yaml'))
    if build:
        data = re.sub(r'(?m)^\s*#.*$', blank, src)
        if p.suffix == '.kova':
            data = TOKEN.sub(lambda m: blank(m) if m[0].startswith('/') else m[0], data)
        for m in BUILD.finditer(data.replace('\\', '/')):
            yield data.count('\n', 0, m.start()) + 1, 'build', m[0]
    if p.suffix not in NATIVE | {'.kova'}:
        return
    # The sole reviewed, declaration-only plugin contract. Any edit requires
    # renewed ABI review. Continue scanning the contents for platform symbols.
    frozen_header = (path == 'include/terrim/plugin_v1.h' and
                     hashlib.sha256(src.encode()).hexdigest() ==
                     'bd81d93dd9476d00270c81bffc42f2a7726634a6065e934a8d63ee9555d93923')
    if p.suffix in NATIVE and not frozen_header:
        yield 1, 'native-host', 'native-source'
    data = TOKEN.sub(blank, src)
    layer = p.parts[2] if path.startswith('x/terminal/') and len(p.parts) > 2 else ''
    for m in IMPORT.finditer(data):
        dep = re.sub(r'\s+', '', m[1])
        fields = dep.split('.')
        root = '.'.join(fields[:2])
        target = fields[2] if len(fields) > 2 else ''
        if path.startswith(('x/ui/', 'x/infra/', 'x/app/')) and root == 'x.terminal':
            rule = 'ui-reverse'
        elif any(dep == name or dep.startswith(name + '.') for name in POLICY['private_packages']):
            rule = 'ui-private'
        elif layer in POLICY['isolated'] and root in ('x.ui', 'x.app'):
            rule = 'ui-core'
        elif root == 'x.terminal' and layer in ('core', 'session', 'view') and target in ('agent', 'workbench'):
            rule = 'extension'
        elif root == 'x.terminal' and ((layer == 'core' and target != 'core') or
                                      (layer in POLICY['isolated'] and target in ('workbench', 'view', 'ffi'))):
            rule = 'core-layer'
        else:
            continue
        yield data.count('\n', 0, m.start()) + 1, rule, dep
    # Literal names only count as bindings in explicit native lookup expressions.
    for m in TOKEN.finditer(src):
        if m[0].startswith('"') and re.search(r'(?:pal_sym|dlsym|GetProcAddress|link_name|extern)\s*\(?[^()\n]*$', data[max(0,m.start()-180):m.start()]):
            for kind, regex in SYMBOLS.items():
                if regex.fullmatch(m[0][1:-1]):
                    yield src.count('\n', 0, m.start()) + 1, ('native-host' if kind == 'host' else kind), m[0][1:-1]
    for kind, regex in SYMBOLS.items():
        for m in regex.finditer(data):
            yield data.count('\n', 0, m.start()) + 1, ('native-host' if kind == 'host' else kind), m[0]


def inventory(root):
    counts, lines = Counter(), {}
    for directory in ('cmd', 'x', 'scripts', '.github', 'cmake', 'packaging', 'src', 'include', 'tests', 'benchmarks', '.'):
        base = root / directory
        for p in (base.glob('*') if directory == '.' else base.rglob('*')):
            if not p.is_file() or p.suffix not in NATIVE | {'.kova','.sh','.ps1','.yml','.yaml','.cmake','.txt'}:
                continue
            path = p.relative_to(root).as_posix()
            for line, rule, symbol in scan(path, p.read_text(encoding='utf-8')):
                key = path, rule, symbol
                counts[key] += 1
                lines.setdefault(key, []).append(line)
    return counts, lines


def format_debt(counts):
    return ''.join(f'{p}\t{rule}\t{symbol}\t{n}\n'
                   for (p, rule, symbol), n in sorted(counts.items()) if n)


def parse_debt(data):
    result = Counter()
    for row in data.splitlines():
        path, rule, symbol, n = row.split('\t')
        key = path, rule, symbol
        if rule not in POLICY['rules'] or key in result or int(n) < 1:
            raise ValueError(f'Invalid debt row: {row}')
        result[key] = int(n)
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--base', help='Git base commit for monotonic debt comparison')
    parser.add_argument('--inventory', action='store_true', help='print observed edges for review')
    args = parser.parse_args()
    counts, lines = inventory(ROOT)
    if args.inventory:
        print(format_debt(counts), end='')
        return 0
    allowed = parse_debt((ROOT / LEDGER).read_text())
    if args.base:
        data = subprocess.check_output(['git','show',args.base + ':' + LEDGER], cwd=ROOT, text=True)
        previous = parse_debt(data)
        if allowed - previous:
            print('Debt cannot grow relative to base:', format_debt(allowed - previous), file=sys.stderr)
            return 1
    for key in sorted((counts - allowed) + (allowed - counts)):
        path, rule, symbol = key
        issue, advice = POLICY['rules'][rule]
        line = lines[key][-1] if key in lines else 1
        print(f'{path}:{line}: {rule} {symbol} ({counts[key]} vs {allowed[key]}) {issue} {advice}', file=sys.stderr)
    print(f'Architecture: {len(counts)} distinct legacy edges, {sum(counts.values())} occurrences')
    return int(counts != allowed)


if __name__ == '__main__':
    sys.exit(main())
