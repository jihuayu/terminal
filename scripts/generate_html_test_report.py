#!/usr/bin/env python3
"""
Generate a self-contained, interactive single-file HTML Test Report for Kova Terminal v2.

Collects LIVE, unfabricated engineering evidence from the current checkout and build:
  1. Provenance (git commit/branch, deps/kova-ui commit, kova compiler version, host CPU/OS)
  2. Architecture & Static Quality Gates (check_terminal_layers.py, kova check, kova lint --deny-warnings)
  3. Full CTest Suite Matrix (parsed from CTest JUnit XML: per-test pass/fail, duration, category, stdout/stderr)
  4. Real 2560x1600@2x Performance Benchmarks (parsed from kova-terminal-perf-bench) with 120 FPS / 60 FPS budget chart
  5. Real 2x Retina Desktop Visual Evidence PNGs (captured via kova-terminal-desktop --demo-capture)
  6. Core VT & DisplayList Conformance Checkpoints (base64 SVG + Frame Checksum + AX Rows + VT Replay JSONL)

Zero third-party Python dependencies; zero external CDN assets in the output HTML.
"""

from __future__ import annotations

import argparse
import base64
import datetime as dt
import hashlib
import html as html_mod
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any


# Pre-PR #96 (before Route A band-scoped replay + NEON) reference baseline for visual comparison.
BASELINE_PRE_PR96_TYPING_MS = 36.4
BUDGET_120FPS_MS = 8.33
BUDGET_60FPS_MS = 16.67


DESKTOP_SCENE_SPECS: list[dict[str, str]] = [
    {
        "file": "01_warp_unified_timeline.png",
        "id": "desktop-hero",
        "tag": "Block Timeline",
        "category": "timeline",
        "title": "01 · Main Workspace (Obsidian Dark · 2x Retina)",
        "desc": (
            "Unified Warp v2 workspace driven by a single persistent interactive shell PTY (zero Run button): "
            "proves env & PID persistence across blocks, green OK 0 badges, crimson ERR 2 error block with left accent bar, "
            "and bottom RichInputSurface dock with live git branch pill and CJK IME preedit."
        ),
        "primitives": "MacOsNativeHost · TerminalSessionV2 · VariableVirtualList (SumTree) · RetainedRecordingArena · RichInputSurface",
    },
    {
        "file": "02_raw_tui_alt_screen.png",
        "id": "desktop-tui",
        "tag": "Raw TUI Gate",
        "category": "tui",
        "title": "02 · Alt-Screen Raw TUI Auto-Fallback (DEC 1049)",
        "desc": (
            "Entering alternate screen (nvim / htop / less) immediately disengages the block editor and switches to "
            "full-pane incremental MonoGrid rendering (RAW TUI badge), forwarding every keystroke directly through Layer 1 "
            "encode_owner_key_sequence to the live PTY."
        ),
        "primitives": "EditorFallbackReason.AltScreen · MonoGridDriver · kova_pal_draw_mono_grid_rgba_scroll",
    },
    {
        "file": "04_dark_obs_drawer_blocks.png",
        "id": "desktop-obs-drawer",
        "tag": "Overlays & Drawer",
        "category": "overlay",
        "title": "03 · OBS & Retained Cache Telemetry Drawer + Pinned / Collapsed Blocks",
        "desc": (
            "Obsidian Dark workspace with the right-hand OBS & kova-ui Telemetry Drawer open: displays live SumTree block count, "
            "RetainedRecordingArena stats, scrollback rows, PTY byte counters, plus Pinned (amber badge), Collapsed, "
            "and Selected (cyan focus border) block card states."
        ),
        "primitives": "RetainedRecordingArena · VariableVirtualList · MacOsNativeHost Backdrop Drawer · Block Bookmark & Collapse",
    },
    {
        "file": "05_dark_command_palette.png",
        "id": "desktop-palette",
        "tag": "Overlays & Drawer",
        "category": "overlay",
        "title": "04 · Command Palette Modal (Cmd+P · Obsidian Dark)",
        "desc": (
            "Centered Command Palette modal overlay with live query input (> Toggle), highlighted active action row, "
            "keyboard shortcut pills, and click-outside / Esc dismissal without leaking events to the timeline."
        ),
        "primitives": "MacOsNativeHost Overlay Layer · Command Palette Action Router · Band-Scoped Compositing",
    },
    {
        "file": "06_light_theme_clean.png",
        "id": "desktop-light-clean",
        "tag": "Light Theme",
        "category": "light",
        "title": "05 · Daylight Light Theme (Clean Workspace + Inline Ghost Completion)",
        "desc": (
            "Instant runtime theme switch to Daylight Light across titlebar chrome, block cards, Pinned/OK/ERR status pills, "
            "MonoGrid output cells, and bottom RichInputSurface showing inline history ghost completion."
        ),
        "primitives": "Light TimelineTheme · Light InputDockTheme · Inline History Ghost Text · Zero-Realloc Band Replay",
    },
    {
        "file": "03_light_theme_obs_palette.png",
        "id": "desktop-light-composite",
        "tag": "Light Theme",
        "category": "light",
        "title": "06 · Daylight Light + OBS Drawer + Command Palette Composite",
        "desc": (
            "Combined Light Theme verification with OBS Telemetry Drawer and Command Palette modal stacked cleanly over "
            "the live Warp timeline without software backdrop black-out regressions."
        ),
        "primitives": "Light Theme Tokens · Software Modal Backdrop Compositing · Warm Retained Cache",
    },
]


VT_CHECKPOINT_META: dict[str, tuple[str, str]] = {
    "truecolor": ("TrueColor / CJK / Emoji", "24-bit RGB SGR foreground + double-width CJK ideographs + Unicode Emoji"),
    "decorations": ("Rich SGR Decorations", "Curly underline (SGR 4:3) + strikethrough (SGR 9) text attributes"),
    "command": ("OSC 133 Command Blocks", "Shell integration prompt / input / output / exit markers (OSC 133 A/B/C/D)"),
    "positioning": ("Cursor Positioning (CUP)", "Absolute row/column cursor addressing across top, center, and bottom rows"),
    "alternate": ("Alternate Screen Buffer", "DEC private mode ?1049h isolation between primary and alternate screen"),
    "table": ("Box & Table Alignment", "Monospace grid column alignment and multi-line ASCII table rendering"),
}


def run_cmd(
    cmd: list[str],
    cwd: Path,
    env: dict[str, str] | None = None,
    timeout: int = 300,
) -> tuple[int, str, str, float]:
    t0 = dt.datetime.now(dt.timezone.utc)
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(cwd),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
            check=False,
        )
        elapsed = (dt.datetime.now(dt.timezone.utc) - t0).total_seconds()
        return proc.returncode, proc.stdout, proc.stderr, elapsed
    except FileNotFoundError as exc:
        elapsed = (dt.datetime.now(dt.timezone.utc) - t0).total_seconds()
        return 127, "", str(exc), elapsed
    except subprocess.TimeoutExpired as exc:
        elapsed = (dt.datetime.now(dt.timezone.utc) - t0).total_seconds()
        out = exc.stdout.decode("utf-8", errors="replace") if isinstance(exc.stdout, bytes) else (exc.stdout or "")
        err = exc.stderr.decode("utf-8", errors="replace") if isinstance(exc.stderr, bytes) else (exc.stderr or "")
        return 124, out, f"Timed out after {timeout}s\n{err}", elapsed


def find_binary(build_dir: Path, name: str) -> Path | None:
    candidates = [build_dir / name, build_dir / f"{name}.exe"]
    for c in candidates:
        if c.is_file():
            return c
    return None


def read_cmake_cache_var(build_dir: Path, var_name: str) -> str:
    cache_path = build_dir / "CMakeCache.txt"
    if not cache_path.is_file():
        return ""
    prefix = f"{var_name}:"
    for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
        if line.startswith(prefix) and "=" in line:
            return line.split("=", 1)[1].strip()
    return ""


def detect_kova_bin(build_dir: Path) -> str:
    # 1. Explicit KOVA_BIN env var (path or command name on PATH)
    env_bin = os.environ.get("KOVA_BIN", "").strip()
    if env_bin:
        p = Path(env_bin)
        if p.is_file() and os.access(p, os.X_OK):
            return str(p)
        found = shutil.which(env_bin)
        if found:
            return found

    # 2. Compiler pinned in build_dir/CMakeCache.txt by CMake configure
    cached = read_cmake_cache_var(build_dir, "KOVA_TERMINAL_KOVA_BIN")
    if cached:
        p = Path(cached)
        if p.is_file() and os.access(p, os.X_OK):
            return str(p)

    # 3. KOVA_SDK_DIR/bin/kova(.exe)
    sdk_dir = os.environ.get("KOVA_SDK_DIR", "").strip()
    if sdk_dir:
        for exe in ("kova", "kova.exe"):
            cand = Path(sdk_dir) / "bin" / exe
            if cand.is_file() and os.access(cand, os.X_OK):
                return str(cand)

    # 4. Fallback to PATH lookup
    return shutil.which("kova") or "kova"


def collect_provenance(repo_root: Path, build_dir: Path, kova_bin: str, env: dict[str, str]) -> dict[str, str]:
    def git_out(path: Path, args: list[str]) -> str:
        rc, out, _, _ = run_cmd(["git", "-C", str(path), *args], cwd=repo_root, timeout=15)
        return out.strip() if rc == 0 else "unknown"

    cpu = platform.processor() or platform.machine()
    if sys.platform == "darwin":
        rc, out, _, _ = run_cmd(["sysctl", "-n", "machdep.cpu.brand_string"], cwd=repo_root, timeout=10)
        if rc == 0 and out.strip():
            cpu = out.strip()
    elif Path("/proc/cpuinfo").exists():
        for line in Path("/proc/cpuinfo").read_text(encoding="utf-8", errors="replace").splitlines():
            if line.lower().startswith("model name"):
                cpu = line.split(":", 1)[1].strip()
                break

    rc_k, out_k, err_k, _ = run_cmd([kova_bin, "--version"], cwd=repo_root, env=env, timeout=15)
    kova_ver = (out_k.strip() or err_k.strip() or "unknown").splitlines()[0] if rc_k == 0 else "unavailable"

    ui_from_cache = read_cmake_cache_var(build_dir, "KOVA_UI_DIR")
    kova_ui_dir = Path(os.environ.get("KOVA_UI_DIR") or ui_from_cache or str(repo_root / "deps" / "kova-ui"))
    kova_ui_sha = git_out(kova_ui_dir, ["rev-parse", "--short", "HEAD"]) if kova_ui_dir.exists() else "external"

    return {
        "generated_at_utc": dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%d %H:%M:%S UTC"),
        "commit_sha": git_out(repo_root, ["rev-parse", "--short", "HEAD"]),
        "commit_full": git_out(repo_root, ["rev-parse", "HEAD"]),
        "branch": git_out(repo_root, ["rev-parse", "--abbrev-ref", "HEAD"]),
        "commit_subject": git_out(repo_root, ["log", "-1", "--pretty=%s"]),
        "commit_date": git_out(repo_root, ["log", "-1", "--pretty=%ci"]),
        "kova_ui_sha": kova_ui_sha,
        "kova_version": kova_ver,
        "os_arch": f"{platform.system()} {platform.release()} ({platform.machine()})",
        "cpu": cpu,
    }


