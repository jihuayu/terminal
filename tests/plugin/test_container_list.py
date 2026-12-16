"""End-to-end verification of `terrim.containers` Pure-Kova C11 ABI v1 dynamic plugin & `x.ui.kit` workbench panel."""
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_OUT_DIR = Path(os.environ.get("TERRIM_CONTAINERS_BIN_DIR", "/dev/shm/tmp/plugin-containers-bin"))

SAMPLE_CONTAINERS_MANIFEST = """
# Production & Local Dev Container Discovery Fixture (`terrim.containers`)
docker|a1b2c3d4e5f6|terrim-dev|ghcr.io/kova-pl/dev:0.5|Up 2 hours|/workspace|/bin/bash
{"runtime":"podman","id":"f6e5d4c3b2a1","Names":["pod-cache"],"Image":"quay.io/podman/redis:7","State":"running","WorkingDir":"/data","Shell":"/bin/sh","remoteEnv":{"GITHUB_TOKEN":"ghp_SUPER_SECRET_LEAK_1"},"containerEnv":{"DOCKER_AUTH_CONFIG":"auth_secret_token_99"}}

# Malicious option-injection, metacharacter, traversal & credential entries (MUST be rejected!)
docker|bad001|--privileged|alpine:3|Up|/root|/bin/sh
docker|bad002|-v /:/host|alpine:3|Up|/root|/bin/sh
podman|-oProxyCommand=id|bad-opt|alpine:3|Up|/root|/bin/sh
docker|bad003|pwn-$(id)|alpine:3|Up|/app|/bin/sh
docker|bad004|web;id|alpine:3|Up|/app|/bin/sh
docker|bad005|bad-shell-box|alpine:3|Up|/app|/bin/sh -c id
docker|bad006|bad-workdir-box|alpine:3|Up|/workspace/../etc|/bin/sh
rkt|bad007|bad-runtime-box|alpine:3|Up|/app|/bin/sh
docker|bad008|cred-img|admin:registry_secret_pw@registry.internal/app:1|Up|/app|/bin/sh
"""

SAMPLE_DEVCONTAINER_JSON = """
{
  // DevContainer config with JSONC comments and secret env vars that MUST NOT leak
  "name": "kova-devcontainer",
  "image": "mcr.microsoft.com/devcontainers/base:ubuntu",
  "workspaceFolder": "/workspaces/terminal",
  "remoteEnv": {
    "OPENAI_API_KEY": "sk-SUPER_SECRET_LEAK_2"
  },
  "containerEnv": {
    "AWS_SECRET_ACCESS_KEY": "aws_SUPER_SECRET_LEAK_3"
  }
}
"""

SAMPLE_COMPOSE_YAML = """
services:
  compose-api:
    image: ghcr.io/kova-pl/api:latest
    working_dir: /srv/api
    env_file: .env
    environment:
      - POSTGRES_PASSWORD=pg_SUPER_SECRET_LEAK_4
  --bad-compose-svc:
    image: alpine:3
    working_dir: /tmp
"""

SAMPLE_DOTENV = "DOTENV_MASTER_SECRET=dotenv_SUPER_SECRET_LEAK_5\n"


def shared_ext() -> str:
    sys_name = platform.system().lower()
    if "windows" in sys_name:
        return ".dll"
    if "darwin" in sys_name:
        return ".dylib"
    return ".so"


def wait_for_available_ram_mb(min_mb: int = 3800, timeout_sec: int = 180) -> None:
    meminfo = Path("/proc/meminfo")
    if not meminfo.exists():
        return
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        for line in meminfo.read_text(encoding="utf-8").splitlines():
            if line.startswith("MemAvailable:"):
                avail_kb = int(line.split()[1])
                if avail_kb >= min_mb * 1024:
                    return
                break
        time.sleep(2.0)


def resolve_kova_compiler() -> str:
    if "KOVA_BIN" in os.environ and Path(os.environ["KOVA_BIN"]).exists():
        return os.environ["KOVA_BIN"]
    flock_wrapper = Path("/tmp/kova-bin/kova-flock")
    if flock_wrapper.exists():
        return str(flock_wrapper)
    found = shutil.which("kova")
    if found:
        return found
    raise RuntimeError("kova compiler not found (set KOVA_BIN or install /tmp/kova-bin/kova-flock)")


