import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import toolchain as t


class PreflightTest(unittest.TestCase):
    def test_wrong_ui(self):
        with patch.object(t, "revision", return_value="deadbeef"):
            with self.assertRaisesRegex(ValueError, "UI revision"):
                t.preflight()

    def test_wrong_compiler(self):
        with patch.object(t, "revision", return_value="wrong"):
            with self.assertRaisesRegex(ValueError, "Kova source"):
                t.verify_source()

    def test_wrong_seed(self):
        with patch.object(t, "revision", side_effect=[t.LOCK["compiler"], t.LOCK["ui"]]), \
             patch.object(t, "digest", return_value="wrong"):
            with self.assertRaisesRegex(ValueError, "stage1_seed"):
                t.verify_source()

    def test_missing_desktop(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name in ("kova-terminal-mux", "kova-ssh-askpass", "kova_terminal_sdk_tests"):
                exe = Path(tmp) / (name + t.SUFFIX)
                exe.write_bytes(b"example")
                exe.chmod(0o755)
            with self.assertRaisesRegex(ValueError, "desktop"):
                t.artifacts(Path(tmp))

    def test_rejected_annotation(self):
        with tempfile.TemporaryDirectory() as tmp, \
             patch.object(t, "REPORT", Path(tmp) / "probe.json"), \
             patch.object(t, "revision", return_value=t.LOCK["ui"]), \
             patch.dict(os.environ, KOVA_BIN=__file__), \
             patch.object(t.subprocess, "check_output", return_value="bad compiler"), \
             patch.object(t.subprocess, "run") as run:
            run.return_value.returncode = 1
            with self.assertRaisesRegex(ValueError, "@io"):
                t.preflight(nightly=True)
            self.assertEqual(run.call_args.args[0][1], "check")


if __name__ == "__main__":
    unittest.main()