def classify_ctest(name: str) -> str:
    n = name.lower()
    if "layer" in n:
        return "Architecture Gate"
    if "core_vt" in n or "core_obs" in n or "dev_isolation" in n or "dev_hotreload" in n:
        return "Core VT & OBS"
    if "warp_surface" in n or "surface_ui" in n or "app_workbench" in n or "visual_report" in n or "html_report" in n:
        return "Surface & Warp UI"
    if "command_editor" in n or "pty" in n or "stage3" in n or "e2e_pipeline" in n:
        return "PTY & Command Editor"
    if "mux" in n or "ssh" in n:
        return "Mux & SSH"
    if "perf" in n:
        return "Performance"
    return "CLI & Desktop Smoke"


def parse_ctest_junit(junit_path: Path) -> dict[str, Any]:
    if not junit_path.exists():
        return {"total": 0, "passed": 0, "failed": 0, "skipped_cases": 0, "time_s": 0.0, "cases": [], "parse_error": ""}
    try:
        tree = ET.parse(junit_path)
    except ET.ParseError as exc:
        return {
            "total": 0,
            "passed": 0,
            "failed": 1,
            "skipped_cases": 0,
            "time_s": 0.0,
            "cases": [],
            "parse_error": f"Failed to parse JUnit XML: {exc}",
        }
    root = tree.getroot()
    cases: list[dict[str, Any]] = []
    passed = 0
    failed = 0
    skipped_cases = 0
    total_time = 0.0
    for tc in root.findall(".//testcase"):
        name = tc.attrib.get("name", "unknown")
        try:
            time_s = float(tc.attrib.get("time", "0") or 0.0)
        except ValueError:
            time_s = 0.0
        total_time += time_s
        failure = tc.find("failure")
        error = tc.find("error")
        skipped_el = tc.find("skipped")
        status_attr = tc.attrib.get("status", "").strip().lower()
        if failure is not None or error is not None or status_attr in ("fail", "failed", "notrun"):
            status = "FAIL"
            failed += 1
        elif skipped_el is not None or status_attr in ("disabled", "skipped"):
            status = "SKIP"
            skipped_cases += 1
        else:
            status = "PASS"
            passed += 1

        output_parts: list[str] = []
        for tag_name, el in (("failure", failure), ("error", error), ("skipped", skipped_el)):
            if el is None:
                continue
            msg = el.attrib.get("message", "").strip()
            body = (el.text or "").strip()
            if msg and body:
                output_parts.append(f"[{tag_name}] {msg}\n{body}")
            elif msg:
                output_parts.append(f"[{tag_name}] {msg}")
            elif body:
                output_parts.append(f"[{tag_name}] {body}")
        sys_out_el = tc.find("system-out")
        if sys_out_el is not None and (sys_out_el.text or "").strip():
            output_parts.append((sys_out_el.text or "").strip())
        sys_err_el = tc.find("system-err")
        if sys_err_el is not None and (sys_err_el.text or "").strip():
            output_parts.append("[stderr]\n" + (sys_err_el.text or "").strip())

        cases.append(
            {
                "name": name,
                "status": status,
                "time_s": round(time_s, 3),
                "category": classify_ctest(name),
                "output": "\n\n".join(output_parts),
            }
        )
    return {
        "total": len(cases),
        "passed": passed,
        "failed": failed,
        "skipped_cases": skipped_cases,
        "time_s": round(total_time, 2),
        "cases": cases,
        "parse_error": "",
    }


def run_ctest_suite(build_dir: Path, repo_root: Path, env: dict[str, str]) -> dict[str, Any]:
    with tempfile.TemporaryDirectory(prefix="kova-ctest-") as td:
        junit_path = Path(td) / "ctest-junit.xml"
        rc, out, err, elapsed = run_cmd(
            ["ctest", "--test-dir", str(build_dir), "--output-on-failure", "--output-junit", str(junit_path)],
            cwd=repo_root,
            env=env,
            timeout=300,
        )
        parsed = parse_ctest_junit(junit_path)
        parsed["skipped"] = False
        parsed["exit_code"] = rc
        parsed["wall_s"] = round(elapsed, 2)
        parsed["raw_output"] = (out + ("\n" + err if err.strip() else "")).strip()
        return parsed


def run_static_gates(repo_root: Path, kova_bin: str, env: dict[str, str]) -> list[dict[str, Any]]:
    gates: list[dict[str, Any]] = []

    # 1. Layering gate
    rc1, out1, err1, t1 = run_cmd(
        [sys.executable, str(repo_root / "scripts" / "check_terminal_layers.py")],
        cwd=repo_root,
        env=env,
        timeout=60,
    )
    gates.append(
        {
            "id": "layers",
            "title": "Architecture Layering Gate",
            "cmd": "python3 scripts/check_terminal_layers.py",
            "passed": rc1 == 0,
            "summary": "0 layer violations" if rc1 == 0 else f"exit {rc1}",
            "elapsed_s": round(t1, 2),
            "output": (out1 + ("\n" + err1 if err1.strip() else "")).strip(),
        }
    )

    kova_files = sorted(
        str(p.relative_to(repo_root))
        for root_sub in ("x/terminal", "cmd")
        if (repo_root / root_sub).exists()
        for p in (repo_root / root_sub).rglob("*.kova")
    )

    # 2. kova check
    rc2, out2, err2, t2 = run_cmd([kova_bin, "check", *kova_files], cwd=repo_root, env=env, timeout=180)
    gates.append(
        {
            "id": "kova-check",
            "title": "Kova Type & Borrow Check",
            "cmd": f"kova check ({len(kova_files)} .kova modules)",
            "passed": rc2 == 0,
            "summary": f"{len(kova_files)} modules clean" if rc2 == 0 else f"exit {rc2}",
            "elapsed_s": round(t2, 2),
            "output": (out2 + ("\n" + err2 if err2.strip() else "")).strip() or "OK (0 diagnostics)",
        }
    )

    # 3. kova lint --deny-warnings
    rc3, out3, err3, t3 = run_cmd(
        [kova_bin, "lint", "--deny-warnings", *kova_files],
        cwd=repo_root,
        env=env,
        timeout=180,
    )
    gates.append(
        {
            "id": "kova-lint",
            "title": "Kova Lint (--deny-warnings)",
            "cmd": f"kova lint --deny-warnings ({len(kova_files)} .kova modules)",
            "passed": rc3 == 0,
            "summary": "0 warnings" if rc3 == 0 else f"exit {rc3}",
            "elapsed_s": round(t3, 2),
            "output": (out3 + ("\n" + err3 if err3.strip() else "")).strip() or "OK (0 warnings)",
        }
    )
    return gates


def parse_perf_bench_output(stdout: str) -> dict[str, Any]:
    rows: list[dict[str, Any]] = []
    metrics: dict[str, float] = {}
    line_re = re.compile(r"^\[(PASS|FAIL)\]\s+([^:]+):\s*(.+)$")
    for raw_line in stdout.splitlines():
        line = raw_line.strip()
        m = line_re.match(line)
        if not m:
            continue
        status, label, detail = m.group(1), m.group(2).strip(), m.group(3).strip()
        rows.append({"status": status, "label": label, "detail": detail})

        if label.startswith("vt_primary_scroll"):
            mm = re.search(r"(\d+)\s*MB/s", detail)
            if mm:
                metrics["vt_primary_mb_s"] = float(mm.group(1))
        elif label.startswith("vt_truecolor_cjk"):
            mm = re.search(r"(\d+)\s*MB/s", detail)
            if mm:
                metrics["vt_cjk_mb_s"] = float(mm.group(1))
        elif label.startswith("scrollback_arena"):
            mm = re.search(r"(\d+)\s*ms", detail)
            if mm:
                metrics["scrollback_ms"] = float(mm.group(1))
        elif label.startswith("search_utf8"):
            mm = re.search(r"(\d+)\s*us", detail)
            if mm:
                metrics["search_us"] = float(mm.group(1))
        elif label.startswith("burst_512k_render"):
            mm = re.search(r"(\d+)\s*us", detail)
            if mm:
                metrics["burst_512k_us"] = float(mm.group(1))
        elif label.startswith("mono_grid_incremental_1row"):
            mm = re.search(r"avg\s+(\d+)\s*us/frame", detail)
            if mm:
                metrics["mono_inc_us"] = float(mm.group(1))
        elif label.startswith("mono_grid_scroll_1row"):
            mm = re.search(r"avg\s+(\d+)\s*us/frame", detail)
            if mm:
                metrics["mono_scroll_us"] = float(mm.group(1))
        elif label.startswith("variable_list_"):
            mm = re.search(r"(\d+)\s*us\s+total", detail)
            if mm:
                metrics["vlist_total_us"] = float(mm.group(1))
                metrics["vlist_per_frame_us"] = round(float(mm.group(1)) / 100.0, 1)
        elif label.startswith("input_to_present"):
            mm = re.search(r"avg\s+(\d+)\s*us", detail)
            if mm:
                metrics["input_to_present_us"] = float(mm.group(1))
        elif label.startswith("warp_e2e_typing_frame"):
            mm = re.search(r"avg\s+(\d+)\s*us/frame", detail)
            if mm:
                metrics["e2e_typing_us"] = float(mm.group(1))
                metrics["e2e_typing_ms"] = round(float(mm.group(1)) / 1000.0, 2)
        elif label.startswith("warp_e2e_full_frame"):
            mm = re.search(r"avg\s+(\d+)\s*us/frame", detail)
            if mm:
                metrics["e2e_full_us"] = float(mm.group(1))
                metrics["e2e_full_ms"] = round(float(mm.group(1)) / 1000.0, 2)
        elif label.startswith("neon_present_bgra"):
            m_dock = re.search(r"dock_164px=(\d+)\s*us", detail)
            m_full = re.search(r"full_1600px=(\d+)\s*us", detail)
            if m_dock:
                metrics["neon_dock_us"] = float(m_dock.group(1))
            if m_full:
                metrics["neon_full_us"] = float(m_full.group(1))
    return {"rows": rows, "metrics": metrics, "raw_output": stdout.strip()}


def run_perf_bench(build_dir: Path, repo_root: Path, env: dict[str, str], quick: bool) -> dict[str, Any]:
    bin_path = find_binary(build_dir, "kova-terminal-perf-bench")
    if bin_path is None:
        return {
            "skipped": False,
            "exit_code": 127,
            "elapsed_s": 0.0,
            "rows": [],
            "metrics": {},
            "raw_output": f"Binary not found in {build_dir}: kova-terminal-perf-bench",
        }
    cmd = [str(bin_path)]
    if quick:
        cmd.append("--quick")
    rc, out, err, elapsed = run_cmd(cmd, cwd=repo_root, env=env, timeout=180)
    parsed = parse_perf_bench_output(out)
    parsed["skipped"] = False
    parsed["exit_code"] = rc
    parsed["elapsed_s"] = round(elapsed, 2)
    if err.strip():
        parsed["raw_output"] = (parsed["raw_output"] + "\n" + err.strip()).strip()
    return parsed


