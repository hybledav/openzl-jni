import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).with_name("build-native.sh")


class NativeBuildTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.repo = root / "repo"
        script_dir = self.repo / "JNI" / "scripts"
        script_dir.mkdir(parents=True)
        self.script = script_dir / SCRIPT.name
        shutil.copyfile(SCRIPT, self.script)
        self.library = self.repo / "JNI/openzl-jni/src/main/resources/lib/linux_amd64/libopenzl_jni.so"
        self.classes = self.repo / "custom build/classes"
        self.copied_library = self.classes / "lib/linux_amd64/libopenzl_jni.so"
        self.classifier_jar = self.repo / "custom build/openzl-jni-linux_amd64.jar"
        self.single_output = self.repo / "cmake_build/cli/libopenzl_jni.so"
        self.release_output = self.repo / "cmake_build/cli/Release/libopenzl_jni.so"

        self.tools = root / "bin"
        self.tools.mkdir()
        self.install_tool("uname", """#!/bin/sh
case "$1" in
    -s) echo Linux ;;
    -m) echo "$TEST_ARCH" ;;
    *) exit 2 ;;
esac
""")
        self.install_tool("cmake", """#!/usr/bin/env python3
import os
import sys
from pathlib import Path

args = sys.argv[1:]
mode = os.environ["TEST_BUILD_OUTPUT"]
build_dir = Path(os.environ["TEST_REPO"]) / "cmake_build"
if args[0] == "-S":
    assert args == ["-S", os.environ["TEST_REPO"], "-B", str(build_dir),
                    "-DCMAKE_BUILD_TYPE=Release", "-DOPENZL_JNI_EXPECTED_CLASSIFIER=linux_amd64"]
    sys.exit(12 if mode == "configure-error" else 0)
assert args == ["--build", str(build_dir), "--config", "Release", "--target", "openzl_jni"]
if mode in {"single", "release", "empty"}:
    directory = build_dir / "cli"
    if mode == "release":
        directory /= "Release"
    directory.mkdir(parents=True, exist_ok=True)
    (directory / "libopenzl_jni.so").write_bytes(b"" if mode == "empty" else b"fresh artifact")
""")

    def install_tool(self, name, contents):
        path = self.tools / name
        path.write_text(contents, encoding="utf-8")
        path.chmod(0o755)

    def run_build(self, mode, classifier="linux_amd64", architecture="x86_64"):
        environment = dict(os.environ)
        environment.update(PATH=f"{self.tools}{os.pathsep}{os.environ['PATH']}",
                           TEST_REPO=str(self.repo), TEST_BUILD_OUTPUT=mode, TEST_ARCH=architecture)
        return subprocess.run(["sh", self.script, classifier, self.classes, self.classifier_jar],
                              env=environment, capture_output=True, text=True, timeout=10)

    def seed_stale_files(self):
        for path in (self.library, self.copied_library, self.classifier_jar, self.single_output, self.release_output):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"stale artifact")

    def test_stages_fresh_native_output_for_single_and_multi_config_generators(self):
        for mode in ("single", "release"):
            with self.subTest(mode=mode):
                self.seed_stale_files()
                run = self.run_build(mode)
                self.assertEqual(0, run.returncode, run.stderr)
                self.assertEqual(b"fresh artifact", self.library.read_bytes())

    def test_failed_or_missing_native_build_clears_previous_staged_artifact(self):
        for mode in ("configure-error", "missing", "empty"):
            with self.subTest(mode=mode):
                self.seed_stale_files()
                run = self.run_build(mode)
                self.assertNotEqual(0, run.returncode)
                self.assertFalse(self.library.exists())
                self.assertFalse(self.copied_library.exists())
                self.assertFalse(self.classifier_jar.exists())
                if mode != "configure-error":
                    self.assertIn("without producing", run.stderr)

    def test_rejects_an_unsupported_classifier_or_host(self):
        bad_classifier = self.run_build("single", classifier="windows_amd64")
        self.assertNotEqual(0, bad_classifier.returncode)
        self.assertIn("Requested 'windows_amd64'", bad_classifier.stderr)
        bad_host = self.run_build("single", architecture="aarch64")
        self.assertNotEqual(0, bad_host.returncode)
        self.assertIn("requires a Linux x86-64 host", bad_host.stderr)
        self.assertFalse(self.single_output.exists())


if __name__ == "__main__":
    unittest.main()
