import contextlib
import io
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from check_frame_compatibility import run_probe


class FrameCompatibilityTest(unittest.TestCase):
    def run_with_output(self, release, output, exit_code=0):
        result = subprocess.CompletedProcess(["java"], exit_code, stdout=output)
        with patch("check_frame_compatibility.subprocess.run", return_value=result):
            with contextlib.redirect_stdout(io.StringIO()) as log:
                count = run_probe(["java"], release, "read")
        return count, log.getvalue()

    def test_baseline_diagnostics_remain_visible(self):
        warnings = "Warning: Calling other JNI functions in the scope of Get/ReleasePrimitiveArrayCritical\n"
        count, log = self.run_with_output("previous", warnings * 2)
        self.assertEqual(count, 2)
        self.assertIn(warnings, log)
        self.assertIn("implementation=previous operation=read count=2", log)

    def test_current_diagnostics_fail_successful_jvm(self):
        with self.assertRaisesRegex(RuntimeError, "Current implementation emitted JNI diagnostics"):
            self.run_with_output("current", "WARNING in native method: example\n")

    def test_failed_probe_propagates_exit_status(self):
        with self.assertRaises(subprocess.CalledProcessError):
            self.run_with_output("previous", "error\n", 1)

    def test_clean_current_passes(self):
        count, log = self.run_with_output("current", "correct frame\n")
        self.assertEqual(count, 0)
        self.assertIn("implementation=current operation=read count=0", log)


if __name__ == "__main__":
    unittest.main()