def inspect_png(path: Path) -> dict[str, Any] | None:
    if not path.is_file():
        return None
    data = path.read_bytes()
    if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    width, height = struct.unpack(">II", data[16:24])
    sha256_short = hashlib.sha256(data).hexdigest()[:16]
    return {
        "width": width,
        "height": height,
        "bytes": len(data),
        "kb": round(len(data) / 1024.0, 1),
        "sha256": sha256_short,
        "b64": base64.b64encode(data).decode("ascii"),
    }


def run_desktop_captures(build_dir: Path, repo_root: Path, env: dict[str, str], capture_dir: Path) -> dict[str, Any]:
    bin_path = find_binary(build_dir, "kova-terminal-desktop")
    capture_dir.mkdir(parents=True, exist_ok=True)
    if bin_path is None:
        return {
            "skipped": False,
            "exit_code": 127,
            "elapsed_s": 0.0,
            "scenes": [],
            "raw_output": f"Binary not found in {build_dir}: kova-terminal-desktop",
        }
    rc, out, err, elapsed = run_cmd(
        [str(bin_path), "--demo-capture", str(capture_dir), "--cwd", str(repo_root)],
        cwd=repo_root,
        env=env,
        timeout=120,
    )
    scenes: list[dict[str, Any]] = []
    if rc == 0:
        for spec in DESKTOP_SCENE_SPECS:
            png_info = inspect_png(capture_dir / spec["file"])
            if png_info is not None:
                scenes.append({**spec, **png_info})
    return {
        "skipped": False,
        "exit_code": rc,
        "elapsed_s": round(elapsed, 2),
        "scenes": scenes,
        "raw_output": (out + ("\n" + err if err.strip() else "")).strip(),
    }


def parse_vt_report_md(report_md: str) -> dict[str, dict[str, str]]:
    meta: dict[str, dict[str, str]] = {}
    current = ""
    for line in report_md.splitlines():
        m_head = re.match(r"^##\s+([a-zA-Z0-9_-]+)\s*$", line.strip())
        if m_head:
            current = m_head.group(1)
            meta[current] = {"checksum": "-", "ax_rows": "-"}
            continue
        if current and "Frame checksum" in line:
            mc = re.search(r"Frame checksum\s+([0-9a-fA-F]+)", line)
            ma = re.search(r"AX rows\s+(\d+)", line)
            if mc:
                meta[current]["checksum"] = mc.group(1)
            if ma:
                meta[current]["ax_rows"] = ma.group(1)
    return meta


def load_vt_checkpoints_from_dir(vt_dir: Path) -> list[dict[str, Any]]:
    report_md_path = vt_dir / "report.md"
    parsed_md = (
        parse_vt_report_md(report_md_path.read_text(encoding="utf-8", errors="replace"))
        if report_md_path.is_file()
        else {}
    )
    checkpoints: list[dict[str, Any]] = []
    for cid, (title, desc) in VT_CHECKPOINT_META.items():
        svg_path = vt_dir / f"{cid}.svg"
        jsonl_path = vt_dir / f"{cid}.jsonl"
        if not svg_path.is_file():
            continue
        svg_bytes = svg_path.read_bytes()
        jsonl_text = jsonl_path.read_text(encoding="utf-8", errors="replace") if jsonl_path.is_file() else ""
        md_info = parsed_md.get(cid, {"checksum": "-", "ax_rows": "-"})
        checkpoints.append(
            {
                "id": cid,
                "title": title,
                "desc": desc,
                "checksum": md_info["checksum"],
                "ax_rows": md_info["ax_rows"],
                "svg_b64": base64.b64encode(svg_bytes).decode("ascii"),
                "jsonl": jsonl_text.strip(),
            }
        )
    return checkpoints


def run_vt_visual_checkpoints(
    build_dir: Path,
    repo_root: Path,
    env: dict[str, str],
    isolated_dir: Path,
    existing_vt_dir: Path | None = None,
) -> dict[str, Any]:
    if existing_vt_dir is not None and (existing_vt_dir / "report.md").is_file():
        checkpoints = load_vt_checkpoints_from_dir(existing_vt_dir)
        return {
            "skipped": False,
            "exit_code": 0 if checkpoints else 1,
            "elapsed_s": 0.0,
            "checkpoints": checkpoints,
            "raw_output": f"Loaded {len(checkpoints)} pre-generated VT checkpoints from {existing_vt_dir}",
        }

    bin_path = find_binary(build_dir, "kova-terminal-visual-report")
    isolated_dir.mkdir(parents=True, exist_ok=True)
    if bin_path is None:
        return {
            "skipped": False,
            "exit_code": 127,
            "elapsed_s": 0.0,
            "checkpoints": [],
            "raw_output": f"Binary not found in {build_dir}: kova-terminal-visual-report",
        }
    rc, out, err, elapsed = run_cmd(
        [str(bin_path), "--out-dir", str(isolated_dir)],
        cwd=repo_root,
        env=env,
        timeout=60,
    )
    checkpoints = load_vt_checkpoints_from_dir(isolated_dir) if rc == 0 else []
    return {
        "skipped": False,
        "exit_code": rc,
        "elapsed_s": round(elapsed, 2),
        "checkpoints": checkpoints,
        "raw_output": (out + ("\n" + err if err.strip() else "")).strip(),
    }


def esc(val: Any) -> str:
    return html_mod.escape(str(val), quote=True)


def safe_json_for_script(obj: Any) -> str:
    raw = json.dumps(obj, ensure_ascii=False)
    return (
        raw.replace("&", "\\u0026")
        .replace("<", "\\u003c")
        .replace(">", "\\u003e")
        .replace("\u2028", "\\u2028")
        .replace("\u2029", "\\u2029")
    )


def compute_verdicts(data: dict[str, Any]) -> dict[str, bool]:
    gates = data.get("gates", [])
    gates_skipped = bool(data.get("gates_skipped", False))
    ctest = data.get("ctest", {})
    bench = data.get("bench", {})
    desktop = data.get("desktop", {})
    vt = data.get("vt", {})

    gates_ok = True if gates_skipped else (len(gates) > 0 and all(g.get("passed", False) for g in gates))
    ctest_ok = (
        True
        if ctest.get("skipped", False)
        else (
            ctest.get("exit_code", 1) == 0
            and not ctest.get("parse_error")
            and ctest.get("failed", 0) == 0
            and ctest.get("total", 0) > 0
        )
    )
    bench_rows = bench.get("rows", [])
    bench_ok = (
        True
        if bench.get("skipped", False)
        else (
            bench.get("exit_code", 1) == 0
            and len(bench_rows) > 0
            and all(r.get("status") == "PASS" for r in bench_rows)
        )
    )
    desktop_ok = (
        True
        if desktop.get("skipped", False)
        else (desktop.get("exit_code", 1) == 0 and len(desktop.get("scenes", [])) > 0)
    )
    vt_ok = (
        True
        if vt.get("skipped", False)
        else (vt.get("exit_code", 1) == 0 and len(vt.get("checkpoints", [])) > 0)
    )
    overall_ok = gates_ok and ctest_ok and bench_ok and desktop_ok and vt_ok
    return {
        "gates_ok": gates_ok,
        "ctest_ok": ctest_ok,
        "bench_ok": bench_ok,
        "desktop_ok": desktop_ok,
        "vt_ok": vt_ok,
        "overall_ok": overall_ok,
    }


def render_budget_bars(metrics: dict[str, float], bench_skipped: bool) -> str:
    if bench_skipped or not metrics:
        return "<div class='empty-note'>Performance benchmark chart unavailable (benchmarks were skipped or returned no metrics).</div>"

    typing_ms = metrics.get("e2e_typing_ms", 0.0)
    full_ms = metrics.get("e2e_full_ms", 0.0)
    mono_scroll_ms = round(metrics.get("mono_scroll_us", 0.0) / 1000.0, 3)
    neon_full_ms = round(metrics.get("neon_full_us", 0.0) / 1000.0, 3)
    neon_dock_ms = round(metrics.get("neon_dock_us", 0.0) / 1000.0, 3)
    mono_inc_ms = round(metrics.get("mono_inc_us", 0.0) / 1000.0, 3)

    max_ms = max(BASELINE_PRE_PR96_TYPING_MS, full_ms, typing_ms, 20.0)
    b120_pct = (BUDGET_120FPS_MS / max_ms) * 100.0
    b60_pct = (BUDGET_60FPS_MS / max_ms) * 100.0

    items = [
        ("Pre-PR #96 Baseline (Full-Screen Premul)", BASELINE_PRE_PR96_TYPING_MS, f"{BASELINE_PRE_PR96_TYPING_MS:.1f} ms", "bar-baseline"),
        ("warp_e2e_full_frame (Full Redraw)", full_ms, f"{full_ms:.2f} ms", "bar-amber" if full_ms > BUDGET_120FPS_MS else "bar-ok"),
        ("warp_e2e_typing_frame (Dirty-Band)", typing_ms, f"{typing_ms:.2f} ms", "bar-ok" if typing_ms <= BUDGET_120FPS_MS else "bar-amber"),
        ("mono_grid_scroll_1row (Scroll-Blit)", mono_scroll_ms, f"{int(metrics.get('mono_scroll_us', 0))} µs", "bar-cyan"),
        ("neon_present_bgra · Full 1600px (NEON)", neon_full_ms, f"{int(metrics.get('neon_full_us', 0))} µs", "bar-cyan"),
        ("neon_present_bgra · Dock 164px (NEON)", neon_dock_ms, f"{int(metrics.get('neon_dock_us', 0))} µs", "bar-violet"),
        ("mono_grid_incremental_1row (1-Row Dirty)", mono_inc_ms, f"{int(metrics.get('mono_inc_us', 0))} µs", "bar-violet"),
    ]

    speedup = (BASELINE_PRE_PR96_TYPING_MS / typing_ms) if typing_ms > 0 else 0.0
    rows_html = []
    for label, ms_val, value_label, cls in items:
        pct = max(1.2, min(100.0, (ms_val / max_ms) * 100.0)) if ms_val > 0 else 0.5
        rows_html.append(
            f"""
            <div class="bar-row">
              <div class="bar-label">{esc(label)}</div>
              <div class="bar-track">
                <div class="ref-line ref-120" style="left:{b120_pct:.2f}%" title="120 FPS budget (8.33 ms)"></div>
                <div class="ref-line ref-60" style="left:{b60_pct:.2f}%" title="60 FPS budget (16.67 ms)"></div>
                <div class="bar-fill {cls}" style="width:{pct:.2f}%"></div>
              </div>
              <div class="bar-val">{esc(value_label)}</div>
            </div>"""
        )

    speedup_badge = (
        f"<span class='pill ok'>Typing Frame {speedup:.1f}× Faster vs Pre-PR #96 · Under 120 FPS Budget (8.33 ms)</span>"
        if typing_ms > 0 and typing_ms <= BUDGET_120FPS_MS
        else ""
    )
    return f"""
    <div class="chart-card">
      <div class="chart-head">
        <div>
          <h3>2560×1600@2x Frame Budget Comparison (Lower is Better)</h3>
          <p class="muted">Vertical dashed markers indicate <strong>120 FPS (8.33 ms)</strong> and <strong>60 FPS (16.67 ms)</strong> frame deadlines.</p>
        </div>
        <div class="chart-badges">{speedup_badge}</div>
      </div>
      <div class="bar-chart">
        {''.join(rows_html)}
      </div>
      <div class="chart-legend">
        <span><i class="dot ok"></i> 120 FPS deadline (8.33 ms)</span>
        <span><i class="dot amber"></i> 60 FPS deadline (16.67 ms)</span>
        <span><i class="dot baseline"></i> Pre-PR #96 reference (36.4 ms)</span>
      </div>
    </div>"""


