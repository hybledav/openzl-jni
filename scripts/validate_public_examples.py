#!/usr/bin/env python3
"""Compile (and optionally execute) the public guide's Java examples."""

import argparse
from html.parser import HTMLParser
import os
from pathlib import Path
import subprocess
import tempfile


class Examples(HTMLParser):
    def __init__(self):
        super().__init__()
        self.snippets = []
        self.parts = None

    def handle_starttag(self, tag, attrs):
        if tag == "code" and dict(attrs).get("class") == "language-java":
            self.parts = []

    def handle_data(self, data):
        if self.parts is not None:
            self.parts.append(data)

    def handle_endtag(self, tag):
        if tag == "code" and self.parts is not None:
            self.snippets.append("".join(self.parts))
            self.parts = None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--classpath", required=True, help="Published Java JAR, native classifier and Protobuf JAR(s)")
    parser.add_argument("--run", action="store_true", help="Run each example in its own JVM after compilation")
    parser.add_argument("--guide", type=Path, default=Path(__file__).resolve().parents[1] / "docs/index.html")
    args = parser.parse_args()

    examples = Examples()
    examples.feed(args.guide.read_text(encoding="utf-8"))
    if not examples.snippets:
        raise ValueError("The guide contains no Java examples")
    classpath = os.pathsep.join(str(Path(path).resolve()) for path in args.classpath.split(os.pathsep))
    with tempfile.TemporaryDirectory(prefix="openzl-guide-") as temporary:
        folder = Path(temporary)
        for i, snippet in enumerate(examples.snippets, 1):
            name = f"Example{i}"
            source = folder / f"{name}.java"
            imports = [line for line in snippet.splitlines() if line.startswith("import ")]
            body = [line for line in snippet.splitlines() if not line.startswith("import ")]
            source.write_text("\n".join(imports + [f"public class {name} {{",
                "public static void main(String[] args) throws Exception {", *body, "}}"]), encoding="utf-8")
            subprocess.run(["javac", "--release", "11", "-cp", classpath, "-d", str(folder), str(source)], check=True)
            if args.run:
                subprocess.run(["java", "-cp", str(folder) + os.pathsep + classpath, name], cwd=folder, check=True, timeout=180)
    print(f"Validated {len(examples.snippets)} Java examples")


if __name__ == "__main__":
    main()
