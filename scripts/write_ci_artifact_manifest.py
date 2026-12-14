"""Record which tested JNI artifacts were built by this workflow run."""

import hashlib
import json
import os
from pathlib import Path


def main():
    directory = Path("JNI/openzl-jni/target")
    version = os.environ["ARTIFACT_VERSION"]
    classifier = os.environ["CLASSIFIER"]
    stem = f"openzl-jni-{version}"
    files = {}
    for filename in (f"{stem}.pom", f"{stem}.jar", f"{stem}-{classifier}.jar"):
        files[filename] = hashlib.sha256((directory / filename).read_bytes()).hexdigest()
    manifest = {
        "commit": os.environ["GITHUB_SHA"],
        "run_id": os.environ["GITHUB_RUN_ID"],
        "version": version,
        "classifier": classifier,
        "files": files,
    }
    (directory / "jni-ci.json").write_text(json.dumps(manifest, indent=2) + "\n")


if __name__ == "__main__":
    main()