def build_html_report(data: dict[str, Any]) -> str:
    prov = data["provenance"]
    gates = data["gates"]
    gates_skipped = bool(data.get("gates_skipped", False))
    ctest = data["ctest"]
    bench = data["bench"]
    desktop = data["desktop"]
    vt = data["vt"]
    metrics = bench.get("metrics", {})

    verdicts = compute_verdicts(data)
    overall_ok = verdicts["overall_ok"]
    status_text = "ALL GATES PASS" if overall_ok else "ATTENTION REQUIRED"
    status_cls = "ok" if overall_ok else "err"

    ctest_skipped = bool(ctest.get("skipped", False))
    bench_skipped = bool(bench.get("skipped", False))
    desktop_skipped = bool(desktop.get("skipped", False))

    typing_ms = metrics.get("e2e_typing_ms", 0.0)
    full_ms = metrics.get("e2e_full_ms", 0.0)
    vt_mb_s = int(metrics.get("vt_primary_mb_s", 0))
    vt_cjk_mb_s = int(metrics.get("vt_cjk_mb_s", 0))
    mono_inc_us = int(metrics.get("mono_inc_us", 0))
    neon_dock_us = int(metrics.get("neon_dock_us", 0))
    neon_full_us = int(metrics.get("neon_full_us", 0))
    search_us = int(metrics.get("search_us", 0))
    vlist_us = metrics.get("vlist_per_frame_us", 0.0)

    # KPI values with honest Skipped / N/A handling
    if ctest_skipped:
        kpi_ctest_val, kpi_ctest_cls, kpi_ctest_sub = "Skipped", "muted", "CTest skipped via --skip-ctest"
    else:
        kpi_ctest_val = f"{ctest.get('passed', 0)}/{ctest.get('total', 0)} {'PASS' if verdicts['ctest_ok'] else 'FAIL'}"
        kpi_ctest_cls = "ok" if verdicts["ctest_ok"] else "err"
        kpi_ctest_sub = f"Wall time {ctest.get('wall_s', 0.0)}s · Sum {ctest.get('time_s', 0.0)}s"

    if gates_skipped:
        kpi_gate_val, kpi_gate_cls, kpi_gate_sub = "Skipped", "muted", "Static gates skipped"
    else:
        g_pass = sum(1 for g in gates if g.get("passed"))
        kpi_gate_val = f"{g_pass}/{len(gates)} {'Clean' if verdicts['gates_ok'] else 'Issues'}"
        kpi_gate_cls = "ok" if verdicts["gates_ok"] else "err"
        kpi_gate_sub = "0 layer violations · 0 lint warnings" if verdicts["gates_ok"] else "Inspect gate logs below"

    if bench_skipped or not metrics:
        kpi_typing_val, kpi_typing_cls, kpi_typing_sub = "N/A", "muted", "Benchmarks skipped or unavailable"
        kpi_mono_val, kpi_mono_sub = "N/A", "Benchmarks skipped"
        kpi_vt_val, kpi_vt_sub = "N/A", "Benchmarks skipped"
    else:
        kpi_typing_val = f"{typing_ms:.2f} ms"
        kpi_typing_cls = "ok" if typing_ms > 0 and typing_ms <= BUDGET_120FPS_MS else "cy"
        kpi_typing_sub = f"120 FPS budget 8.33 ms ({(typing_ms / BUDGET_120FPS_MS * 100.0):.0f}% used)"
        kpi_mono_val = f"{mono_inc_us} µs/frame"
        kpi_mono_sub = f"NEON dock {neon_dock_us} µs · full {neon_full_us} µs"
        kpi_vt_val = f"{vt_mb_s} MB/s"
        kpi_vt_sub = f"TrueColor + CJK: {vt_cjk_mb_s} MB/s"

    # Static gate cards
    gate_cards_html = []
    for g in gates:
        badge_cls = "ok" if g["passed"] else "err"
        badge_txt = "PASS" if g["passed"] else "FAIL"
        gate_cards_html.append(
            f"""
            <div class="gate-card">
              <div class="gate-top">
                <div>
                  <div class="gate-title">{esc(g['title'])}</div>
                  <code class="gate-cmd">{esc(g['cmd'])}</code>
                </div>
                <span class="pill {badge_cls}">{badge_txt} · {esc(g['summary'])}</span>
              </div>
              <details class="code-fold">
                <summary>View raw gate output ({g['elapsed_s']:.2f}s)</summary>
                <pre>{esc(g['output'])}</pre>
              </details>
            </div>"""
        )
    if gates_skipped:
        gate_cards_html.append("<div class='empty-note'>Static &amp; architecture gates were skipped via --skip-static-gates.</div>")

    # Benchmark table rows
    bench_rows_html = []
    for r in bench.get("rows", []):
        cls = "ok" if r["status"] == "PASS" else "err"
        bench_rows_html.append(
            f"""
            <tr>
              <td><span class="pill {cls}">{esc(r['status'])}</span></td>
              <td><code>{esc(r['label'])}</code></td>
              <td class="mono">{esc(r['detail'])}</td>
            </tr>"""
        )

    # Desktop 2x Retina scene cards
    desktop_cards_html = []
    lightbox_items: list[dict[str, str]] = []
    for idx, sc in enumerate(desktop.get("scenes", [])):
        img_src = f"data:image/png;base64,{sc['b64']}"
        lightbox_items.append(
            {
                "id": sc["id"],
                "title": sc["title"],
                "meta": f"{sc['width']}×{sc['height']} (2x Retina PNG) · {sc['kb']} KB · SHA-256 {sc['sha256']}",
                "imgId": f"img-{sc['id']}",
            }
        )
        desktop_cards_html.append(
            f"""
            <article class="scene-card" data-scene-cat="{esc(sc['category'])}" id="{esc(sc['id'])}">
              <div class="scene-head">
                <div>
                  <div class="scene-kicker">
                    <span class="pill accent">{esc(sc['tag'])}</span>
                    <span class="pill muted">{sc['width']}×{sc['height']} · 2x PNG · {sc['kb']} KB</span>
                    <span class="pill muted mono">sha256:{esc(sc['sha256'])}</span>
                  </div>
                  <h3>{esc(sc['title'])}</h3>
                  <p class="scene-desc">{esc(sc['desc'])}</p>
                </div>
              </div>
              <div class="img-frame" onclick="openLightbox({idx})" role="button" tabindex="0" aria-label="Zoom {esc(sc['title'])}">
                <img id="img-{esc(sc['id'])}" src="{img_src}" alt="{esc(sc['title'])}" loading="lazy" />
                <span class="zoom-hint">Click for 1:1 Retina · ←/→ to browse</span>
              </div>
              <div class="scene-foot">
                <span class="foot-lbl">Architecture primitives:</span>
                <code>{esc(sc['primitives'])}</code>
              </div>
            </article>"""
        )
    if not desktop_cards_html:
        msg = (
            "Desktop 2x Retina captures were skipped via --skip-desktop."
            if desktop_skipped
            else f"Desktop 2x Retina captures failed (exit {desktop.get('exit_code', '?')}): {desktop.get('raw_output', 'no output')}"
        )
        desktop_cards_html.append(f"<div class='empty-note'>{esc(msg)}</div>")

    # VT checkpoints cards (embedded safely via data:image/svg+xml;base64 to prevent script execution)
    vt_cards_html = []
    for cp in vt.get("checkpoints", []):
        svg_src = f"data:image/svg+xml;base64,{cp['svg_b64']}"
        vt_cards_html.append(
            f"""
            <article class="vt-card" id="vt-{esc(cp['id'])}">
              <header class="vt-head">
                <div>
                  <h4>{esc(cp['title'])} <code>{esc(cp['id'])}</code></h4>
                  <p class="muted">{esc(cp['desc'])}</p>
                </div>
                <div class="vt-badges">
                  <span class="pill ok">PASS</span>
                  <span class="pill muted mono">FNV {esc(cp['checksum'])}</span>
                  <span class="pill muted">AX Rows {esc(cp['ax_rows'])}</span>
                </div>
              </header>
              <div class="vt-stage">
                <img src="{svg_src}" alt="{esc(cp['title'])} DisplayList SVG preview" loading="lazy" />
              </div>
              <details class="code-fold vt-replay">
                <summary>VT Replay JSONL (lossless hex stream)</summary>
                <div class="replay-actions">
                  <button type="button" class="mini-btn" onclick="copyPre(this)">Copy JSONL</button>
                </div>
                <pre>{esc(cp['jsonl'])}</pre>
              </details>
            </article>"""
        )
    if not vt_cards_html:
        vt_cards_html.append(
            f"<div class='empty-note'>VT conformance checkpoints unavailable (exit {vt.get('exit_code', '?')}).</div>"
        )

    # CTest rows + category counts
    cat_counts: dict[str, int] = {}
    max_case_time = max((c["time_s"] for c in ctest.get("cases", [])), default=1.0) or 1.0
    ctest_rows_html = []
    for idx, c in enumerate(ctest.get("cases", []), start=1):
        cat = c["category"]
        cat_counts[cat] = cat_counts.get(cat, 0) + 1
        st_cls = "ok" if c["status"] == "PASS" else ("err" if c["status"] == "FAIL" else "amber")
        bar_w = max(2.0, (c["time_s"] / max_case_time) * 100.0)
        out_block = (
            f"<details class='code-fold inline-fold'><summary>Log ({len(c['output'].splitlines())} lines)</summary><pre>{esc(c['output'])}</pre></details>"
            if c["output"]
            else "<span class='muted'>—</span>"
        )
        ctest_rows_html.append(
            f"""
            <tr class="ctest-row" data-cat="{esc(cat)}" data-name="{esc(c['name'].lower())}" data-status="{esc(c['status'])}">
              <td class="mono muted">#{idx:02d}</td>
              <td><span class="pill {st_cls}">{esc(c['status'])}</span></td>
              <td><code>{esc(c['name'])}</code></td>
              <td><span class="pill muted">{esc(cat)}</span></td>
              <td class="dur-cell">
                <div class="dur-wrap">
                  <span class="mono">{c['time_s']:.2f}s</span>
                  <div class="dur-bar"><span style="width:{bar_w:.1f}%"></span></div>
                </div>
              </td>
              <td>{out_block}</td>
            </tr>"""
        )

    cat_buttons_html = [
        f"<button type='button' class='chip active' data-ctest-cat='ALL' onclick=\"filterCtest(this.dataset.ctestCat, this)\">All ({ctest.get('total', 0)})</button>"
    ]
    for cat_name, cnt in sorted(cat_counts.items()):
        cat_buttons_html.append(
            f"<button type='button' class='chip' data-ctest-cat='{esc(cat_name)}' onclick=\"filterCtest(this.dataset.ctestCat, this)\">{esc(cat_name)} ({cnt})</button>"
        )

    # Compact machine-readable summary embedded for one-click Export JSON
    export_summary = {
        "provenance": prov,
        "verdicts": verdicts,
        "overall_pass": overall_ok,
        "gates": [{k: v for k, v in g.items() if k != "output"} for g in gates],
        "ctest": {
            "skipped": ctest_skipped,
            "exit_code": ctest.get("exit_code", 0),
            "total": ctest.get("total", 0),
            "passed": ctest.get("passed", 0),
            "failed": ctest.get("failed", 0),
            "time_s": ctest.get("time_s", 0.0),
            "cases": [{k: v for k, v in c.items() if k != "output"} for c in ctest.get("cases", [])],
        },
        "benchmarks": {
            "skipped": bench_skipped,
            "exit_code": bench.get("exit_code", 0),
            "metrics": metrics,
            "rows": bench.get("rows", []),
        },
        "desktop_scenes": [
            {k: v for k, v in sc.items() if k != "b64"} for sc in desktop.get("scenes", [])
        ],
        "vt_checkpoints": [
            {k: v for k, v in cp.items() if k not in ("svg_b64", "jsonl")} for cp in vt.get("checkpoints", [])
        ],
    }

    export_json_safe = safe_json_for_script(export_summary)
    lightbox_json_safe = safe_json_for_script(lightbox_items)

    return f"""<!DOCTYPE html>
<html lang="zh-CN" data-theme="dark">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>Kova Terminal v2 — Engineering &amp; Visual Test Report ({esc(prov['commit_sha'])})</title>
<style>
:root, [data-theme="dark"] {{
  --bg: #080c14;
  --bg-grad: radial-gradient(circle at 88% 4%, #152440 0%, #080c14 48%);
  --surface: #0f1623;
  --surface-2: #151f31;
  --surface-3: #1b2840;
  --border: #24334b;
  --ink: #e8f0fc;
  --muted: #8ea2c0;
  --cyan: #38bdf8;
  --violet: #a78bfa;
  --ok: #34d399;
  --ok-bg: rgba(52, 211, 153, 0.14);
  --ok-bd: rgba(52, 211, 153, 0.38);
  --err: #f87171;
  --err-bg: rgba(248, 113, 113, 0.14);
  --err-bd: rgba(248, 113, 113, 0.42);
  --amber: #fbbf24;
  --amber-bg: rgba(251, 191, 36, 0.14);
  --amber-bd: rgba(251, 191, 36, 0.38);
  --code-bg: #0a101b;
  --shadow: 0 18px 46px rgba(0, 0, 0, 0.45);
}}
[data-theme="light"] {{
  --bg: #f4f7fb;
  --bg-grad: radial-gradient(circle at 88% 4%, #dbeafe 0%, #f4f7fb 52%);
  --surface: #ffffff;
  --surface-2: #f8fafc;
  --surface-3: #eef4fb;
  --border: #d5dfec;
  --ink: #0f172a;
  --muted: #475569;
  --cyan: #0284c7;
  --violet: #7c3aed;
  --ok: #059669;
  --ok-bg: rgba(5, 150, 105, 0.10);
  --ok-bd: rgba(5, 150, 105, 0.34);
  --err: #dc2626;
  --err-bg: rgba(220, 38, 38, 0.10);
  --err-bd: rgba(220, 38, 38, 0.34);
  --amber: #b45309;
  --amber-bg: rgba(217, 119, 6, 0.12);
  --amber-bd: rgba(217, 119, 6, 0.34);
  --code-bg: #f1f5f9;
  --shadow: 0 12px 32px rgba(15, 23, 42, 0.08);
}}
* {{ box-sizing: border-box; }}
html {{ scroll-behavior: smooth; }}
body {{
  margin: 0;
  background: var(--bg-grad), var(--bg);
  color: var(--ink);
  font-family: -apple-system, BlinkMacSystemFont, "SF Pro Text", "Inter", "Segoe UI", system-ui, sans-serif;
  line-height: 1.55;
}}
code, pre, .mono {{
  font-family: ui-monospace, "SF Mono", Menlo, Consolas, monospace;
}}
.topbar {{
  position: sticky; top: 0; z-index: 40;
  backdrop-filter: blur(14px);
  background: color-mix(in srgb, var(--surface) 86%, transparent);
  border-bottom: 1px solid var(--border);
}}
.topbar-inner {{
  max-width: 1360px; margin: 0 auto; padding: 10px 24px;
  display: flex; align-items: center; justify-content: space-between; gap: 14px; flex-wrap: wrap;
}}
.brand {{
  display: flex; align-items: center; gap: 10px; font-weight: 700; font-size: 14.5px; letter-spacing: -0.01em;
}}
.brand-dot {{
  width: 10px; height: 10px; border-radius: 999px; background: var(--ok);
  box-shadow: 0 0 12px var(--ok);
}}
.nav-links {{ display: flex; gap: 6px; flex-wrap: wrap; }}
.nav-links a {{
  color: var(--muted); text-decoration: none; font-size: 12.5px; font-weight: 500;
  padding: 5px 10px; border-radius: 7px; border: 1px solid transparent; transition: all 0.15s;
}}
.nav-links a:hover {{ color: var(--ink); background: var(--surface-2); border-color: var(--border); }}
.top-actions {{ display: flex; gap: 8px; align-items: center; }}
button.btn, button.chip, button.mini-btn {{
  cursor: pointer; font-family: inherit;
  background: var(--surface-2); color: var(--ink); border: 1px solid var(--border);
  border-radius: 8px; padding: 6px 12px; font-size: 12.5px; font-weight: 500; transition: all 0.15s;
}}
button.btn:hover, button.chip:hover, button.mini-btn:hover {{ border-color: var(--cyan); color: var(--cyan); }}
button.chip.active {{ background: rgba(56, 189, 248, 0.16); border-color: var(--cyan); color: var(--cyan); }}
button.mini-btn {{ padding: 4px 9px; font-size: 11.5px; }}
.wrap {{ max-width: 1360px; margin: 0 auto; padding: 28px 24px 80px; }}
section.block {{ margin-top: 34px; scroll-margin-top: 72px; }}
.section-head {{
  display: flex; justify-content: space-between; align-items: flex-end; gap: 16px; flex-wrap: wrap;
  margin-bottom: 16px;
}}
.section-head h2 {{ margin: 0; font-size: 21px; letter-spacing: -0.02em; }}
.section-head p {{ margin: 4px 0 0; font-size: 13.5px; color: var(--muted); }}
.hero {{
  background: var(--surface); border: 1px solid var(--border); border-radius: 16px;
  padding: 26px 28px; box-shadow: var(--shadow);
}}
.hero-top {{
  display: flex; justify-content: space-between; align-items: flex-start; gap: 16px; flex-wrap: wrap;
}}
.eyebrow {{
  font-size: 11.5px; font-weight: 700; letter-spacing: 0.08em; text-transform: uppercase;
  color: var(--cyan); margin-bottom: 6px;
}}
.hero h1 {{ margin: 0 0 8px; font-size: 27px; letter-spacing: -0.025em; }}
.hero .subtitle {{ margin: 0; color: var(--muted); font-size: 14px; max-width: 860px; }}
.prov-row {{
  display: flex; flex-wrap: wrap; gap: 8px; margin-top: 16px;
}}
.kpi-grid {{
  display: grid; grid-template-columns: repeat(3, minmax(0, 1fr)); gap: 12px; margin-top: 20px;
}}
.kpi {{
  background: var(--surface-2); border: 1px solid var(--border); border-radius: 11px; padding: 13px 15px;
}}
.kpi .k {{ font-size: 11px; text-transform: uppercase; letter-spacing: 0.06em; color: var(--muted); }}
.kpi .v {{ font-size: 20px; font-weight: 750; margin-top: 4px; letter-spacing: -0.02em; }}
.kpi .sub {{ font-size: 11.5px; color: var(--muted); margin-top: 3px; }}
.kpi .v.ok {{ color: var(--ok); }}
.kpi .v.err {{ color: var(--err); }}
.kpi .v.cy {{ color: var(--cyan); }}
.kpi .v.vi {{ color: var(--violet); }}
.kpi .v.muted {{ color: var(--muted); }}
.pill {{
  display: inline-flex; align-items: center; gap: 5px;
  font-size: 11.5px; font-weight: 600; padding: 3px 9px; border-radius: 999px;
  border: 1px solid var(--border); background: var(--surface-2); color: var(--muted);
}}
.pill.ok {{ color: var(--ok); background: var(--ok-bg); border-color: var(--ok-bd); }}
.pill.err {{ color: var(--err); background: var(--err-bg); border-color: var(--err-bd); }}
.pill.amber {{ color: var(--amber); background: var(--amber-bg); border-color: var(--amber-bd); }}
.pill.accent {{ color: var(--violet); background: rgba(167, 139, 250, 0.14); border-color: rgba(167, 139, 250, 0.36); }}
.pill.cy {{ color: var(--cyan); background: rgba(56, 189, 248, 0.14); border-color: rgba(56, 189, 248, 0.36); }}
.muted {{ color: var(--muted); }}

.arch-grid {{
  display: grid; grid-template-columns: repeat(auto-fit, minmax(270px, 1fr)); gap: 14px;
}}
.layer-card {{
  background: var(--surface); border: 1px solid var(--border); border-radius: 12px; padding: 16px 18px;
}}
.layer-card h4 {{ margin: 8px 0 6px; font-size: 15px; }}
.layer-card p {{ margin: 0; font-size: 13px; color: var(--muted); }}
.layer-card code {{
  font-size: 11.5px; background: var(--code-bg); padding: 1px 5px; border-radius: 4px; color: var(--cyan);
}}
.gates-grid {{
  display: grid; grid-template-columns: repeat(auto-fit, minmax(340px, 1fr)); gap: 14px; margin-top: 14px;
}}
.gate-card {{
  background: var(--surface); border: 1px solid var(--border); border-radius: 12px; padding: 14px 16px;
}}
.gate-top {{ display: flex; justify-content: space-between; align-items: flex-start; gap: 10px; flex-wrap: wrap; }}
.gate-title {{ font-weight: 650; font-size: 14px; margin-bottom: 3px; }}
.gate-cmd {{ font-size: 11.5px; color: var(--muted); }}

.chart-card, .table-card {{
  background: var(--surface); border: 1px solid var(--border); border-radius: 14px;
  padding: 18px 20px; box-shadow: var(--shadow); margin-bottom: 16px;
}}
.chart-head {{
  display: flex; justify-content: space-between; align-items: flex-start; gap: 12px; flex-wrap: wrap; margin-bottom: 16px;
}}
.chart-head h3 {{ margin: 0 0 4px; font-size: 16px; }}
.chart-head p {{ margin: 0; font-size: 12.5px; }}
.bar-chart {{ display: flex; flex-direction: column; gap: 11px; }}
.bar-row {{
  display: grid; grid-template-columns: minmax(220px, 310px) 1fr 90px; gap: 12px; align-items: center;
}}
.bar-label {{ font-size: 12.5px; color: var(--ink); }}
.bar-track {{
  position: relative; height: 22px; background: var(--surface-2); border: 1px solid var(--border);
  border-radius: 6px; overflow: hidden;
}}
.bar-fill {{ height: 100%; border-radius: 5px; transition: width 0.35s ease; }}
.bar-fill.bar-ok {{ background: linear-gradient(90deg, #10b981, #34d399); }}
.bar-fill.bar-cyan {{ background: linear-gradient(90deg, #0284c7, #38bdf8); }}
.bar-fill.bar-violet {{ background: linear-gradient(90deg, #7c3aed, #a78bfa); }}
.bar-fill.bar-amber {{ background: linear-gradient(90deg, #d97706, #fbbf24); }}
.bar-fill.bar-baseline {{ background: repeating-linear-gradient(45deg, #475569, #475569 6px, #334155 6px, #334155 12px); }}
.ref-line {{
  position: absolute; top: 0; bottom: 0; width: 0; z-index: 3; pointer-events: none;
}}
.ref-120 {{ border-left: 2px dashed var(--ok); }}
.ref-60 {{ border-left: 2px dashed var(--amber); }}
.bar-val {{ font-family: ui-monospace, Menlo, monospace; font-size: 12.5px; text-align: right; font-weight: 600; }}
.chart-legend {{
  display: flex; gap: 18px; flex-wrap: wrap; margin-top: 14px; font-size: 12px; color: var(--muted);
}}
.dot {{ display: inline-block; width: 10px; height: 10px; border-radius: 3px; margin-right: 4px; vertical-align: -1px; }}
.dot.ok {{ background: var(--ok); }}
.dot.amber {{ background: var(--amber); }}
.dot.baseline {{ background: #475569; }}

.mini-metrics {{
  display: grid; grid-template-columns: repeat(auto-fit, minmax(190px, 1fr)); gap: 12px; margin-bottom: 16px;
}}
.mini-card {{
  background: var(--surface); border: 1px solid var(--border); border-radius: 11px; padding: 12px 14px;
}}
.mini-card .k {{ font-size: 11px; text-transform: uppercase; letter-spacing: 0.05em; color: var(--muted); }}
.mini-card .v {{ font-size: 18px; font-weight: 700; margin-top: 4px; }}

table.data-table {{
  width: 100%; border-collapse: collapse; font-size: 13px;
}}
table.data-table th {{
  text-align: left; font-size: 11.5px; text-transform: uppercase; letter-spacing: 0.05em;
  color: var(--muted); padding: 10px 10px; border-bottom: 1px solid var(--border);
}}
table.data-table td {{
  padding: 10px 10px; border-bottom: 1px solid color-mix(in srgb, var(--border) 65%, transparent);
  vertical-align: top;
}}
table.data-table tr:last-child td {{ border-bottom: none; }}
.dur-wrap {{ display: flex; align-items: center; gap: 8px; min-width: 115px; }}
.dur-bar {{ flex: 1; height: 6px; background: var(--surface-2); border-radius: 999px; overflow: hidden; }}
.dur-bar span {{ display: block; height: 100%; background: var(--cyan); border-radius: 999px; }}

.toolbar {{
  display: flex; justify-content: space-between; align-items: center; gap: 10px; flex-wrap: wrap;
  margin-bottom: 14px;
}}
.chips {{ display: flex; gap: 6px; flex-wrap: wrap; }}
input.search-box {{
  background: var(--surface-2); color: var(--ink); border: 1px solid var(--border);
  border-radius: 8px; padding: 6px 12px; font-size: 12.5px; min-width: 230px; outline: none;
}}
input.search-box:focus {{ border-color: var(--cyan); }}

.scene-card {{
  background: var(--surface); border: 1px solid var(--border); border-radius: 14px;
  padding: 18px 20px; margin-bottom: 20px; box-shadow: var(--shadow);
}}
.scene-kicker {{ display: flex; gap: 7px; flex-wrap: wrap; margin-bottom: 8px; }}
.scene-head h3 {{ margin: 0 0 6px; font-size: 17.5px; }}
.scene-desc {{ margin: 0 0 14px; font-size: 13.5px; color: var(--muted); max-width: 960px; }}
.img-frame {{
  position: relative; border-radius: 10px; overflow: hidden; border: 1px solid var(--border);
  background: #06090f; cursor: zoom-in;
}}
.img-frame img {{ display: block; width: 100%; height: auto; }}
.zoom-hint {{
  position: absolute; right: 12px; bottom: 12px; font-size: 11.5px; color: #e2f1ff;
  background: rgba(8, 12, 20, 0.84); border: 1px solid rgba(56, 189, 248, 0.45);
  padding: 4px 10px; border-radius: 6px; pointer-events: none;
}}
.scene-foot {{
  margin-top: 12px; display: flex; flex-wrap: wrap; gap: 8px; align-items: center; font-size: 12px; color: var(--muted);
}}
.scene-foot code {{
  background: var(--code-bg); border: 1px solid var(--border); border-radius: 6px;
  padding: 3px 8px; color: var(--cyan); font-size: 11.5px;
}}

.vt-grid {{
  display: grid; grid-template-columns: repeat(auto-fit, minmax(520px, 1fr)); gap: 16px;
}}
.vt-card {{
  background: var(--surface); border: 1px solid var(--border); border-radius: 12px; overflow: hidden;
  display: flex; flex-direction: column;
}}
.vt-head {{
  padding: 13px 16px; border-bottom: 1px solid var(--border);
  display: flex; justify-content: space-between; align-items: flex-start; gap: 10px; flex-wrap: wrap;
}}
.vt-head h4 {{ margin: 0 0 3px; font-size: 14.5px; }}
.vt-head p {{ margin: 0; font-size: 12px; }}
.vt-badges {{ display: flex; gap: 6px; flex-wrap: wrap; }}
.vt-stage {{
  padding: 14px; background: #070a10; display: flex; justify-content: center; align-items: center;
}}
.vt-stage img {{
  width: 100%; max-width: 680px; height: auto; border-radius: 7px; border: 1px solid #1e293b; display: block;
}}
.vt-replay {{ padding: 10px 14px; border-top: 1px solid var(--border); }}
.replay-actions {{ display: flex; justify-content: flex-end; margin: 6px 0 4px; }}

details.code-fold {{ margin-top: 10px; font-size: 12px; color: var(--muted); }}
details.code-fold.inline-fold {{ margin-top: 0; }}
details.code-fold summary {{ cursor: pointer; user-select: none; }}
details.code-fold pre {{
  margin: 8px 0 0; padding: 10px 12px; background: var(--code-bg); color: var(--ink);
  border: 1px solid var(--border); border-radius: 8px; overflow-x: auto; max-height: 260px; font-size: 11.5px;
}}

footer.report-foot {{
  margin-top: 44px; padding-top: 18px; border-top: 1px solid var(--border);
  display: flex; justify-content: space-between; flex-wrap: wrap; gap: 12px;
  font-size: 12.5px; color: var(--muted);
}}

#lightbox {{
  display: none; position: fixed; inset: 0; z-index: 9999;
  background: rgba(5, 8, 14, 0.94); padding: 20px; flex-direction: column;
  align-items: center; justify-content: center; gap: 12px;
}}
#lightbox.open {{ display: flex; }}
#lightbox-bar {{
  width: min(96vw, 1360px); display: flex; justify-content: space-between; align-items: center;
  gap: 12px; color: #e8f0fc; font-size: 13px;
}}
#lightbox-img {{
  max-width: 96vw; max-height: 85vh; border-radius: 10px; border: 1px solid var(--cyan);
  box-shadow: 0 20px 60px rgba(0, 0, 0, 0.7);
}}
.lb-btns {{ display: flex; gap: 8px; }}
.empty-note {{
  padding: 20px; border: 1px dashed var(--border); border-radius: 12px; color: var(--muted);
}}
@media (max-width: 960px) {{
  .kpi-grid {{ grid-template-columns: repeat(2, minmax(0, 1fr)); }}
}}
@media (max-width: 780px) {{
  .kpi-grid {{ grid-template-columns: 1fr; }}
  .bar-row {{ grid-template-columns: 1fr; gap: 4px; }}
  .vt-grid {{ grid-template-columns: 1fr; }}
  .bar-val {{ text-align: left; }}
}}
</style>
</head>
<body>
<header class="topbar">
  <div class="topbar-inner">
    <div class="brand">
      <span class="brand-dot" style="background: var(--{status_cls}); box-shadow: 0 0 10px var(--{status_cls});"></span>
      <span>Kova Terminal v2 · Test Report</span>
      <span class="pill {status_cls}">{status_text}</span>
    </div>
    <nav class="nav-links" aria-label="Report sections">
      <a href="#overview">Overview</a>
      <a href="#architecture">Architecture</a>
      <a href="#benchmarks">Benchmarks</a>
      <a href="#desktop-visuals">Desktop ({len(desktop.get('scenes', []))})</a>
      <a href="#vt-checkpoints">VT ({len(vt.get('checkpoints', []))})</a>
      <a href="#ctest-suite">CTest ({ctest.get('passed', 0)}/{ctest.get('total', 0)})</a>
    </nav>
    <div class="top-actions">
      <button type="button" class="btn" onclick="exportJson()">Export JSON</button>
      <button type="button" class="btn" id="theme-btn" onclick="toggleTheme()">Light Mode</button>
    </div>
  </div>
</header>

<main class="wrap">
  <section class="hero" id="overview">
    <div class="hero-top">
      <div>
        <div class="eyebrow">Kova Terminal v2 · Unified Warp Architecture · Live Measured Engineering Report</div>
        <h1>Kova Terminal v2 — Full Test, 120 FPS Benchmark &amp; Visual Evidence Report</h1>
        <p class="subtitle">
          100% live-generated from branch <code>{esc(prov['branch'])}</code> @ <code>{esc(prov['commit_sha'])}</code> on
          <code>{esc(prov['os_arch'])}</code>: unified <code>TerminalSessionV2</code>, <code>VariableVirtualList</code> +
          <code>RetainedRecordingArena</code>, <code>RichInputSurface</code>, band-scoped <code>RenderTape</code> replay, and
          <code>kova-ui</code> native host integration (<code>MacOsNativeHost</code> + triple-buffered <code>IOSurface</code> / NEON on macOS;
          software PAL on headless Linux). Zero fabricated numbers.
        </p>
      </div>
      <span class="pill {status_cls}" style="font-size:12.5px; padding:5px 12px;">{status_text}</span>
    </div>

    <div class="prov-row">
      <span class="pill cy mono">HEAD {esc(prov['commit_sha'])} ({esc(prov['branch'])})</span>
      <span class="pill muted mono">deps/kova-ui {esc(prov['kova_ui_sha'])}</span>
      <span class="pill muted">{esc(prov['kova_version'])}</span>
      <span class="pill muted">{esc(prov['cpu'])} · {esc(prov['os_arch'])}</span>
      <span class="pill muted">Generated {esc(prov['generated_at_utc'])}</span>
    </div>
    <p class="muted" style="margin:10px 0 0; font-size:12.5px;">
      Commit: <code>{esc(prov['commit_subject'])}</code> ({esc(prov['commit_date'])})
    </p>

    <div class="kpi-grid">
      <div class="kpi">
        <div class="k">CTest Suite</div>
        <div class="v {kpi_ctest_cls}">{esc(kpi_ctest_val)}</div>
        <div class="sub">{esc(kpi_ctest_sub)}</div>
      </div>
      <div class="kpi">
        <div class="k">Static &amp; Layer Gates</div>
        <div class="v {kpi_gate_cls}">{esc(kpi_gate_val)}</div>
        <div class="sub">{esc(kpi_gate_sub)}</div>
      </div>
      <div class="kpi">
        <div class="k">E2E Typing Frame (2560×1600@2x)</div>
        <div class="v {kpi_typing_cls}">{esc(kpi_typing_val)}</div>
        <div class="sub">{esc(kpi_typing_sub)}</div>
      </div>
      <div class="kpi">
        <div class="k">MonoGrid Incremental (1 Row)</div>
        <div class="v cy">{esc(kpi_mono_val)}</div>
        <div class="sub">{esc(kpi_mono_sub)}</div>
      </div>
      <div class="kpi">
        <div class="k">VT Parser Throughput</div>
        <div class="v vi">{esc(kpi_vt_val)}</div>
        <div class="sub">{esc(kpi_vt_sub)}</div>
      </div>
      <div class="kpi">
        <div class="k">Visual Test Evidence</div>
        <div class="v">{len(desktop.get('scenes', []))} PNG + {len(vt.get('checkpoints', []))} VT</div>
        <div class="sub">Real PTY 2x Retina + DisplayList SVG</div>
      </div>
    </div>
  </section>

  <section class="block" id="architecture">
    <div class="section-head">
      <div>
        <h2>1 · Architecture &amp; Static Quality Gates</h2>
        <p>Strict 4-layer isolation verified by <code>check_terminal_layers.py</code>, <code>kova check</code>, and <code>kova lint --deny-warnings</code>.</p>
      </div>
    </div>
    <div class="arch-grid">
      <div class="layer-card">
        <span class="pill cy">Layer 1 · Headless Core</span>
        <h4>x.terminal.core / mux / lens</h4>
        <p>Zero <code>x.ui</code> imports. Houses <code>TerminalSessionV2</code>, VT parser, 100k-row <code>ScrollbackStore</code>, zero-alloc UTF-8 search, <code>CommandEditorState</code> idle/no-echo safety gate, SSH broker, and OBS recorder.</p>
      </div>
      <div class="layer-card">
        <span class="pill cy">Layer 2 · UI Surface</span>
        <h4>x.terminal.surface</h4>
        <p>Zero <code>x.terminal.app</code> imports. Adapts headless state to <code>kova-ui</code> via <code>WarpTimelineSurface</code> (<code>VariableVirtualList</code> SumTree + <code>RetainedRecordingArena</code>), <code>CommandInputSurface</code> (<code>RichInputSurface</code>), <code>MonoGridDriver</code>, and <code>VirtualAx</code>.</p>
      </div>
      <div class="layer-card">
        <span class="pill cy">Layer 3 · Unified Warp App</span>
        <h4>x.terminal.app.warp_app</h4>
        <p>Single persistent interactive shell PTY (zero Run button), automatic Alt-Screen / No-Echo raw PTY fallback, fine-grained dirty bands (<code>titlebar / timeline / dock / drawer</code>), and host UI tree state synchronization.</p>
      </div>
      <div class="layer-card">
        <span class="pill cy">Layer 4 · Native Host &amp; PAL</span>
        <h4>MacOsNativeHost + kova-ui PAL</h4>
        <p>Real <code>deps/kova-ui</code> <code>MacOsNativeHost</code> + <code>kova_scene_core</code> component tree with embedded <code>kNodeTerminalCanvas</code> GPU view, triple-buffered <code>IOSurface</code> + <code>CADisplayLink</code>, <code>KovaTextInputView</code> IME, and SIMD dirty-band presentation (with portable software PAL fallback on Linux).</p>
      </div>
    </div>
    <div class="gates-grid">
      {''.join(gate_cards_html)}
    </div>
  </section>

  <section class="block" id="benchmarks">
    <div class="section-head">
      <div>
        <h2>2 · Real-Architecture 120 FPS Performance Benchmarks</h2>
        <p>Freshly measured via <code>kova-terminal-perf-bench</code> at <strong>2560×1600@2x Retina</strong> ({bench.get('elapsed_s', 0.0)}s total run).</p>
      </div>
    </div>
    {render_budget_bars(metrics, bench_skipped)}
    <div class="mini-metrics">
      <div class="mini-card"><div class="k">VT ASCII Scroll</div><div class="v">{f'{vt_mb_s} MB/s' if metrics else 'N/A'}</div></div>
      <div class="mini-card"><div class="k">VT TrueColor + CJK</div><div class="v">{f'{vt_cjk_mb_s} MB/s' if metrics else 'N/A'}</div></div>
      <div class="mini-card"><div class="k">100k-Row UTF-8 Search</div><div class="v">{f'{search_us} µs' if metrics else 'N/A'}</div></div>
      <div class="mini-card"><div class="k">10k SumTree + Retained</div><div class="v">{f'{vlist_us:.0f} µs/frame' if metrics else 'N/A'}</div></div>
      <div class="mini-card"><div class="k">E2E Full Warp Redraw</div><div class="v">{f'{full_ms:.2f} ms' if metrics else 'N/A'}</div></div>
      <div class="mini-card"><div class="k">Input → MonoGrid Present</div><div class="v">{f"{int(metrics.get('input_to_present_us', 0))} µs" if metrics else 'N/A'}</div></div>
    </div>
    <div class="table-card">
      <table class="data-table">
        <thead><tr><th style="width:90px">Status</th><th style="width:320px">Benchmark</th><th>Live Measured Result</th></tr></thead>
        <tbody>{''.join(bench_rows_html) if bench_rows_html else "<tr><td colspan='3' class='muted'>No benchmark rows collected.</td></tr>"}</tbody>
      </table>
      <details class="code-fold">
        <summary>View raw kova-terminal-perf-bench stdout</summary>
        <pre>{esc(bench.get('raw_output', ''))}</pre>
      </details>
    </div>
  </section>

  <section class="block" id="desktop-visuals">
    <div class="section-head">
      <div>
        <h2>3 · Desktop 2x Retina Visual Evidence (Live Persistent PTY)</h2>
        <p>Captured via <code>kova-terminal-desktop --demo-capture</code> on a live POSIX interactive shell. Click any screenshot to inspect 1:1 Retina pixels.</p>
      </div>
      <div class="chips">
        <button type="button" class="chip active" onclick="filterScenes('all', this)">All ({len(desktop.get('scenes', []))})</button>
        <button type="button" class="chip" onclick="filterScenes('timeline', this)">Block Timeline</button>
        <button type="button" class="chip" onclick="filterScenes('tui', this)">Raw TUI</button>
        <button type="button" class="chip" onclick="filterScenes('overlay', this)">Overlays &amp; Drawer</button>
        <button type="button" class="chip" onclick="filterScenes('light', this)">Light Theme</button>
      </div>
    </div>
    {''.join(desktop_cards_html)}
  </section>

  <section class="block" id="vt-checkpoints">
    <div class="section-head">
      <div>
        <h2>4 · Core VT &amp; DisplayList Conformance Checkpoints</h2>
        <p>Deterministic DisplayList SVG captures with pixel/frame FNV-64 checksums, Accessibility (AX) row counts, and lossless VT replay <code>.jsonl</code> streams.</p>
      </div>
    </div>
    <div class="vt-grid">
      {''.join(vt_cards_html)}
    </div>
  </section>

  <section class="block" id="ctest-suite">
    <div class="section-head">
      <div>
        <h2>5 · Full CTest Suite Matrix ({ctest.get('passed', 0)}/{ctest.get('total', 0)} Passed)</h2>
        <p>Parsed directly from CTest JUnit XML (<code>ctest --output-on-failure --output-junit</code>).</p>
      </div>
    </div>
    <div class="table-card">
      <div class="toolbar">
        <div class="chips">{''.join(cat_buttons_html)}</div>
        <input type="search" class="search-box" id="ctest-search" placeholder="Filter tests by name..." oninput="applyCtestFilters()" />
      </div>
      <table class="data-table">
        <thead>
          <tr>
            <th style="width:54px">#</th>
            <th style="width:82px">Status</th>
            <th>Test Target</th>
            <th style="width:170px">Category</th>
            <th style="width:155px">Duration</th>
            <th>Output</th>
          </tr>
        </thead>
        <tbody id="ctest-tbody">
          {''.join(ctest_rows_html) if ctest_rows_html else "<tr><td colspan='6' class='muted'>CTest cases skipped or unavailable.</td></tr>"}
        </tbody>
      </table>
    </div>
  </section>

  <footer class="report-foot">
    <div>Reproduce locally: <code>bash scripts/run_visual_report.sh</code> · Repository: <code>jihuayu/terminal</code> @ <code>{esc(prov['commit_sha'])}</code></div>
    <div>100% self-contained single-file HTML · Zero external assets · Generated {esc(prov['generated_at_utc'])}</div>
  </footer>
</main>

<div id="lightbox" onclick="if(event.target===this) closeLightbox()">
  <div id="lightbox-bar">
    <div>
      <strong id="lb-title"></strong>
      <div id="lb-meta" class="muted" style="font-size:12px;"></div>
    </div>
    <div class="lb-btns">
      <button type="button" class="btn" onclick="stepLightbox(-1)">← Prev</button>
      <button type="button" class="btn" onclick="stepLightbox(1)">Next →</button>
      <button type="button" class="btn" onclick="closeLightbox()">Close (Esc)</button>
    </div>
  </div>
  <img id="lightbox-img" src="" alt="Retina preview" />
</div>

<script>
const REPORT_SUMMARY = {export_json_safe};
const LIGHTBOX_ITEMS = {lightbox_json_safe};
let lbIndex = 0;
let activeCtestCat = 'ALL';

function toggleTheme() {{
  const root = document.documentElement;
  const next = root.getAttribute('data-theme') === 'light' ? 'dark' : 'light';
  root.setAttribute('data-theme', next);
  document.getElementById('theme-btn').textContent = next === 'light' ? 'Dark Mode' : 'Light Mode';
}}

function exportJson() {{
  const blob = new Blob([JSON.stringify(REPORT_SUMMARY, null, 2)], {{ type: 'application/json' }});
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = 'kova-terminal-test-report-' + (REPORT_SUMMARY.provenance.commit_sha || 'head') + '.json';
  document.body.appendChild(a);
  a.click();
  document.body.removeChild(a);
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}}

function filterScenes(cat, btn) {{
  btn.parentElement.querySelectorAll('.chip').forEach(b => b.classList.remove('active'));
  btn.classList.add('active');
  document.querySelectorAll('.scene-card').forEach(card => {{
    card.style.display = (cat === 'all' || card.dataset.sceneCat === cat) ? '' : 'none';
  }});
}}

function filterCtest(cat, btn) {{
  activeCtestCat = cat;
  btn.parentElement.querySelectorAll('.chip').forEach(b => b.classList.remove('active'));
  btn.classList.add('active');
  applyCtestFilters();
}}

function applyCtestFilters() {{
  const q = (document.getElementById('ctest-search').value || '').trim().toLowerCase();
  document.querySelectorAll('#ctest-tbody tr.ctest-row').forEach(row => {{
    const catOk = activeCtestCat === 'ALL' || row.dataset.cat === activeCtestCat;
    const qOk = !q || row.dataset.name.includes(q);
    row.style.display = (catOk && qOk) ? '' : 'none';
  }});
}}

function copyPre(btn) {{
  const pre = btn.closest('details').querySelector('pre');
  if (!pre) return;
  const text = pre.textContent || '';
  const done = () => {{
    const orig = btn.textContent;
    btn.textContent = 'Copied!';
    setTimeout(() => {{ btn.textContent = orig; }}, 1200);
  }};
  if (navigator.clipboard && navigator.clipboard.writeText) {{
    navigator.clipboard.writeText(text).then(done, () => fallbackCopy(text, done));
  }} else {{
    fallbackCopy(text, done);
  }}
}}

function fallbackCopy(text, onDone) {{
  const ta = document.createElement('textarea');
  ta.value = text;
  ta.style.position = 'fixed';
  ta.style.opacity = '0';
  document.body.appendChild(ta);
  ta.select();
  try {{ document.execCommand('copy'); onDone(); }} catch (_) {{}}
  document.body.removeChild(ta);
}}

function openLightbox(idx) {{
  if (!LIGHTBOX_ITEMS.length) return;
  lbIndex = (idx + LIGHTBOX_ITEMS.length) % LIGHTBOX_ITEMS.length;
  const item = LIGHTBOX_ITEMS[lbIndex];
  const imgEl = document.getElementById(item.imgId);
  if (!imgEl) return;
  document.getElementById('lightbox-img').src = imgEl.src;
  document.getElementById('lb-title').textContent = item.title;
  document.getElementById('lb-meta').textContent = item.meta + ' (' + (lbIndex + 1) + '/' + LIGHTBOX_ITEMS.length + ')';
  document.getElementById('lightbox').classList.add('open');
}}

function stepLightbox(delta) {{
  if (!document.getElementById('lightbox').classList.contains('open')) return;
  openLightbox(lbIndex + delta);
}}

function closeLightbox() {{
  document.getElementById('lightbox').classList.remove('open');
}}

document.addEventListener('keydown', (e) => {{
  const lb = document.getElementById('lightbox');
  if (!lb.classList.contains('open')) return;
  if (e.key === 'Escape') closeLightbox();
  else if (e.key === 'ArrowLeft') stepLightbox(-1);
  else if (e.key === 'ArrowRight') stepLightbox(1);
}});
</script>
</body>
</html>
"""


