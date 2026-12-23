#!/usr/bin/env python3
"""Tests for retry.py. Run with: python tools/test_retry.py"""

import sys
import tempfile
import unittest
from pathlib import Path

import retry

TIMEOUT_504 = "error: curl operation failed with response code 504."
WINDOWS_TIMEOUT = "While calling Windows API function WinHttpReceiveResponse got error 0x00002EE2:"


class RetryTest(unittest.TestCase):
    def tries(self, outputs, only_downloads, waits=(1, 2, 3)):
        """Runs a command whose n-th run prints outputs[n] and fails, and that then passes. How many
        times it ran, its exit code, and the waits."""
        with tempfile.TemporaryDirectory() as folder:
            count = Path(folder) / "count"
            script = (f"import pathlib, sys; f = pathlib.Path({str(count)!r}); "
                      "n = len(f.read_text()) if f.exists() else 0; f.write_text('x' * (n + 1)); "
                      f"o = {outputs!r}; print(o[n] if n < len(o) else 'done'); "
                      "sys.exit(3 if n < len(o) else 0)")
            waited = []
            code = retry.retry([sys.executable, "-c", script], only_downloads, waits, waited.append)
            return len(count.read_text()), code, waited

    def test_passes_at_once(self):
        self.assertEqual(self.tries([], False), (1, 0, []))

    def test_a_command_that_only_downloads_runs_again_after_any_failure(self):
        self.assertEqual(self.tries(["?", "?"], False), (3, 0, [1, 2]))

    def test_gives_up_with_the_commands_own_code(self):
        self.assertEqual(self.tries(["?"] * 9, False), (4, 3, [1, 2, 3]))

    def test_another_kind_of_failure_is_not_tried_again(self):
        self.assertEqual(self.tries(["error C2065: undeclared identifier"], True), (1, 3, []))

    def test_failed_downloads_that_runs_really_had(self):
        for output in (TIMEOUT_504, WINDOWS_TIMEOUT):
            self.assertEqual(self.tries([output], True), (2, 0, [1]), output)

    def test_a_file_that_is_not_the_one_expected_is_not_tried_again(self):
        output = "error: download from https://a.test/b had an unexpected hash\n" + TIMEOUT_504
        for only_downloads in (True, False):
            self.assertEqual(self.tries([output], only_downloads), (1, 3, []))

    def test_a_command_that_does_not_exist(self):
        self.assertEqual(retry.main(["--", "dream-no-such-command"]), 127)


if __name__ == "__main__":
    unittest.main()
