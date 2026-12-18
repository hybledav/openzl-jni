import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


class ExplicitCompressorCacheTest(unittest.TestCase):
    def test_native_cache_limits_and_leases(self):
        compiler = os.environ.get("CXX", "c++")
        if not shutil.which(compiler):
            self.skipTest("A C++ compiler is needed for the native cache test")
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory(prefix="openzl-cache-test-") as temp:
            executable = Path(temp) / "cache-test"
            subprocess.run([compiler, "-std=c++17", "-I", str(root / "JNI"),
                            str(root / "scripts/validation/ExplicitCompressorCacheTest.cpp"),
                            "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