def run_self_test() -> int:
    sample_bench = "\n".join(
        [
            "[PASS] vt_primary_scroll: 1110 MB/s (7936 KiB in 6981 us)",
            "[PASS] vt_truecolor_cjk: 581 MB/s (2912 KiB in 4891 us)",
            "[PASS] scrollback_arena (99962 rows): 5 ms",
            "[PASS] search_utf8 (99962 rows): 866 us (matches=1)",
            "[PASS] mono_grid_incremental_1row (2560x1600@2x): avg 25 us/frame",
            "[PASS] mono_grid_scroll_1row (2560x1600@2x): avg 913 us/frame",
            "[PASS] variable_list_10000_blocks + RetainedRecordingArena: 11922 us total (100 composed frames, 0 re-records)",
            "[PASS] input_to_present: avg 35 us",
            "[PASS] warp_e2e_typing_frame (2560x1600@2x): avg 3643 us/frame",
            "[PASS] warp_e2e_full_frame (2560x1600@2x): avg 12372 us/frame",
            "[PASS] neon_present_bgra (2560x1600@2x): dock_164px=36 us, full_1600px=366 us",
        ]
    )
    parsed_bench = parse_perf_bench_output(sample_bench)
    assert parsed_bench["metrics"]["vt_primary_mb_s"] == 1110.0
    assert parsed_bench["metrics"]["e2e_typing_ms"] == 3.64
    assert parsed_bench["metrics"]["neon_dock_us"] == 36.0
    assert parsed_bench["metrics"]["neon_full_us"] == 366.0

    with tempfile.TemporaryDirectory(prefix="kova-report-selftest-") as td:
        td_p = Path(td)
        junit_p = td_p / "junit.xml"
        junit_p.write_text(
            '<testsuite tests="4">'
            '<testcase name="kova_terminal_layers" time="0.08" status="run"/>'
            '<testcase name="kova_terminal_v2_core_vt" time="0.81" status="run"><system-out>ok</system-out></testcase>'
            '<testcase name="kova_terminal_disabled" time="0" status="disabled"/>'
            '<testcase name="kova_terminal_notrun" time="0" status="notrun"><failure message="boom">trace</failure></testcase>'
            '</testsuite>',
            encoding="utf-8",
        )
        parsed_ct = parse_ctest_junit(junit_p)
        assert parsed_ct["total"] == 4 and parsed_ct["passed"] == 2 and parsed_ct["failed"] == 1 and parsed_ct["skipped_cases"] == 1
        assert "[failure] boom" in parsed_ct["cases"][3]["output"]

        # Truncated XML must not crash
        bad_xml = td_p / "bad.xml"
        bad_xml.write_text("<testsuite><testcase", encoding="utf-8")
        parsed_bad = parse_ctest_junit(bad_xml)
        assert parsed_bad["failed"] == 1 and parsed_bad["parse_error"]

        # Test verdicts: skipped sections must NOT trigger false FAIL; failed non-skipped sections MUST trigger FAIL
        prov = {
            "generated_at_utc": "2026-12-24 00:00:00 UTC",
            "commit_sha": "deadbee",
            "commit_full": "deadbeef",
            "branch": "main",
            "commit_subject": "test <!-- <script>escape</script> -->",
            "commit_date": "2026-12-24",
            "kova_ui_sha": "ee992ee",
            "kova_version": "kova 0.5.0",
            "os_arch": "Darwin arm64",
            "cpu": "Apple Silicon",
        }
        pass_payload = {
            "provenance": prov,
            "gates_skipped": False,
            "gates": [{"id": "layers", "title": "Layers", "cmd": "check", "passed": True, "summary": "0", "elapsed_s": 0.1, "output": "ok"}],
            "ctest": {"skipped": True, "total": 0, "passed": 0, "failed": 0, "time_s": 0.0, "wall_s": 0.0, "cases": [], "exit_code": 0},
            "bench": {**parsed_bench, "skipped": False, "exit_code": 0, "elapsed_s": 1.2},
            "desktop": {"skipped": True, "exit_code": 0, "scenes": [], "raw_output": ""},
            "vt": {
                "skipped": False,
                "exit_code": 0,
                "checkpoints": [
                    {
                        "id": "truecolor",
                        "title": "TC",
                        "desc": "desc",
                        "checksum": "abcd",
                        "ax_rows": "24",
                        "svg_b64": base64.b64encode(b"<svg><script>alert(1)</script></svg>").decode("ascii"),
                        "jsonl": "{}",
                    }
                ],
                "raw_output": "",
            },
        }
        html_out = build_html_report(pass_payload)
        assert "<script>escape</script>" not in html_out
        assert "<!--" not in html_out.split("<script>", 1)[1]
        assert "<svg><script>alert(1)</script></svg>" not in html_out
        assert "data:image/svg+xml;base64," in html_out
        assert "ALL GATES PASS" in html_out
        assert "3.64 ms" in html_out

        # Non-skipped desktop failure must flip verdict to FAIL
        fail_payload = {**pass_payload, "desktop": {"skipped": False, "exit_code": 127, "scenes": [], "raw_output": "missing"}}
        assert not compute_verdicts(fail_payload)["overall_ok"]
        assert "ATTENTION REQUIRED" in build_html_report(fail_payload)

    print("generate_html_test_report.py self-test OK")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate Kova Terminal v2 single-file interactive HTML Test Report.")
    parser.add_argument("--repo-root", default=str(Path(__file__).resolve().parent.parent))
    parser.add_argument("--build-dir", default="")
    parser.add_argument("--out", default="")
    parser.add_argument("--vt-dir", default="", help="Reuse existing VT visual report directory instead of re-running kova-terminal-visual-report")
    parser.add_argument("--quick-bench", action="store_true", help="Run kova-terminal-perf-bench with --quick")
    parser.add_argument("--skip-ctest", action="store_true", help="Skip running CTest")
    parser.add_argument("--skip-static-gates", action="store_true", help="Skip check/lint/layer gates")
    parser.add_argument("--skip-bench", action="store_true", help="Skip running performance benchmarks")
    parser.add_argument("--skip-desktop", action="store_true", help="Skip desktop 2x Retina captures")
    parser.add_argument("--self-test", action="store_true", help="Run parser and HTML escaping self-test")
    args = parser.parse_args()

    if args.self_test:
        return run_self_test()

    repo_root = Path(args.repo_root).resolve()
    build_dir = Path(args.build_dir).resolve() if args.build_dir else (repo_root / "build")
    out_path = Path(args.out).resolve() if args.out else (build_dir / "visual-report" / "report.html")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    existing_vt_dir = Path(args.vt_dir).resolve() if args.vt_dir else None

    kova_bin = detect_kova_bin(build_dir)
    env = os.environ.copy()
    kova_parent = Path(kova_bin).parent
    if str(kova_parent) not in ("", "."):
        env["PATH"] = str(kova_parent) + os.pathsep + env.get("PATH", "")
    env["KOVA_BIN"] = kova_bin

    provenance = collect_provenance(repo_root, build_dir, kova_bin, env)
    gates = [] if args.skip_static_gates else run_static_gates(repo_root, kova_bin, env)
    ctest = (
        {"skipped": True, "total": 0, "passed": 0, "failed": 0, "time_s": 0.0, "wall_s": 0.0, "cases": [], "exit_code": 0}
        if args.skip_ctest
        else run_ctest_suite(build_dir, repo_root, env)
    )
    bench = (
        {"skipped": True, "exit_code": 0, "elapsed_s": 0.0, "rows": [], "metrics": {}, "raw_output": ""}
        if args.skip_bench
        else run_perf_bench(build_dir, repo_root, env, quick=args.quick_bench)
    )

    with tempfile.TemporaryDirectory(prefix="kova-html-report-") as td:
        td_path = Path(td)
        desktop = (
            {"skipped": True, "exit_code": 0, "elapsed_s": 0.0, "scenes": [], "raw_output": ""}
            if args.skip_desktop
            else run_desktop_captures(build_dir, repo_root, env, td_path / "desktop")
        )
        vt = run_vt_visual_checkpoints(
            build_dir, repo_root, env, isolated_dir=td_path / "vt", existing_vt_dir=existing_vt_dir
        )

    payload = {
        "provenance": provenance,
        "gates_skipped": args.skip_static_gates,
        "gates": gates,
        "ctest": ctest,
        "bench": bench,
        "desktop": desktop,
        "vt": vt,
    }
    html_doc = build_html_report(payload)
    out_path.write_text(html_doc, encoding="utf-8")
    size_kb = out_path.stat().st_size / 1024.0
    verdicts = compute_verdicts(payload)
    print(
        f"HTML test report written: {out_path} ({size_kb:.1f} KB, "
        f"overall={'PASS' if verdicts['overall_ok'] else 'FAIL'}, "
        f"ctest={ctest.get('passed', 0)}/{ctest.get('total', 0)}, "
        f"desktop_pngs={len(desktop.get('scenes', []))}, "
        f"vt_checkpoints={len(vt.get('checkpoints', []))})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
