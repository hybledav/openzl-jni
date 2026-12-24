import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from build_identity import build_id


class BuildIdentityTest(unittest.TestCase):
    def test_identity_tracks_sources_but_not_test_or_staged_native_outputs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            java = root / "JNI/openzl-jni/src/main/java/io/github/hybledav/Test.java"
            java.parent.mkdir(parents=True)
            java.write_bytes(b"first\nsecond\n")
            original = build_id(root)
            java.write_bytes(b"first\r\nsecond\r\n")
            self.assertEqual(original, build_id(root))
            binary = root / "JNI/openzl-jni/src/main/resources/lib/linux_amd64/libopenzl_jni.so"
            binary.parent.mkdir(parents=True)
            binary.write_bytes(b"old library")
            self.assertEqual(original, build_id(root))
            for suffix in ("c", "cpp"):
                native = root / f"JNI/OpenZL.{suffix}"
                native.write_bytes(b"a\n")
                self.assertNotEqual(original, build_id(root))
                native.unlink()
            java.write_bytes(b"different\n")
            self.assertNotEqual(original, build_id(root))


if __name__ == "__main__":
    unittest.main()
