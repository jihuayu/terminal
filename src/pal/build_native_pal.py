#!/usr/bin/env python3
"""Cross-platform native PAL & helper build driver for `kova build` (zero CMake).

Invoked by `mod.kova` via `b.add_system_cmd`.
Builds:
  - `kova-out/lib/` static libs (all 7 PAL/test-support libs)
  - `kova-out/obj/` native objects and the exported Kova mux object
  - `kova-out/bin/kova-ssh-askpass(.exe)` (pure C helper)
  - `kova-out/bin/kova-terminal-mux(.exe)` (entry_pal.c + exported Kova object)
  - Kova executables requiring platform render PAL link flags (`--build-kova-render`)
"""

from __future__ import annotations

import argparse
import json
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT_DIR = Path(os.environ.get("KOVA_OUT_DIR") or (ROOT / "kova-out")).resolve()
OBJ_DIR = OUT_DIR / "obj"
LIB_DIR = OUT_DIR / "lib"
BIN_DIR = OUT_DIR / "bin"

IS_WIN = sys.platform == "win32"
IS_MAC = sys.platform == "darwin"
IS_LINUX = sys.platform.startswith("linux")

EXE_EXT = ".exe" if IS_WIN else ""
OBJ_EXT = ".obj" if IS_WIN else ".o"

MACOS_FRAMEWORKS = [
    "Cocoa",
    "Foundation",
    "CoreGraphics",
    "CoreImage",
    "CoreText",
    "ImageIO",
    "QuartzCore",
    "IOSurface",
    "Metal",
]

WIN_RENDER_LIBS = [
    "d3d11.lib",
    "dxgi.lib",
    "dcomp.lib",
    "dwmapi.lib",
    "imm32.lib",
    "comctl32.lib",
    "shlwapi.lib",
    "uuid.lib",
    "oleaut32.lib",
    "shell32.lib",
    "advapi32.lib",
    "ws2_32.lib",
    "d2d1.lib",
    "dwrite.lib",
    "windowscodecs.lib",
    "ole32.lib",
    "user32.lib",
    "gdi32.lib",
]


def lib_path(name: str) -> Path:
    if IS_WIN:
        return LIB_DIR / f"{name}.lib"
    return LIB_DIR / f"lib{name}.a"


def find_kova_ui_dir() -> Path:
    candidates: list[Path] = []
    env_dir = os.environ.get("KOVA_UI_DIR", "").strip()
    if env_dir:
        candidates.append(Path(env_dir))
    candidates.append(ROOT / "deps" / "kova-ui")
    candidates.append(ROOT.parent / "kova-ui")
    candidates.append(ROOT.parent / "keel-ui")
    for cand in candidates:
        abi_header = cand / "include" / "kova" / "ffi" / "kova_app_infra_abi.h"
        if abi_header.is_file():
            return cand.resolve()
    raise RuntimeError(
        "Could not locate kova-pl/ui (include/kova/ffi/kova_app_infra_abi.h). "
        "Clone https://github.com/kova-pl/ui into deps/kova-ui or set KOVA_UI_DIR."
    )


