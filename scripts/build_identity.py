#!/usr/bin/env python3
"""Generate matching Java and native identifiers from binding source contents."""

import argparse
import hashlib
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
PATTERNS = (
    "CMakeLists.txt",
    "cmake/*.cmake",
    "cmake/release-version.txt",
    "JNI/*.c",
    "JNI/*.cpp",
    "JNI/*.h",
    "JNI/compressor/**/*",
    "JNI/generated/*.h",
    "JNI/protobuf/**/*",
    "JNI/openzl-jni/src/main/java/**/*.java",
    "scripts/build_identity.py",
)


def build_id(root):
    paths = {path for pattern in PATTERNS for path in root.glob(pattern) if path.is_file()}
    digest = hashlib.sha256()
    for path in sorted(paths, key=lambda source: source.relative_to(root).as_posix()):
        name = path.relative_to(root).as_posix().encode("utf-8")
        # Git may check out CRLF on Windows. The source identity must be portable.
        content = path.read_bytes().replace(b"\r\n", b"\n")
        for value in (name, content):
            digest.update(len(value).to_bytes(8, "big"))
            digest.update(value)
    return digest.hexdigest()


def write_if_changed(path, text):
    data = text.encode("ascii")
    if path.is_file() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    output = parser.add_mutually_exclusive_group(required=True)
    output.add_argument("--java", type=Path, help="Java generated-source directory")
    output.add_argument("--cpp", type=Path, help="C++ generated-header path")
    args = parser.parse_args()
    identity = build_id(ROOT)
    if args.java:
        write_if_changed(
            args.java / "io/github/hybledav/OpenZLBuildIdentity.java",
            "package io.github.hybledav;\n\n"
            "final class OpenZLBuildIdentity {\n"
            "    private OpenZLBuildIdentity() {}\n"
            f'    static final String ID = "{identity}";\n'
            "}\n",
        )
    else:
        write_if_changed(args.cpp, f'#pragma once\n#define OPENZL_JNI_BUILD_ID "{identity}"\n')


if __name__ == "__main__":
    main()
