from pathlib import Path
import subprocess
import sys
import unittest


class DecoderBudgetTest(unittest.TestCase):
    def test_idle_decoder_capacity(self):
        build = Path(__file__).resolve().parents[2] / "cmake_build"
        if sys.platform != "linux" or not (build / "CMakeCache.txt").exists():
            self.skipTest("Requires a configured Linux JNI build")
        subprocess.run(["cmake", "--build", str(build), "--target", "decoder_budget_test"], check=True)
        subprocess.run([str(build / "decoder_budget_test")], check=True)


if __name__ == "__main__":
    unittest.main()