def ensure_link_dir(target: Path, link: Path) -> None:
    if link.exists() or link.is_symlink():
        return
    link.parent.mkdir(parents=True, exist_ok=True)
    if IS_WIN:
        res = subprocess.run(
            ["cmd", "/c", "mklink", "/J", str(link), str(target)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
        if res.returncode == 0 and link.exists():
            return
    os.symlink(target, link, target_is_directory=True)


def find_kova_i18n_dir(kova_ui_dir: Path) -> Path | None:
    candidates: list[Path] = []
    env_dir = os.environ.get("KOVA_I18N_DIR", "").strip()
    if env_dir:
        candidates.append(Path(env_dir))
    candidates.append(ROOT / "deps" / "kova-i18n")
    candidates.append(kova_ui_dir.parent / "kova-i18n")
    candidates.append(ROOT.parent / "kova-i18n")
    for cand in candidates:
        if (cand / "x" / "i18n").is_dir():
            return cand.resolve()
    return None


def ensure_kova_ui_links(kova_ui_dir: Path) -> None:
    ensure_link_dir(kova_ui_dir, ROOT / "deps" / "kova-ui")
    for pkg in ("ui", "infra", "pal", "dev", "app"):
        ensure_link_dir(kova_ui_dir / "x" / pkg, ROOT / "x" / pkg)
    kova_i18n_dir = find_kova_i18n_dir(kova_ui_dir)
    if kova_i18n_dir is not None:
        ensure_link_dir(kova_i18n_dir, ROOT / "deps" / "kova-i18n")
        ensure_link_dir(kova_i18n_dir / "x" / "i18n", ROOT / "x" / "i18n")


def find_kova_bin() -> str:
    for env_key in ("KOVA_BIN", "KOVA_TERMINAL_KOVA_BIN"):
        val = os.environ.get(env_key, "").strip()
        if val and Path(val).is_file():
            return str(Path(val))
    sdk = os.environ.get("KOVA_SDK_DIR", "").strip()
    if sdk:
        cand = Path(sdk) / "bin" / f"kova{EXE_EXT}"
        if cand.is_file():
            return str(cand)
    found = shutil.which("kova")
    if found:
        return found
    raise RuntimeError(
        "kova compiler not found. Put <KOVA_SDK_DIR>/bin on PATH or set KOVA_SDK_DIR / KOVA_BIN."
    )


_MSVC_ENV_CACHE: dict[str, str] | None = None


def load_msvc_env() -> dict[str, str]:
    global _MSVC_ENV_CACHE
    if _MSVC_ENV_CACHE is not None:
        return dict(_MSVC_ENV_CACHE)
    env = dict(os.environ)
    if shutil.which("cl", path=env.get("PATH")) and shutil.which("lib", path=env.get("PATH")) and shutil.which("link", path=env.get("PATH")):
        _MSVC_ENV_CACHE = dict(env)
        return env

    vswhere_candidates = [
        Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"))
        / "Microsoft Visual Studio"
        / "Installer"
        / "vswhere.exe",
        Path(os.environ.get("ProgramFiles", r"C:\Program Files"))
        / "Microsoft Visual Studio"
        / "Installer"
        / "vswhere.exe",
    ]
    vs_install = ""
    for vswhere in vswhere_candidates:
        if vswhere.is_file():
            res = subprocess.run(
                [
                    str(vswhere),
                    "-latest",
                    "-products",
                    "*",
                    "-requires",
                    "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                    "-property",
                    "installationPath",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            if res.returncode == 0 and res.stdout.strip():
                vs_install = res.stdout.strip().splitlines()[0].strip()
                break
    if not vs_install:
        raise RuntimeError(
            "MSVC cl.exe not found on PATH and vswhere.exe could not locate a VS C++ Build Tools installation."
        )
    vcvars = Path(vs_install) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
    if not vcvars.is_file():
        raise RuntimeError(f"vcvars64.bat not found at {vcvars}")
    res = subprocess.run(
        f'cmd /s /c ""{vcvars}" >nul && set"',
        capture_output=True,
        text=True,
        shell=True,
        check=False,
    )
    if res.returncode != 0:
        raise RuntimeError(f"Failed to run vcvars64.bat (exit {res.returncode}): {res.stderr}")
    msvc_env: dict[str, str] = {}
    for line in res.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            if k:
                msvc_env[k] = v
    _MSVC_ENV_CACHE = dict(msvc_env)
    return msvc_env


def run(cmd: list[str], env: dict[str, str] | None = None, cwd: Path = ROOT) -> None:
    res = subprocess.run(cmd, cwd=str(cwd), env=env, check=False)
    if res.returncode != 0:
        raise RuntimeError(f"Command failed (exit {res.returncode}): {' '.join(cmd)}")


def pkg_config_flags(args: list[str], required: bool = True) -> list[str]:
    pkg_cfg = shutil.which("pkg-config")
    if not pkg_cfg:
        if required:
            raise RuntimeError("pkg-config is required on Linux to locate pangocairo/harfbuzz/libpng.")
        return []
    res = subprocess.run([pkg_cfg, *args], capture_output=True, text=True, check=False)
    if res.returncode != 0:
        if required:
            raise RuntimeError(f"pkg-config {' '.join(args)} failed: {res.stderr.strip()}")
        return []
    return shlex.split(res.stdout)


def newest_mtime(paths: list[Path]) -> float:
    latest = 0.0
    for p in paths:
        try:
            mt = p.stat().st_mtime
        except OSError:
            continue
        if mt > latest:
            latest = mt
    return latest


def collect_header_mtime(include_dirs: list[Path]) -> float:
    latest = 0.0
    for d in include_dirs:
        if not d.is_dir():
            continue
        for ext in ("*.h", "*.hpp"):
            for p in d.rglob(ext):
                try:
                    mt = p.stat().st_mtime
                except OSError:
                    continue
                if mt > latest:
                    latest = mt
    return latest


def needs_rebuild(out: Path, deps: list[Path], header_mtime: float = 0.0) -> bool:
    if not out.is_file():
        return True
    out_mt = out.stat().st_mtime
    if header_mtime > out_mt:
        return True
    return newest_mtime(deps) > out_mt


def compile_obj(
    src: Path,
    obj: Path,
    includes: list[Path],
    defines: list[str],
    extra_c_flags: list[str],
    extra_cxx_flags: list[str],
    env: dict[str, str],
    header_mtime: float,
) -> Path:
    obj.parent.mkdir(parents=True, exist_ok=True)
    if not needs_rebuild(obj, [src, Path(__file__)], header_mtime):
        return obj

    ext = src.suffix.lower()
    is_cpp = ext in (".cpp", ".cc", ".cxx", ".mm")
    is_objc = ext in (".m", ".mm")

    if IS_WIN:
        cl = shutil.which("cl", path=env.get("PATH")) or "cl.exe"
        cmd = [cl, "/nologo", "/c", "/O1", "/Gy", "/Gw", "/Zc:inline", "/MT"]
        if is_cpp:
            cmd.extend(["/std:c++20", "/EHsc", "/GR-", "/utf-8"])
            cmd.extend(extra_cxx_flags)
        else:
            cmd.extend(["/std:c11", "/experimental:c11atomics", "/utf-8"])
            cmd.extend(extra_c_flags)
        for inc in includes:
            cmd.append(f"/I{inc}")
        for d in defines:
            cmd.append(f"/D{d}")
        cmd.extend([f"/Fo{obj}", str(src)])
        run(cmd, env=env)
    else:
        cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc") or "cc"
        cxx = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("c++") or "c++"
        cmd = [cxx if is_cpp else cc, "-c", "-Os", "-ffunction-sections", "-fdata-sections", "-fPIC"]
        if is_cpp:
            cmd.extend(["-std=c++20", "-fno-rtti"])
            cmd.extend(extra_cxx_flags)
        else:
            cmd.append("-std=c11")
            cmd.extend(extra_c_flags)
        if is_objc:
            cmd.append("-fobjc-arc")
        for inc in includes:
            cmd.extend(["-I", str(inc)])
        for d in defines:
            cmd.append(f"-D{d}")
        cmd.extend(["-o", str(obj), str(src)])
        run(cmd, env=env)
    return obj


def archive_lib(name: str, objs: list[Path], env: dict[str, str]) -> Path:
    out = lib_path(name)
    out.parent.mkdir(parents=True, exist_ok=True)
    if not needs_rebuild(out, [*objs, Path(__file__)]):
        return out
    if out.is_file():
        out.unlink()
    if IS_WIN:
        lib_exe = shutil.which("lib", path=env.get("PATH")) or "lib.exe"
        run([lib_exe, "/nologo", f"/OUT:{out}", *[str(o) for o in objs]], env=env)
    else:
        ar = os.environ.get("AR") or shutil.which("ar") or "ar"
        run([ar, "rcs", str(out), *[str(o) for o in objs]], env=env)
    return out


def build_static_lib(
    name: str,
    sources: list[Path],
    includes: list[Path],
    defines: list[str],
    extra_c_flags: list[str],
    extra_cxx_flags: list[str],
    env: dict[str, str],
) -> Path:
    header_mt = collect_header_mtime(includes)
    sub_dir = OBJ_DIR / name
    objs: list[Path] = []
    for src in sources:
        obj = sub_dir / (src.stem + OBJ_EXT)
        objs.append(
            compile_obj(src, obj, includes, defines, extra_c_flags, extra_cxx_flags, env, header_mt)
        )
    return archive_lib(name, objs, env)


def desktop_sdk(ui: Path) -> Path:
    env_sdk = os.environ.get("KOVA_UI_DESKTOP_SDK") or os.environ.get("KOVA_UI_SDK_DIR")
    if env_sdk:
        return Path(env_sdk).resolve()
    if IS_LINUX:
        linux_sdk = ui / "build/window-linux/sdk"
        if linux_sdk.is_dir():
            return linux_sdk.resolve()
    return (ui / "build/window/sdk").resolve()


def sdk_file(ui: Path, relative: str) -> Path:
    path = desktop_sdk(ui) / relative
    if not path.is_file():
        raise RuntimeError(f"Missing {path}. Install the matching kova-ui Desktop SDK "
                           "or set KOVA_UI_DESKTOP_SDK (see kova-ui/docs/window-shell.md).")
    return path


def macos_png_link_args() -> list[str]:
    flags = pkg_config_flags(["--libs", "libpng"], required=False)
    if flags:
        return flags
    for directory in ("/opt/homebrew/opt/libpng/lib", "/opt/homebrew/lib", "/usr/local/lib"):
        for name in ("png16", "png"):
            if any((Path(directory) / f"lib{name}.{ext}").is_file() for ext in ("dylib", "a")):
                return [f"-L{directory}", f"-l{name}"]
    return ["-lpng"]


def get_render_link_args(ui: Path) -> list[str]:
    # The static shell shares sys_pal.c with kova_terminal_pal.
    libs = [str(lib_path("kova_terminal_pal"))]
    if IS_WIN:
        libs.extend([str(lib_path("kova_terminal_render_pal")),
                     str(sdk_file(ui, "lib/kova_window_shell.lib")), *WIN_RENDER_LIBS,
                     "/OPT:REF", "/OPT:ICF"])
    else:
        # The static UI archive includes the renderer, Unicode and scene objects.
        if IS_MAC:
            libs.extend([str(sdk_file(ui, "lib/libkova_ui_host_macos.a")),
                         str(sdk_file(ui, "lib/libkova_apple_common.a"))])
        else:
            libs.append(str(sdk_file(ui, "lib/libkova_ui_host_gtk4.a")))
        libs.append(str(sdk_file(ui, "lib/libkova_ui.a")))
        if IS_MAC:
            # Kova passes these options directly to ld64.lld.
            libs.extend(["-lc++", *macos_png_link_args(), "-lz", "-lm", "-no_fixup_chains"])
            for fw in MACOS_FRAMEWORKS:
                libs.extend(["-framework", fw])
        else:
            pal_sys = desktop_sdk(ui) / "lib" / "libkova_pal_sys.a"
            if pal_sys.is_file():
                libs.append(str(pal_sys))
            libs.extend(["-lstdc++", "-lpthread", "-ldl", "-lutil", "-lm"])
            libs.extend(pkg_config_flags(["--libs", "gtk4", "pangocairo", "libpng", "zlib"]))
            libs.extend(pkg_config_flags(["--libs", "harfbuzz"], required=False) or ["-lharfbuzz"])
            libs.extend(pkg_config_flags(["--libs", "libwebp"], required=False))
    return [f"--link-lib={lib}" for lib in libs]


def build_all_pal(kova_ui_dir: Path, kova_bin: str, obs: str) -> None:
    env = load_msvc_env() if IS_WIN else dict(os.environ)
    ensure_kova_ui_links(kova_ui_dir)
    OBJ_DIR.mkdir(parents=True, exist_ok=True)
    LIB_DIR.mkdir(parents=True, exist_ok=True)
    BIN_DIR.mkdir(parents=True, exist_ok=True)

    root_inc = ROOT / "include"
    ui_inc = kova_ui_dir / "include"
    ui_pal = kova_ui_dir / "src" / "pal"

    pal_c_flags = ["-D_GNU_SOURCE", "-U_FORTIFY_SOURCE", "-D_FORTIFY_SOURCE=0"] if IS_LINUX else []
    pal_lib = build_static_lib(
        "kova_terminal_pal",
        [
            ROOT / "src" / "pal" / "pty_pal_posix.c",
            ROOT / "src" / "pal" / "pty_pal_win32.c",
            ROOT / "src" / "pal" / "ssh_askpass_pal.c",
            ROOT / "src" / "pal" / "mux_ipc_pal.c",
            ROOT / "src" / "pal" / "terminal_env_pal.c",
            ROOT / "src" / "pal" / "inline_jpeg.c",
            ui_pal / "sys_pal.c",
        ],
        [root_inc, ui_inc],
        [],
        pal_c_flags,
        [],
        env,
    )

    if IS_WIN:
        build_static_lib(
            "kova_terminal_render_pal",
            [
                ui_pal / "render_pal.cpp",
                ui_pal / "text_pal_dwrite.cpp",
                ui_pal / "native_host_contract.cpp",
            ],
            [root_inc, ui_inc, ui_pal],
            ["KOVA_UI_HAS_WEBP=0", "KOVA_UI_CANVAS_D2D=1"],
            [],
            [],
            env,
        )

    build_static_lib(
        "kova_terminal_ui_sys_pal",
        [ui_pal / "sys_pal.c", ui_pal / "native_host_contract.cpp"],
        [ui_inc],
        [],
        pal_c_flags,
        [],
        env,
    )

    build_static_lib(
        "kova_terminal_echo_pal",
        [ROOT / "src" / "pal" / "terminal_echo_pal.c"],
        [root_inc],
        [],
        [],
        [],
        env,
    )

    build_static_lib(
        "kova_terminal_ssh_e01_shim",
        [ROOT / "tests" / "ssh" / "ssh_e01_cb_shim.c"],
        [root_inc],
        [],
        [],
        [],
        env,
    )

    build_static_lib(
        "kova_terminal_ssh_e01_stubs",
        [ROOT / "tests" / "shims" / "terminal_ssh_e01_stubs.c"],
        [],
        [],
        [],
        [],
        env,
    )

    build_static_lib(
        "kova_terminal_mux_test_stubs",
        [ROOT / "tests" / "shims" / "terminal_mux_test_stubs.c"],
        [],
        [],
        [],
        [],
        env,
    )

    # Pure-C standalone SSH askpass helper binary.
    askpass_src = ROOT / "src" / "pal" / "ssh_askpass_helper_main.c"
    askpass_obj = OBJ_DIR / "kova_ssh_askpass" / f"ssh_askpass_helper_main{OBJ_EXT}"
    askpass_bin = BIN_DIR / f"kova-ssh-askpass{EXE_EXT}"
    header_mt = collect_header_mtime([root_inc, ui_inc])
    compile_obj(askpass_src, askpass_obj, [root_inc, ui_inc], [], [], [], env, header_mt)
    if needs_rebuild(askpass_bin, [askpass_obj, pal_lib]):
        if IS_WIN:
            link_exe = shutil.which("link", path=env.get("PATH")) or "link.exe"
            run(
                [
                    link_exe,
                    "/nologo",
                    f"/OUT:{askpass_bin}",
                    str(askpass_obj),
                    str(pal_lib),
                    "ws2_32.lib",
                    "advapi32.lib",
                    "kernel32.lib",
                    "user32.lib",
                ],
                env=env,
            )
        else:
            cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc") or "cc"
            link_flags = ["-pthread"]
            if IS_LINUX:
                link_flags.extend(["-lutil", "-lrt"])
            run([cc, "-O2", "-o", str(askpass_bin), str(askpass_obj), str(pal_lib), *link_flags], env=env)


def build_kova_mux(kova_ui_dir: Path, kova_bin: str, obs: str) -> None:
    env = load_msvc_env() if IS_WIN else dict(os.environ)
    ensure_kova_ui_links(kova_ui_dir)
    pal_lib = lib_path("kova_terminal_pal")
    if not pal_lib.is_file():
        build_all_pal(kova_ui_dir, kova_bin, obs)

    mux_obj = OBJ_DIR / f"kova_terminal_mux_app{OBJ_EXT}"
    entry_src = ROOT / "cmd" / "kova_terminal_mux" / "entry_pal.c"
    entry_obj = OBJ_DIR / "kova_terminal_mux" / f"entry_pal{OBJ_EXT}"
    mux_bin = BIN_DIR / f"kova-terminal-mux{EXE_EXT}"

    kova_sources = [ROOT / "cmd" / "kova_terminal_mux" / "main.kova"]
    kova_sources.extend((ROOT / "x" / "terminal").rglob("*.kova"))

    if needs_rebuild(mux_obj, [*kova_sources, pal_lib]):
        kova_env = dict(env)
        kova_env.setdefault("KOVA_CGU_ARENA_MIB", "1024")
        kova_env["KOVA_CACHE_DIR"] = str(OUT_DIR / ".kova-cache-mux")
        run(
            [
                kova_bin,
                "build",
                str(ROOT / "cmd" / "kova_terminal_mux" / "main.kova"),
                "--emit-obj",
                "--export-only",
                "--release",
                f"--obs={obs}",
                f"--link-lib={pal_lib}",
                "-o",
                str(mux_obj),
            ],
            env=kova_env,
        )

    compile_obj(entry_src, entry_obj, [], [], [], [], env, 0.0)

    res = subprocess.run(
        [kova_bin, "print-link-args", "--emit-obj-runtime", "--json"],
        capture_output=True,
        text=True,
        check=False,
        cwd=str(ROOT),
    )
    if res.returncode != 0:
        raise RuntimeError(f"kova print-link-args failed: {res.stderr.strip()}")
    runtime_args: list[str] = json.loads(res.stdout)["args"]

    BIN_DIR.mkdir(parents=True, exist_ok=True)
    if IS_WIN:
        link_exe = shutil.which("link", path=env.get("PATH")) or "link.exe"
        run(
            [
                link_exe,
                "/nologo",
                f"/OUT:{mux_bin}",
                str(entry_obj),
                str(mux_obj),
                str(pal_lib),
                *runtime_args,
            ],
            env=env,
        )
    else:
        cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc") or "cc"
        os_libs = ["-pthread"]
        if IS_LINUX:
            os_libs.extend(["-lutil", "-lrt"])
        elif IS_MAC:
            # Kova objects can contain unaligned pointers. Here clang drives ld.
            os_libs.append("-Wl,-no_fixup_chains")
            if shutil.which("ld64.lld"):
                # Match Kova's linker and avoid clang's implicit /usr/local/lib.
                sdk = env.get("SDKROOT") or subprocess.check_output(
                    ["xcrun", "--show-sdk-path"], text=True
                ).strip()
                os_libs.extend(["-fuse-ld=lld", "-isysroot", sdk])
        run(
            [cc, "-O2", "-o", str(mux_bin), str(entry_obj), str(mux_obj), str(pal_lib), *runtime_args, *os_libs],
            env=env,
        )


def build_kova_render(kova_ui_dir: Path, kova_bin: str, src_rel: str, out_rel: str, obs: str) -> None:
    env = load_msvc_env() if IS_WIN else dict(os.environ)
    ensure_kova_ui_links(kova_ui_dir)
    if (IS_WIN and not lib_path("kova_terminal_render_pal").is_file()) or not lib_path("kova_terminal_pal").is_file():
        build_all_pal(kova_ui_dir, kova_bin, obs)
    out_path = Path(out_rel) if Path(out_rel).is_absolute() else (ROOT / out_rel)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    link_args = get_render_link_args(kova_ui_dir)
    env.setdefault("KOVA_CGU_MODE", "consistent-hash")
    env.setdefault("KOVA_CGU_COUNT", "32")
    env.setdefault("KOVA_CGU_ARENA_MIB", "512")
    env["KOVA_CACHE_DIR"] = str(OUT_DIR / f".kova-cache-{out_path.stem}")
    run(
        [
            kova_bin,
            "build",
            str(ROOT / src_rel),
            "--release",
            f"--obs={obs}",
            *link_args,
            "-o",
            str(out_path),
        ],
        env=env,
    )


def build_kova_cli(kova_ui_dir: Path, kova_bin: str, src_rel: str, out_rel: str, obs: str) -> None:
    env = load_msvc_env() if IS_WIN else dict(os.environ)
    ensure_kova_ui_links(kova_ui_dir)
    if not lib_path("kova_terminal_echo_pal").is_file() or not lib_path("kova_terminal_ui_sys_pal").is_file():
        build_all_pal(kova_ui_dir, kova_bin, obs)
    out_path = Path(out_rel) if Path(out_rel).is_absolute() else (ROOT / out_rel)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    env.setdefault("KOVA_CGU_ARENA_MIB", "1024")
    env["KOVA_CACHE_DIR"] = str(OUT_DIR / f".kova-cache-{out_path.stem}")
    run(
        [
            kova_bin,
            "build",
            str(ROOT / src_rel),
            "--release",
            f"--obs={obs}",
            f"--link-lib={lib_path('kova_terminal_echo_pal')}",
            f"--link-lib={lib_path('kova_terminal_ui_sys_pal')}",
            *(["--link-lib=-lc++"] if IS_MAC else (["--link-lib=-lstdc++"] if IS_LINUX else [])),
            "-o",
            str(out_path),
        ],
        env=env,
    )


def main() -> int:
    parser = argparse.ArgumentParser(description="Native PAL & helper build driver for kova-terminal")
    parser.add_argument("--obs", choices=["lite", "off"], default="lite", help="Kova observability mode")
    parser.add_argument("--pal", action="store_true", help="Build native PAL static libs and kova-ssh-askpass")
    parser.add_argument("--build-kova-mux", action="store_true", help="Build kova-terminal-mux")
    parser.add_argument(
        "--build-kova-render",
        nargs=2,
        metavar=("SRC", "OUT"),
        help="Build a Kova executable with platform render PAL link flags",
    )
    parser.add_argument(
        "--build-kova-cli",
        nargs=2,
        metavar=("SRC", "OUT"),
        help="Build a Kova CLI executable with echo + ui_sys PAL link flags",
    )
    parser.add_argument(
        "--build-all",
        action="store_true",
        help="Build PAL libs and all Kova Terminal executables sequentially",
    )
    parser.add_argument(
        "--print-render-link-args",
        action="store_true",
        help="Print --link-lib=... arguments for render PAL (one per line)",
    )
    args = parser.parse_args()

    kova_ui_dir = find_kova_ui_dir()

    if args.print_render_link_args:
        for arg in get_render_link_args(kova_ui_dir):
            print(arg)
        return 0

    kova_bin = find_kova_bin()

    if args.build_all:
        build_all_pal(kova_ui_dir, kova_bin, args.obs)
        build_kova_cli(kova_ui_dir, kova_bin, "cmd/kova_terminal/main.kova", str(BIN_DIR / f"kova-terminal{EXE_EXT}"), args.obs)
        build_kova_render(kova_ui_dir, kova_bin, "cmd/kova_terminal/desktop_main.kova", str(BIN_DIR / f"kova-terminal-desktop{EXE_EXT}"), args.obs)
        build_kova_render(kova_ui_dir, kova_bin, "tests/bench_terminal_v2_perf.kova", str(BIN_DIR / f"kova-terminal-perf-bench{EXE_EXT}"), args.obs)
        build_kova_cli(kova_ui_dir, kova_bin, "cmd/kova_terminal_report/main.kova", str(BIN_DIR / f"kova-terminal-visual-report{EXE_EXT}"), args.obs)
        build_kova_mux(kova_ui_dir, kova_bin, args.obs)
    elif args.build_kova_mux:
        build_kova_mux(kova_ui_dir, kova_bin, args.obs)
    elif args.build_kova_render:
        build_kova_render(kova_ui_dir, kova_bin, args.build_kova_render[0], args.build_kova_render[1], args.obs)
    elif args.build_kova_cli:
        build_kova_cli(kova_ui_dir, kova_bin, args.build_kova_cli[0], args.build_kova_cli[1], args.obs)
    else:
        build_all_pal(kova_ui_dir, kova_bin, args.obs)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"build_native_pal.py error: {exc}", file=sys.stderr)
        raise SystemExit(1)
