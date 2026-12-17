#!/usr/bin/env python3
"""Verify the JNI exports of a packaged native classifier JAR."""

import argparse
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import tempfile
import zipfile


ROOT = Path(__file__).resolve().parents[1]
LIBRARIES = {"libopenzl_jni.so", "libopenzl_jni.dylib", "openzl_jni.dll"}
DECLARATION = re.compile(r"\bJNICALL\s+(Java_[A-Za-z0-9_]+)\s*\(")
NM_EXPORT = re.compile(r"^[0-9a-fA-F]+[ \t]+[A-Za-z][ \t]+_?(Java_[A-Za-z0-9_]+)[ \t]*$", re.MULTILINE)
# Newer GNU objdump includes the adjusted ordinal and RVA before the export name.
PE_EXPORT = re.compile(
    r"^[ \t]*\[[ \t]*\d+\][ \t]+"
    r"(?:\+base\[[ \t]*\d+\][ \t]+[0-9A-Fa-f]+[ \t]+)?"
    r"(Java_[A-Za-z0-9_]+)[ \t]*$",
    re.MULTILINE,
)


def declarations(headers):
    symbols = set()
    for header in sorted(headers):
        declarations_in_file = DECLARATION.findall(header.read_text(encoding="utf-8"))
        for symbol in declarations_in_file:
            if symbol in symbols:
                raise ValueError(f"Duplicate JNI declaration {symbol} in {header}")
            symbols.add(symbol)
    if not symbols:
        raise ValueError("No JNI declarations found")
    return symbols


def exported_symbols(library):
    if library.suffix == ".dll":
        command = ["objdump", "-p"]
        pattern = PE_EXPORT
    elif library.suffix == ".dylib":
        command = ["nm", "-gU"]
        pattern = NM_EXPORT
    else:
        command = ["nm", "-D", "--defined-only", "--extern-only"]
        pattern = NM_EXPORT
    output = subprocess.check_output([*command, str(library)], text=True, errors="replace")
    return set(pattern.findall(output))


def verify(native_jar):
    active = declarations((ROOT / "JNI" / "generated").glob("*.h"))
    legacy = declarations([ROOT / "JNI" / "OpenZLLegacyJni.h"])
    if active & legacy:
        raise ValueError("JNI declarations appear in both generated and legacy headers")

    with zipfile.ZipFile(native_jar) as archive, tempfile.TemporaryDirectory(prefix="openzl-jni-exports-") as temp:
        libraries = [
            member for member in archive.namelist()
            if len(PurePosixPath(member).parts) == 3
            and member.startswith("lib/")
            and PurePosixPath(member).name in LIBRARIES
        ]
        if len(libraries) != 1:
            raise ValueError(f"Expected one OpenZL native library in {native_jar}, found {libraries}")
        library = Path(temp) / PurePosixPath(libraries[0]).name
        with archive.open(libraries[0]) as source, library.open("wb") as target:
            shutil.copyfileobj(source, target)
        actual = exported_symbols(library)

    expected = active | legacy
    failures = [f"Missing JNI export {symbol}" for symbol in sorted(expected - actual)]
    failures += [f"Undeclared JNI export {symbol}" for symbol in sorted(actual - expected)]
    if failures:
        raise ValueError("\n".join(failures))
    print(f"{native_jar.name} exports all {len(active)} current and {len(legacy)} legacy JNI symbols")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native-jar", type=Path, required=True)
    args = parser.parse_args()
    try:
        verify(args.native_jar)
    except (OSError, ValueError, subprocess.CalledProcessError, zipfile.BadZipFile) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