def resolve_kova_sdk_lib_dir(kova_bin: str) -> Path:
    if "KOVA_SDK_DIR" in os.environ:
        cand = Path(os.environ["KOVA_SDK_DIR"]) / "lib"
        if cand.exists():
            return cand
    wrapper = Path(kova_bin)
    if wrapper.name == "kova-flock" and wrapper.exists():
        for tok in wrapper.read_text(encoding="utf-8").split():
            if tok.endswith("/bin/kova") and Path(tok).exists():
                return Path(tok).resolve().parents[1] / "lib"
    return wrapper.resolve().parents[1] / "lib"


def ensure_desktop_sdk_symlinks() -> None:
    sdk_x = ROOT / "deps" / "kova-ui" / "kova-out" / "desktop-sdk" / "x"
    if not sdk_x.exists():
        return
    for pkg in ("app", "ui", "infra"):
        dst = ROOT / "x" / pkg
        src = sdk_x / pkg
        if src.exists() and not dst.exists():
            dst.symlink_to(src)


def ensure_plugin_and_runner_compiled() -> tuple[Path, Path]:
    ext = shared_ext()
    DEFAULT_OUT_DIR.mkdir(parents=True, exist_ok=True)
    plugin_lib = Path(os.environ.get("KOVA_CONTAINERS_PLUGIN_LIB", str(DEFAULT_OUT_DIR / f"libterrim_containers{ext}")))
    runner = Path(os.environ.get("KOVA_CONTAINERS_TEST_BIN", str(DEFAULT_OUT_DIR / "test_container_list_plugin")))

    plugin_src = ROOT / "plugins" / "terrim_containers" / "main.kova"
    panel_src = ROOT / "x" / "terminal" / "workbench" / "container_directory.kova"
    test_src = ROOT / "tests" / "plugin" / "test_container_list_plugin.kova"

    need_plugin = (not plugin_lib.exists()) or (plugin_src.stat().st_mtime > plugin_lib.stat().st_mtime)
    need_runner = (
        (not runner.exists())
        or (test_src.stat().st_mtime > runner.stat().st_mtime)
        or (panel_src.stat().st_mtime > runner.stat().st_mtime)
    )

    if need_plugin or need_runner:
        ensure_desktop_sdk_symlinks()
        kova_bin = resolve_kova_compiler()
        sdk_lib = resolve_kova_sdk_lib_dir(kova_bin)

        if need_plugin:
            wait_for_available_ram_mb(2000)
            obj_path = plugin_lib.with_suffix(".o")
            subprocess.run(
                [
                    kova_bin,
                    "build",
                    str(plugin_src),
                    "--emit-obj",
                    "--export-only",
                    "--release",
                    "-o",
                    str(obj_path),
                ],
                cwd=ROOT,
                check=True,
            )
            cc = os.environ.get("CC", "cc")
            link_cmd = [
                cc,
                "-shared",
                "-fPIC",
                str(obj_path),
                str(sdk_lib / "libkova_rt_core.a"),
                str(sdk_lib / "libkeel_rt.a"),
                str(sdk_lib / "libkeel_rt_obs_stub.a"),
            ]
            if platform.system().lower() == "linux":
                link_cmd.extend(["-Wl,--gc-sections", "-Wl,--exclude-libs,ALL", "-lpthread", "-ldl", "-lm"])
            link_cmd.extend(["-o", str(plugin_lib)])
            subprocess.run(link_cmd, cwd=ROOT, check=True)

        if need_runner:
            wait_for_available_ram_mb(3800)
            ui_objs = Path(os.environ.get("KOVA_UI_OBJS_DIR", "/dev/shm/tmp/ui-objs"))
            link_args = [
                f"--link-lib={ui_objs / 'libkova_host_abi.a'}",
                f"--link-lib={ui_objs / 'libkova_ui_pal.a'}",
                "--link-lib=-lpangocairo-1.0",
                "--link-lib=-lpangoft2-1.0",
                "--link-lib=-lpango-1.0",
                "--link-lib=-lgobject-2.0",
                "--link-lib=-lglib-2.0",
                "--link-lib=-lharfbuzz",
                "--link-lib=-lcairo",
                "--link-lib=-lpng16",
                "--link-lib=-lfontconfig",
                "--link-lib=-lfreetype",
                "--link-lib=-licui18n",
                "--link-lib=-licuuc",
                "--link-lib=-lstdc++",
                "--link-lib=-lutil",
                "--link-lib=-lrt",
                "--link-lib=-ldl",
                "--link-lib=-lpthread",
                "--link-lib=-lm",
            ]
            subprocess.run(
                [
                    kova_bin,
                    "build",
                    str(test_src),
                    "--system-libs",
                    *link_args,
                    "-o",
                    str(runner),
                ],
                cwd=ROOT,
                check=True,
            )

    return plugin_lib, runner


