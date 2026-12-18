import os
from pathlib import Path
import subprocess
import tempfile
import unittest


class ExplicitCacheTest(unittest.TestCase):
    def test_idle_limits_and_active_lease(self):
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory() as directory:
            executable = Path(directory) / "cache-test"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-I", str(root),
                            str(Path(__file__).with_name("explicit_cache_test.cpp")),
                            "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)
