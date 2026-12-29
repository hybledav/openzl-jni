import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


class NativeValidationBatchTest(unittest.TestCase):
    def test_validation_scheduler_and_failure_guards(self):
        compiler = os.environ.get("CXX", "c++")
        if not shutil.which(compiler):
            self.skipTest("A C++ compiler is needed for the native validation test")
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory(prefix="openzl-validation-test-") as temp:
            executable = Path(temp) / "validation-test"
            subprocess.run([compiler, "-std=c++17", "-I", str(root / "JNI"),
                            str(root / "scripts/validation/NativeValidationBatchTest.cpp"),
                            "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