def stage_executable_if_noexec(src: Path, exec_dir: Path) -> Path:
    if str(src).startswith("/dev/shm/"):
        staged = exec_dir / src.name
        shutil.copy2(src, staged)
        staged.chmod(0o755)
        return staged
    return src


class ContainerListDynamicPluginTest(unittest.TestCase):
    def test_container_list_dynamic_plugin_and_semantic_workbench_ui(self):
        plugin_lib, runner = ensure_plugin_and_runner_compiled()
        self.assertTrue(plugin_lib.exists(), f"Missing compiled plugin shared library: {plugin_lib}")
        self.assertTrue(runner.exists(), f"Missing compiled test runner: {runner}")

        if platform.system().lower() == "linux" and shutil.which("nm"):
            nm_proc = subprocess.run(
                ["nm", "-D", "--defined-only", str(plugin_lib)],
                cwd=ROOT,
                text=True,
                capture_output=True,
                check=True,
            )
            exported_text = [
                line.split()[-1]
                for line in nm_proc.stdout.splitlines()
                if len(line.split()) >= 3 and line.split()[-2] == "T"
            ]
            self.assertEqual(
                exported_text,
                ["terrim_plugin_query"],
                f"Plugin shared library must export ONLY terrim_plugin_query, got: {nm_proc.stdout}",
            )

        exec_base = "/tmp" if Path("/tmp").exists() and os.environ.get("TMPDIR", "").startswith("/dev/shm") else None
        with tempfile.TemporaryDirectory(dir=exec_base) as tmp:
            tmp_dir = Path(tmp)
            exec_plugin_lib = stage_executable_if_noexec(plugin_lib, tmp_dir)
            exec_runner = stage_executable_if_noexec(runner, tmp_dir)

            manifest_path = tmp_dir / "containers_manifest.txt"
            devcontainer_path = tmp_dir / "devcontainer.json"
            compose_path = tmp_dir / "compose.yaml"
            dotenv_path = tmp_dir / ".env"

            manifest_path.write_text(SAMPLE_CONTAINERS_MANIFEST, encoding="utf-8")
            devcontainer_path.write_text(SAMPLE_DEVCONTAINER_JSON, encoding="utf-8")
            compose_path.write_text(SAMPLE_COMPOSE_YAML, encoding="utf-8")
            dotenv_path.write_text(SAMPLE_DOTENV, encoding="utf-8")

            # Also include `.env` in TERRIM_DEVCONTAINER_CONFIG_PATH to prove forbidden-secret-path rejection!
            combined_dev_cfg = f"{devcontainer_path}:{compose_path}:{dotenv_path}"

            proc = subprocess.run(
                [
                    str(exec_runner),
                    f"--plugin-lib={exec_plugin_lib}",
                    f"--manifest={manifest_path}",
                    f"--devcontainer={combined_dev_cfg}",
                ],
                cwd=ROOT,
                text=True,
                capture_output=True,
                timeout=30,
                check=True,
            )
            print(proc.stdout.strip())
            self.assertIn("TERRIM-CONTAINERS METRICS:", proc.stdout)
            self.assertIn("audit_errors=0", proc.stdout)
            self.assertIn("PASS", proc.stdout)
            self.assertNotIn("SUPER_SECRET_LEAK", proc.stdout)


if __name__ == "__main__":
    unittest.main()
