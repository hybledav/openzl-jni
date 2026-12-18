#!/usr/bin/env python3
"""Exercise OpenZL 0.2.0/0.3.0 frame exchange using isolated JVMs and release JARs."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory


JNI_DIAGNOSTIC = re.compile(r"WARNING in native method|Warning: Calling other JNI|FATAL ERROR")


def run_probe(command, release, operation, *, timeout=120):
    """Keep old-JVM diagnostics visible while rejecting current-JVM diagnostics."""
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, errors="replace", timeout=timeout)
    print(f"--- {release} {operation} ---", flush=True)
    print(result.stdout, end="" if result.stdout.endswith("\n") else "\n", flush=True)
    count = len(JNI_DIAGNOSTIC.findall(result.stdout))
    print(f"JNI diagnostics: implementation={release} operation={operation} count={count}", flush=True)
    result.check_returncode()
    if release == "current" and count:
        raise RuntimeError(f"Current implementation emitted JNI diagnostics during {operation}")
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for release in ("previous", "current"):
        parser.add_argument(f"--{release}-base", type=Path, required=True)
        parser.add_argument(f"--{release}-native", type=Path, required=True)
    parser.add_argument("--protobuf-runtime", type=Path, required=True)
    args = vars(parser.parse_args())
    for jar in args.values():
        if not jar.is_file():
            parser.error(f"Missing release JAR: {jar}")
    probe = Path(__file__).resolve().parent / "compatibility/FrameCompatibility.java"
    baseline = json.loads(probe.with_name("baseline.json").read_text())
    for kind in ("previous_base", "previous_native"):
        checksum = hashlib.sha256()
        with args[kind].open("rb") as source:
            for block in iter(lambda: source.read(1024 * 1024), b""):
                checksum.update(block)
        if checksum.hexdigest() != baseline[kind + "_sha256"]:
            parser.error(f"{kind} does not match published Maven {baseline['maven_version']}; download a fresh baseline")
    print(f"Verified the published {baseline['maven_version']} baseline JAR checksums", flush=True)
    with TemporaryDirectory(prefix="openzl-frames-") as temporary:
        def run(release, operation, directory, source=probe):
            jars = [args[f"{release}_{kind}"] for kind in ("base", "native")] + [args["protobuf_runtime"]]
            classpath = os.pathsep.join(str(jar.resolve()) for jar in jars)
            return run_probe(["java", "-Xcheck:jni", "-cp", classpath, str(source), operation,
                              str(Path(temporary) / directory), release], release, operation)

        training_probe = probe.with_name("TrainingCompatibility.java")
        previous_warnings = run("previous", "write", "old")
        run("current", "read", "old")
        run("current", "read-old", "old", training_probe)
        run("current", "write", "new")
        run("current", "write", "new", training_probe)
        run("current", "read", "new", training_probe)
        previous_warnings += run("previous", "read", "new")
    print(f"Published baseline {baseline['maven_version']} JNI diagnostics: {previous_warnings}")
    print("Both releases exchanged format-24 frames; the previous release rejected format 27")


if __name__ == "__main__":
    main()
