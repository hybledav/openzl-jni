#!/usr/bin/env python3
"""Bind assembled release JAR payloads to the stripped JARs tested on each platform."""

import argparse
import hashlib
import json
import os
from pathlib import Path
from zipfile import ZipFile


LIBRARIES = {
    "linux_amd64": "libopenzl_jni.so",
    "macos_arm64": "libopenzl_jni.dylib",
    "windows_amd64": "openzl_jni.dll",
}


def entry_digest(archive, name):
    checksum = hashlib.sha256()
    with archive.open(name) as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            checksum.update(block)
    return checksum.hexdigest()


def jar_payload(path, classifier=None):
    with ZipFile(path) as archive:
        names = archive.namelist()
        if len(names) != len(set(names)):
            raise ValueError(f"Duplicate entries in {path}")
        classes = {name: entry_digest(archive, name) for name in sorted(names)
                   if name.endswith(".class")}
        if not classes:
            raise ValueError(f"No Java classes in {path}")
        resources = {name: entry_digest(archive, name) for name in sorted(names)
                     if name.startswith("lib/") and not name.endswith("/")}
        if classifier is None:
            if resources:
                raise ValueError(f"Unexpected native resources in {path}")
        else:
            prefix = f"lib/{classifier}/"
            if (prefix + LIBRARIES[classifier] not in resources
                    or any(not name.startswith(prefix) for name in resources)):
                raise ValueError(f"Incorrect native resource layout in {path}")
        return classes, resources


def tested_payload(base_jar, classifier_jar, classifier, version, commit, run_id):
    base_classes, _ = jar_payload(base_jar)
    classifier_classes, resources = jar_payload(classifier_jar, classifier)
    if base_classes != classifier_classes:
        raise ValueError(f"Java classes differ between base and {classifier} JARs")
    if not commit or not run_id:
        raise ValueError("A tested payload requires a commit and workflow run ID")
    return {"version": version, "commit": commit, "run_id": str(run_id),
            "classifier": classifier, "classes": base_classes, "resources": resources}


def verify_release_payloads(target, manifest_dir, version, commit, run_id):
    stem = f"openzl-jni-{version}"
    base = target / f"{stem}.jar"
    for classifier in LIBRARIES:
        path = manifest_dir / f"openzl-jni-central-{classifier}" / "tested-payload.json"
        recorded = json.loads(path.read_text())
        assembled = tested_payload(base, target / f"{stem}-{classifier}.jar",
                                   classifier, version, commit, run_id)
        if recorded != assembled:
            raise ValueError(f"Assembled {classifier} payload differs from the tested platform JAR")
        print(f"Assembled {classifier} Java classes and native resources match the tested JAR")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base-jar", type=Path, required=True)
    parser.add_argument("--classifier-jar", type=Path, required=True)
    parser.add_argument("--classifier", choices=LIBRARIES, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    manifest = tested_payload(args.base_jar, args.classifier_jar, args.classifier,
                              args.version, os.environ["GITHUB_SHA"], os.environ["GITHUB_RUN_ID"])
    args.output.write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"Recorded tested {args.classifier} payload in {args.output}")


if __name__ == "__main__":
    main()
