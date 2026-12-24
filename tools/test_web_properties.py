"""Runs the website's random tests (tools/web_properties.mjs) in Node."""
import shutil
import subprocess
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


@unittest.skipUnless(shutil.which("node"), "needs Node")
class WebProperties(unittest.TestCase):
    def test_web_properties(self):
        result = subprocess.run(["node", str(HERE / "web_properties.mjs")],
                                capture_output=True, text=True, encoding="utf-8", timeout=300)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
