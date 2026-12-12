"""Build the locked source SDK and verify the actual downstream toolchain."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
LOCK = json.loads((ROOT / "scripts/toolchain.lock.json").read_text())
SRC = ROOT / "deps/kova-compiler"
UI = ROOT / "deps/kova-ui"
SDK = ROOT / "deps/terminal-sdk"
REPORT = ROOT / "build/terminal-provenance.json"
WINDOWS = sys.platform == "win32"
SUFFIX = ".exe" if WINDOWS else ""
OS = {"win32": "windows", "darwin": "macos", "linux": "linux"}[sys.platform]
ARCH = platform.machine().lower().replace("amd64", "x86_64")
if OS == "linux" and ARCH == "arm64":
    ARCH = "aarch64"
TARGET = OS + "-" + ARCH


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(label, actual, expected):
    if actual != expected:
        raise ValueError(f"{label}: got {actual}, expected {expected}")


def revision(path):
    return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=path, text=True).strip()


def verify_source():
    require("Kova source", revision(SRC), LOCK["compiler"])
    require("UI revision", revision(UI), LOCK["ui"])
    for name, expected in LOCK["sha256"].items():
        require(name, digest(SRC / name), expected)


def bootstrap():
    verify_source()
    env = os.environ.copy()

    def run(*args):
        print("+", subprocess.list2cmdline(list(map(str, args))), flush=True)
        subprocess.run(args, check=True, cwd=SRC, env=env)

    # Keep cross-compiler settings out of the native application build.
    with tempfile.TemporaryDirectory() as tmp:
        env["GITHUB_ENV"] = tmp + "/env"
        env["GITHUB_PATH"] = tmp + "/path"
        fetch = [sys.executable, "scripts/fetch_toolchain_sdk.py", "--github-env", "--target", TARGET]
        if not WINDOWS:
            run(*fetch, "--host-tools")
        run(*fetch, "--dest", ROOT / "deps/compiler-tools")
        env.update(line.split("=", 1) for line in Path(env["GITHUB_ENV"]).read_text().splitlines())
        paths = Path(env["GITHUB_PATH"]).read_text().splitlines()
        env["PATH"] = os.pathsep.join(paths + [env["PATH"]])
    flags = ["-DKEEL_BOOTSTRAP_FROM_SEED=ON", "-DKOVA_PREBUILT_COMPILER=",
             "-DKEEL_PREBUILT_STAGE1_COMPILER=", "-DKEEL_CACHE_STAGE1_OBJECTS=OFF",
             "-DKOVA_STATIC_TOOLCHAIN=ON", "-DKEEL_SHARED_LLVM_BRIDGE=OFF",
             "-DLLVM_DIR=" + env["LLVM_ROOT"] + "/lib/cmake/llvm",
             "-DLLD_DIR=" + env["LLVM_ROOT"] + "/lib/cmake/lld"]
    if WINDOWS:
        preset = "windows-x64-release"
        # c553379 uses _O_BINARY but includes fcntl.h only on POSIX.
        # Apply the runtime C11 atomic setting to keel_seed_obs_uds too.
        flags.append("-DCMAKE_C_FLAGS_INIT=/FIfcntl.h /experimental:c11atomics")
        flags.extend(["-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl",
                      "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded",
                      "-DCMAKE_TOOLCHAIN_FILE=" + env["KEEL_VCPKG_TOOLCHAIN"],
                      "-DVCPKG_INSTALLED_DIR=" + env["VCPKG_INSTALLED_DIR"],
                      "-DVCPKG_TARGET_TRIPLET=x64-windows-static", "-DVCPKG_MANIFEST_MODE=OFF",
                      "-DCMAKE_FIND_PACKAGE_PREFER_CONFIG=ON", "-DKEEL_LLD_DRIVER_STATIC=OFF"])
    elif OS == "linux":
        preset = "linux-x64-release"
        run("bash", "scripts/ci_setup_musl_clang_runtime.sh", ARCH)
        flags.append("-DKOVA_MUSL_SYSROOT=" + env["KOVA_MUSL_SYSROOT"])
    else:
        preset = "macos-arm64-release"
        env["SDKROOT"] = subprocess.check_output(
            ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
        flags.append("-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0")
    build = "build/terminal-reference"
    run("cmake", "--preset", preset, "-B", build, *flags)
    run("cmake", "--build", build, "--parallel", "2")
    run("cmake", "--install", build, "--prefix", SDK)
    if WINDOWS:
        # MSVC find_library uses .lib for COFF even when installed with .a names.
        for lib in (SDK / "lib").glob("lib*.a"):
            (lib.parent / (lib.stem[3:] + ".lib")).write_bytes(lib.read_bytes())
    if os.environ.get("GITHUB_ENV"):
        with open(os.environ["GITHUB_ENV"], "a", encoding="utf8") as stream:
            print(f"KOVA_SDK_DIR={SDK}", file=stream)
            print(f"KOVA_BIN={SDK / 'bin' / ('kova' + SUFFIX)}", file=stream)
        with open(os.environ["GITHUB_PATH"], "a", encoding="utf8") as stream:
            print(SDK / "bin", file=stream)


def preflight(nightly=False):
    require("UI revision", revision(UI), LOCK["ui"])
    binary = Path(os.environ["KOVA_BIN"]) if nightly else SDK / "bin" / ("kova" + SUFFIX)
    if not nightly:
        verify_source()
        require("SDK binary", Path(os.environ.get("KOVA_BIN", binary)).resolve(), binary.resolve())
    version = subprocess.check_output([binary, "--version"], text=True).strip()
    report = {"terminal": revision(ROOT), "ui": revision(UI), "target": TARGET,
              "version": version, "compiler_sha256": digest(binary), "native_presentation": "unverified",
              "source": None if nightly else LOCK, "nightly_version": os.getenv("NIGHTLY_VERSION"),
              "nightly_archive_sha256": os.getenv("NIGHTLY_DIGEST"), "preflight": "pending"}
    REPORT.parent.mkdir(exist_ok=True)
    REPORT.write_text(json.dumps(report, indent=2))
    print(json.dumps(report, indent=2), flush=True)
    with tempfile.TemporaryDirectory() as tmp:
        probe = Path(tmp) / "main.kova"
        probe.write_text("package main\n\n@io\nfn main() { println(\"probe\") }\n")
        if subprocess.run([binary, "check", probe], cwd=tmp).returncode:
            raise ValueError(f"SDK preflight failed for @io ({version}). Check compiler and lock.")
    report["preflight"] = "passed"
    REPORT.write_text(json.dumps(report, indent=2))


def artifacts(directory):
    roles = {"desktop": "kova-terminal", "mux": "kova-terminal-mux",
             "askpass": "kova-ssh-askpass", "sdk_test": "kova_terminal_sdk_tests"}
    result = {}
    for role, name in roles.items():
        path = directory / (name + SUFFIX)
        if not path.is_file() or path.stat().st_size == 0 or not os.access(path, os.X_OK):
            raise ValueError(f"missing or invalid {role} executable: {path}")
        result[role] = {"path": path.name, "sha256": digest(path)}
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("step", choices=["pins", "bootstrap", "verify", "nightly", "report"])
    step = parser.parse_args().step
    if step == "pins":
        for key in ("ui", "compiler"):
            print(f"{key}={LOCK[key]}")
    elif step == "bootstrap":
        bootstrap()
    elif step == "report":
        data = json.loads(REPORT.read_text())
        require("preflight", data["preflight"], "passed")
        data["artifacts"] = artifacts(REPORT.parent)
        REPORT.write_text(json.dumps(data, indent=2))
        print(REPORT.read_text())
    else:
        preflight(step == "nightly")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"Terminal toolchain: {error}")
