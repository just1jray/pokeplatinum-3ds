#!/usr/bin/env python3
"""Tests for tools/bootstrap.py (no network, no game files)."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bootstrap  # noqa: E402


class FetchSymlinkTests(unittest.TestCase):
    def test_symlink_dest_with_empty_git_stops_before_removing(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            real = tmp / "real"
            real.mkdir()
            (real / ".git").mkdir()
            dest = tmp / "upstream"
            dest.symlink_to(real)

            with self.assertRaises(SystemExit) as caught:
                bootstrap.fetch(dest, "file:///unused", "0123456789abcdef0123456789abcdef01234567")

            message = str(caught.exception)
            self.assertIn("symlink", message.lower())
            self.assertTrue(dest.is_symlink(), "symlink must still be there")
            self.assertTrue((real / ".git").is_dir(), "target must not be removed")


if __name__ == "__main__":
    unittest.main()
