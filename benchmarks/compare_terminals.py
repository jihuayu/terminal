#!/usr/bin/env python3
"""Reproducible same-machine terminal benchmark & competitor comparison script (KOV-1469 / TERMINA-21).

Runs Kova Terminal's native `kova_terminal_warp_bench --json` suite plus fixed workload
verification on the local machine, and probes locally installed competitor terminals
(Ghostty, Alacritty, Kitty, WezTerm, Warp).

Policy:
  - Only real same-machine measurements are recorded.
  - Any competitor terminal not installed locally is explicitly emitted with
    `"status": "skipped"` (never fabricating or copying external marketing numbers).
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import os
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Any


SCHEMA_VERSION = "kova.terminal.compare.v1"


def repo_root() -> Path:
    return Path(__file__).resolve().parent.parent


def detect_cpu_model() -> str:
    sys_name = platform.system()
    try:
        if sys_name == "Windows":
            out = subprocess.check_output(
                ["powershell", "-NoProfile", "-Command", "(Get-CimInstance Win32_Processor | Select-Object -First 1 -ExpandProperty Name)"],
                stderr=subprocess.DEVNULL,
                text=True,
                timeout=5,
            ).strip()
            if out:
                return out
        elif sys_name == "Darwin":
            out = subprocess.check_output(
                ["sysctl", "-n", "machdep.cpu.brand_string"],
                stderr=subprocess.DEVNULL,
                text=True,
                timeout=5,
            ).strip()
            if out:
                return out
        elif sys_name == "Linux":
            cpuinfo = Path("/proc/cpuinfo")
            if cpuinfo.exists():
                for line in cpuinfo.read_text(encoding="utf-8", errors="ignore").splitlines():
                    if line.lower().startswith("model name"):
                        parts = line.split(":", 1)
                        if len(parts) == 2 and parts[1].strip():
                            return parts[1].strip()
    except Exception:
        pass
    return platform.processor() or "unknown"


def find_kova_bench(explicit: str | None) -> Path:
    exe_suffix = ".exe" if os.name == "nt" else ""
    if explicit:
        p = Path(explicit).expanduser().resolve()
        if not p.is_file():
            raise FileNotFoundError(f"kova_terminal_warp_bench not found at: {p}")
        return p

    root = repo_root()
    candidates = [
        root / "build" / f"kova_terminal_warp_bench{exe_suffix}",
        root / "build" / "Release" / f"kova_terminal_warp_bench{exe_suffix}",
        root / "build-release" / f"kova_terminal_warp_bench{exe_suffix}",
    ]
    for cand in candidates:
        if cand.is_file():
            return cand
    raise FileNotFoundError(
        "Could not locate kova_terminal_warp_bench binary. Build first or pass --kova-bench <path>."
    )


def find_kova_cli(bench_path: Path) -> Path | None:
    exe_suffix = ".exe" if os.name == "nt" else ""
    cand = bench_path.parent / f"kova-terminal{exe_suffix}"
    if cand.is_file():
        return cand
    cand2 = repo_root() / "build" / f"kova-terminal{exe_suffix}"
    return cand2 if cand2.is_file() else None


def percentile(sorted_vals: list[float], pct: float) -> float:
    if not sorted_vals:
        return 0.0
    idx = min(int(((pct / 100.0) * (len(sorted_vals) - 1)) + 0.999999), len(sorted_vals) - 1)
    return sorted_vals[idx]


def measure_cli_probe(binary: str, args: list[str], iterations: int = 5) -> dict[str, Any]:
    """Measure real same-machine cold process invocation latency & version string."""
    version_text = ""
    samples_ms: list[float] = []
    for i in range(iterations):
        t0 = time.perf_counter()
        proc = subprocess.run(
            [binary, *args],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=10,
            check=False,
        )
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        if i == 0:
            raw = (proc.stdout or proc.stderr or "").strip()
            version_text = raw.splitlines()[0] if raw else ""
        if proc.returncode == 0:
            samples_ms.append(elapsed_ms)

    if not samples_ms:
        return {
            "version": version_text or "unknown",
            "cli_probe_ok": False,
        }
    samples_ms.sort()
    return {
        "version": version_text or "unknown",
        "cli_probe_ok": True,
        "cli_probe_samples": len(samples_ms),
        "cli_probe_p50_ms": round(percentile(samples_ms, 50.0), 3),
        "cli_probe_p95_ms": round(percentile(samples_ms, 95.0), 3),
        "cli_probe_mean_ms": round(statistics.mean(samples_ms), 3),
    }


def generate_fixed_workload(path: Path, lines: int = 50000) -> dict[str, Any]:
    """Create a deterministic mixed ASCII + TrueColor + CJK VT workload file."""
    ascii_line = (
        "2026-12-11T12:00:00Z [INFO] kova::terminal::compare worker=01 "
        "payload=0123456789abcdef_0123456789abcdef\r\n"
    )
    tc_cjk_line = (
        "\x1b[38;2;88;166;255m[\xe4\xb8\xad\xe6\x96\x87\xe6\x97\xa5\xe5\xbf\x97]\x1b[0m "
        "\x1b[48;2;22;27;34m\x1b[38;2;63;185;80m \xe2\x9c\x93 OK \x1b[0m "
        "\x1b[38;5;214m\xe6\x80\xa7\xe8\x83\xbd\xe6\x8c\x87\xe6\xa0\x87\x1b[0m "
        "\xe2\x86\x92 latency=310\xc2\xb5s\r\n"
    )
    buf: list[str] = []
    for i in range(lines):
        buf.append(tc_cjk_line if (i % 4 == 0) else ascii_line)
    payload = "".join(buf).encode("utf-8")
    path.write_bytes(payload)
    return {
        "lines": lines,
        "bytes": len(payload),
        "mib": round(len(payload) / (1024.0 * 1024.0), 3),
    }


def competitor_candidates() -> list[dict[str, Any]]:
    sys_name = platform.system()
    local_app = os.environ.get("LOCALAPPDATA", "")
    prog_files = os.environ.get("ProgramFiles", r"C:\Program Files")
    home = str(Path.home())

    if sys_name == "Windows":
        return [
            {
                "id": "ghostty",
                "name": "Ghostty",
                "which": ["ghostty", "ghostty.exe"],
                "paths": [os.path.join(prog_files, "Ghostty", "ghostty.exe")],
                "version_args": ["--version"],
            },
            {
                "id": "alacritty",
                "name": "Alacritty",
                "which": ["alacritty", "alacritty.exe"],
                "paths": [
                    os.path.join(prog_files, "Alacritty", "alacritty.exe"),
                    os.path.join(local_app, "Programs", "Alacritty", "alacritty.exe"),
                ],
                "version_args": ["--version"],
            },
            {
                "id": "kitty",
                "name": "Kitty",
                "which": ["kitty", "kitty.exe"],
                "paths": [os.path.join(prog_files, "kitty", "kitty.exe")],
                "version_args": ["--version"],
            },
            {
                "id": "wezterm",
                "name": "WezTerm",
                "which": ["wezterm", "wezterm.exe"],
                "paths": [
                    os.path.join(prog_files, "WezTerm", "wezterm.exe"),
                    os.path.join(local_app, "Programs", "WezTerm", "wezterm.exe"),
                ],
                "version_args": ["--version"],
            },
            {
                "id": "warp",
                "name": "Warp",
                "which": ["warp", "warp.exe", "warp-terminal"],
                "paths": [
                    os.path.join(local_app, "Programs", "Warp", "Warp.exe"),
                    os.path.join(prog_files, "Warp", "Warp.exe"),
                ],
                "version_args": ["--version"],
            },
        ]
    if sys_name == "Darwin":
        return [
            {
                "id": "ghostty",
                "name": "Ghostty",
                "which": ["ghostty"],
                "paths": ["/Applications/Ghostty.app/Contents/MacOS/ghostty"],
                "version_args": ["--version"],
            },
            {
                "id": "alacritty",
                "name": "Alacritty",
                "which": ["alacritty"],
                "paths": ["/Applications/Alacritty.app/Contents/MacOS/alacritty"],
                "version_args": ["--version"],
            },
            {
                "id": "kitty",
                "name": "Kitty",
                "which": ["kitty"],
                "paths": ["/Applications/kitty.app/Contents/MacOS/kitty"],
                "version_args": ["--version"],
            },
            {
                "id": "wezterm",
                "name": "WezTerm",
                "which": ["wezterm"],
                "paths": ["/Applications/WezTerm.app/Contents/MacOS/wezterm"],
                "version_args": ["--version"],
            },
            {
                "id": "warp",
                "name": "Warp",
                "which": ["warp-terminal", "warp"],
                "paths": ["/Applications/Warp.app/Contents/MacOS/stable"],
                "version_args": ["--version"],
            },
        ]
    return [
        {
            "id": "ghostty",
            "name": "Ghostty",
            "which": ["ghostty"],
            "paths": [os.path.join(home, ".local", "bin", "ghostty")],
            "version_args": ["--version"],
        },
        {
            "id": "alacritty",
            "name": "Alacritty",
            "which": ["alacritty"],
            "paths": [os.path.join(home, ".cargo", "bin", "alacritty")],
            "version_args": ["--version"],
        },
        {
            "id": "kitty",
            "name": "Kitty",
            "which": ["kitty"],
            "paths": [os.path.join(home, ".local", "kitty.app", "bin", "kitty")],
            "version_args": ["--version"],
        },
        {
            "id": "wezterm",
            "name": "WezTerm",
            "which": ["wezterm"],
            "paths": ["/usr/bin/wezterm"],
            "version_args": ["--version"],
        },
        {
            "id": "warp",
            "name": "Warp",
            "which": ["warp-terminal", "warp"],
            "paths": ["/usr/bin/warp-terminal"],
            "version_args": ["--version"],
        },
    ]


def locate_binary(spec: dict[str, Any]) -> str | None:
    for name in spec["which"]:
        found = shutil.which(name)
        if found:
            return str(Path(found).resolve())
    for raw_path in spec["paths"]:
        if raw_path and Path(raw_path).is_file():
            return str(Path(raw_path).resolve())
    return None


def probe_competitor(spec: dict[str, Any], workload_path: Path, run_gui: bool) -> dict[str, Any]:
    binary = locate_binary(spec)
    if not binary:
        return {
            "id": spec["id"],
            "name": spec["name"],
            "status": "skipped",
            "reason": "not installed on host machine",
            "binary": None,
        }

    entry: dict[str, Any] = {
        "id": spec["id"],
        "name": spec["name"],
        "status": "measured",
        "binary": binary,
    }
    try:
        probe = measure_cli_probe(binary, spec["version_args"])
        entry["probe"] = probe
    except Exception as exc:
        entry["status"] = "error"
        entry["error"] = str(exc)
        return entry

    if not run_gui:
        entry["vt_stream_benchmark"] = {
            "status": "skipped",
            "reason": "GUI window workload launch disabled by default (pass --run-gui-competitors on an interactive desktop)",
        }
        return entry

    # Optional interactive desktop feed measurement: spawns competitor running a
    # non-interactive shell command that cats the fixed workload and exits.
    if os.name == "nt":
        cat_cmd = [
            "powershell",
            "-NoProfile",
            "-Command",
            f"[Console]::OpenStandardOutput().Write(([IO.File]::ReadAllBytes('{workload_path}')), 0, (Get-Item '{workload_path}').Length)",
        ]
    else:
        cat_cmd = ["cat", str(workload_path)]

    launch_args: list[str] | None = None
    if spec["id"] == "alacritty":
        launch_args = ["-e", *cat_cmd]
    elif spec["id"] == "kitty":
        launch_args = ["--single-instance=no", *cat_cmd]
    elif spec["id"] == "wezterm":
        launch_args = ["start", "--always-new-process", "--", *cat_cmd]
    elif spec["id"] == "ghostty":
        launch_args = ["-e", *cat_cmd]

    if launch_args is None:
        entry["vt_stream_benchmark"] = {
            "status": "skipped",
            "reason": f"{spec['name']} does not expose a non-interactive -e command-exit CLI mode",
        }
        return entry

    try:
        t0 = time.perf_counter()
        proc = subprocess.run(
            [binary, *launch_args],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            text=True,
            timeout=30,
            check=False,
        )
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        workload_bytes = workload_path.stat().st_size
        entry["vt_stream_benchmark"] = {
            "status": "measured" if proc.returncode == 0 else "error",
            "exit_code": proc.returncode,
            "wall_ms": round(elapsed_ms, 3),
            "effective_mb_s": round((workload_bytes / (1024.0 * 1024.0)) / max(elapsed_ms / 1000.0, 1e-6), 2),
        }
    except Exception as exc:
        entry["vt_stream_benchmark"] = {
            "status": "error",
            "error": str(exc),
        }
    return entry


def run_kova_bench(
    bench_path: Path,
    suite: str,
    filters: list[str],
    enforce_gates: bool,
) -> tuple[dict[str, Any], int]:
    cmd = [str(bench_path), f"--suite={suite}", "--json"]
    if not enforce_gates:
        cmd.append("--report-only")
    for f in filters:
        cmd.append(f"--filter={f}")

    proc = subprocess.run(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=180,
        check=False,
    )
    if not proc.stdout.strip():
        raise RuntimeError(
            f"kova_terminal_warp_bench produced empty stdout (rc={proc.returncode}, stderr={proc.stderr.strip()})"
        )
    data = json.loads(proc.stdout)
    return data, proc.returncode


def parse_args(argv: list[str]) -> argparse.Namespace:
    ap = argparse.ArgumentParser(
        description="Reproducible same-machine Kova Terminal vs local competitor comparison harness."
    )
    ap.add_argument("--kova-bench", default=None, help="Path to kova_terminal_warp_bench executable")
    ap.add_argument(
        "--suite",
        choices=("default", "all", "core", "render_pal"),
        default="default",
        help="Benchmark suite passed to kova_terminal_warp_bench (default: default)",
    )
    ap.add_argument(
        "--filter",
        action="append",
        default=[],
        help="Optional benchmark case substring filter(s) forwarded to kova_terminal_warp_bench",
    )
    ap.add_argument(
        "--enforce-gates",
        action="store_true",
        help="Exit non-zero if any selected Kova Terminal benchmark gate fails",
    )
    ap.add_argument(
        "--run-gui-competitors",
        action="store_true",
        help="Also launch installed competitor GUIs with fixed workload feed (interactive desktop only)",
    )
    ap.add_argument("--out", default=None, help="Optional file path to write JSON report")
    return ap.parse_args(argv)


def main(argv: list[str]) -> int:
    args = parse_args(argv)
    bench_path = find_kova_bench(args.kova_bench)
    cli_path = find_kova_cli(bench_path)

    with tempfile.TemporaryDirectory(prefix="kova_term_cmp_") as tmpdir:
        workload_path = Path(tmpdir) / "fixed_workload.vt"
        workload_meta = generate_fixed_workload(workload_path, lines=50000)

        kova_report, bench_rc = run_kova_bench(
            bench_path,
            suite=args.suite,
            filters=args.filter,
            enforce_gates=args.enforce_gates,
        )
        kova_cli_probe = (
            measure_cli_probe(str(cli_path), ["--version"])
            if cli_path is not None
            else {"cli_probe_ok": False, "reason": "kova-terminal binary not found beside bench"}
        )

        competitors = [
            probe_competitor(spec, workload_path, run_gui=args.run_gui_competitors)
            for spec in competitor_candidates()
        ]

    measured_competitors = sum(1 for c in competitors if c["status"] == "measured")
    skipped_competitors = sum(1 for c in competitors if c["status"] == "skipped")

    report = {
        "schema": SCHEMA_VERSION,
        "timestamp_utc": dt.datetime.now(dt.timezone.utc).isoformat().replace("+00:00", "Z"),
        "policy": "same_machine_measurements_only_no_fabricated_numbers",
        "host": {
            "os": platform.system(),
            "os_release": platform.release(),
            "arch": platform.machine(),
            "cpu_model": detect_cpu_model(),
            "cpu_logical_cores": os.cpu_count() or 0,
            "python_version": platform.python_version(),
        },
        "fixed_workload": workload_meta,
        "kova_terminal": {
            "status": "measured",
            "bench_binary": str(bench_path),
            "cli_binary": str(cli_path) if cli_path else None,
            "cli_probe": kova_cli_probe,
            "warp_bench": kova_report,
        },
        "competitors": competitors,
        "summary": {
            "kova_cases_total": kova_report.get("summary", {}).get("total", 0),
            "kova_cases_passed": kova_report.get("summary", {}).get("passed", 0),
            "kova_cases_failed": kova_report.get("summary", {}).get("failed", 0),
            "kova_all_gates_passed": kova_report.get("summary", {}).get("all_gates_passed", False),
            "competitors_measured": measured_competitors,
            "competitors_skipped": skipped_competitors,
        },
    }

    text = json.dumps(report, indent=2) + "\n"
    if args.out:
        out_path = Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(text, encoding="utf-8", newline="\n")
    sys.stdout.write(text)

    if args.enforce_gates and bench_rc != 0:
        return bench_rc
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
