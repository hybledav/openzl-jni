import json
from pathlib import Path
import sys
import tempfile
import unittest
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from release_payloads import LIBRARIES, tested_payload, verify_release_payloads


class ReleasePayloadTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.target = self.root / "target"
        self.target.mkdir()
        self.manifests = self.root / "artifacts"
        self.manifests.mkdir()
        self.version = "0.3.0-4"
        self.commit = "a" * 40
        self.run_id = "1234"
        self.base = self.target / f"openzl-jni-{self.version}.jar"
        self.write_jar(self.base)
        self.classifiers = {}
        for classifier, library in LIBRARIES.items():
            jar = self.target / f"openzl-jni-{self.version}-{classifier}.jar"
            self.write_jar(jar, classifier, library)
            self.classifiers[classifier] = jar
            directory = self.manifests / f"openzl-jni-central-{classifier}"
            directory.mkdir()
            (directory / "tested-payload.json").write_text(json.dumps(tested_payload(
                self.base, jar, classifier, self.version, self.commit, self.run_id)))

    def write_jar(self, path, classifier=None, library=None, class_bytes=b"compiled", native_bytes=b"native"):
        with ZipFile(path, "w") as archive:
            archive.writestr("io/github/hybledav/Compressor.class", class_bytes)
            archive.writestr("META-INF/MANIFEST.MF", b"reassembled metadata")
            if classifier:
                archive.writestr(f"lib/{classifier}/{library}", native_bytes)
                archive.writestr(f"lib/{classifier}/license.txt", b"license")

    def verify(self, commit=None, run_id=None):
        verify_release_payloads(self.target, self.manifests, self.version,
                                commit or self.commit, run_id or self.run_id)

    def test_exact_payloads_pass(self):
        self.verify()

    def test_changed_native_payload_fails(self):
        classifier = "linux_amd64"
        self.write_jar(self.classifiers[classifier], classifier, LIBRARIES[classifier], native_bytes=b"changed")
        with self.assertRaisesRegex(ValueError, "differs from the tested platform JAR"):
            self.verify()

    def test_changed_class_fails_even_when_all_final_jars_match_each_other(self):
        self.write_jar(self.base, class_bytes=b"changed")
        for classifier, jar in self.classifiers.items():
            self.write_jar(jar, classifier, LIBRARIES[classifier], class_bytes=b"changed")
        with self.assertRaisesRegex(ValueError, "differs from the tested platform JAR"):
            self.verify()

    def test_wrong_workflow_identity_fails(self):
        with self.assertRaisesRegex(ValueError, "differs from the tested platform JAR"):
            self.verify(run_id="5678")
        with self.assertRaisesRegex(ValueError, "differs from the tested platform JAR"):
            self.verify(commit="b" * 40)

    def test_classifier_cannot_include_different_platform(self):
        classifier = "linux_amd64"
        with ZipFile(self.classifiers[classifier], "a") as archive:
            archive.writestr("lib/windows_amd64/openzl_jni.dll", b"unexpected")
        with self.assertRaisesRegex(ValueError, "Incorrect native resource layout"):
            self.verify()

    def test_record_rejects_mismatched_classes(self):
        classifier = "linux_amd64"
        self.write_jar(self.classifiers[classifier], classifier, LIBRARIES[classifier], class_bytes=b"changed")
        with self.assertRaisesRegex(ValueError, "Java classes differ"):
            tested_payload(self.base, self.classifiers[classifier], classifier, self.version, self.commit, self.run_id)


if __name__ == "__main__":
    unittest.main()
