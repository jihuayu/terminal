"""End-to-end verification of `terrim.hosts` dynamic shared-library plugin & semantic root UI mounting (TERMINA-44)."""
import os
from pathlib import Path
import platform
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

SAMPLE_SSH_CONFIG = """
# Production & ML Fleet OpenSSH Config Fixture (TERMINA-44)
Host *
    ServerAliveInterval 30
    IdentityFile ~/.ssh/id_ed25519

Host prod-bastion
    HostName 10.24.0.10
    User ops
    Port 2222
    IdentityFile ~/.ssh/id_ed25519_prod
    ProxyCommand ssh -W %h:%p jump

Host gpu-train-01
    HostName 10.24.8.51
    User ml

Host *.corp.internal !bad.corp.internal
    User wildcard_ignored

Host -oProxyCommand=id
    HostName 127.0.0.1

Host edge-sg-core
    HostName sg-01.edge.internal
    User deploy
    Port 22

Match host 192.168.*
    User guest_match_ignored
"""


def shared_ext() -> str:
    sys_name = platform.system().lower()
    if "windows" in sys_name:
        return ".dll"
    if "darwin" in sys_name:
        return ".dylib"
    return ".so"


class SshHostListDynamicPluginTest(unittest.TestCase):
    def test_ssh_host_list_dynamic_plugin_and_semantic_root_ui(self):
        plugin_lib_env = os.environ.get("KOVA_SSH_HOSTS_PLUGIN_LIB", "/tmp/kova-bin/libterrim_ssh_hosts" + shared_ext())
        runner_env = os.environ.get("KOVA_SSH_HOSTS_TEST_BIN", "/tmp/kova-bin/test_ssh_host_list_plugin")
        plugin_lib = Path(plugin_lib_env)
        runner = Path(runner_env)
        self.assertTrue(plugin_lib.exists(), f"Missing compiled plugin shared library: {plugin_lib}")
        self.assertTrue(runner.exists(), f"Missing compiled test runner: {runner}")

        with tempfile.TemporaryDirectory() as tmp:
            cfg_path = Path(tmp) / "ssh_config"
            cfg_path.write_text(SAMPLE_SSH_CONFIG, encoding="utf-8")

            proc = subprocess.run(
                [
                    str(runner),
                    f"--plugin-lib={plugin_lib}",
                    f"--ssh-config={cfg_path}",
                ],
                cwd=ROOT,
                text=True,
                capture_output=True,
                timeout=30,
                check=True,
            )
            print(proc.stdout.strip())
            self.assertIn("TERMINA-44 METRICS:", proc.stdout)
            self.assertIn("PASS", proc.stdout)


if __name__ == "__main__":
    unittest.main()
