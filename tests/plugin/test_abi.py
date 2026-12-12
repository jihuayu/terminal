"""Compile and execute the public v1 example with no Kova SDK or desktop."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class PluginABI(unittest.TestCase):
    def test_documented_contract(self):
        doc = (ROOT / "docs/plugin-v1.md").read_text(encoding="utf-8")
        source = doc.split("```c\n", 1)[1].split("\n```", 1)[0]
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            (work / "consumer.c").write_text(source + "\n", encoding="utf-8")
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-pedantic",
                            "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "include"),
                            "consumer.c", "-o", "consumer"], cwd=work, check=True)
            subprocess.run([str(work / "consumer")], cwd=work, timeout=10, check=True)


if __name__ == "__main__":
    unittest.main()
