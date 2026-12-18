# Contributing to openzl-jni

Thanks for taking the time to improve **openzl-jni**. The project aims to provide
usable Java bindings for Meta’s OpenZL compressor, and contributions of all
sizes help move it forward. This guide explains how to propose changes and what
we look for during review.

## Getting Started

- Fork the repository and create a feature branch from `main`.
- Use separate pull requests for unrelated fixes.

## Development Workflow

On Linux x86-64, build and stage the native library with the Maven profile.
Run the command from the repository root.

```bash
mvn -f JNI/pom.xml -pl openzl-jni -am -Dnative.build=true -Dgpg.skip=true clean verify
```

- The profile uses the incremental CMake build in `cmake_build` and refreshes
  the staged library before running tests. When iterating on Java alone, run
  `mvn -f JNI/pom.xml -pl openzl-jni -am test` with that library already staged.
- The [CI build matrix](.github/workflows/ci.yml) shows the native build and
  staging steps for macOS and Windows.
- Add or update tests whenever behaviour changes; large features without test
  coverage are unlikely to be merged.

### JNI declarations

When a Java native declaration changes, regenerate the headers for all main Java
sources with `javac -h` and replace the files under `JNI/generated`. Use the
module's Protobuf dependency as the classpath and Java release 11, as in the
Maven compiler configuration. Run Maven through `generate-sources` first and
include the generated Java source under `target/generated-sources/openzl`. The JNI parity test compares checked headers with
fresh compiler output. Compatibility exports without Java declarations belong
in `JNI/OpenZLLegacyJni.h`.

Run `python3 scripts/check_jni_exports.py --native-jar <classifier.jar>` to verify
the packaged library. It uses `nm` on Linux and macOS and MinGW `objdump` on Windows.

## Coding Guidelines

- Match the existing code style in each language; avoid sweeping reformatting
  so reviewers can focus on functional changes.
- Keep dependencies minimal and justify new ones in the pull request description.
- Update user-facing documentation (`README.md`, examples, JavaDoc) when APIs or
  build steps change.
- Include concise commit messages that describe the intent of each change.

## Submitting a Pull Request

- Bring your branch up to date with `main` and run the checks above before
  opening a pull request.
- Reference related issues and describe any platform-specific behaviour.
- Expect to engage in review. Address feedback through follow-up commits or
  comment threads; avoid force-pushing unless you are asked to tidy history.

## Reporting Issues

- Use GitHub Issues for bug reports and feature requests. Include the observed
  behaviour, reproduction steps, environment details (OS, JVM, compiler), and
  expected outcome.
- For confidentiality or security-sensitive disclosures, please avoid filing a
  public issue and reach out privately to the maintainers instead.

## License

By submitting a contribution, you agree that it will be licensed under the
BSD 3-Clause license in [LICENSE](LICENSE).

## Publishing a release

Set the JNI version in `cmake/release-version.txt` using
`<openzl-version>-<release-number>`. CMake uses the first part to select the
upstream OpenZL source. Start the release number at 1 for each upstream version
and increment it for subsequent JNI releases against that version.

Use the version’s release branch for CI previews. These artifacts keep native
debug symbols. When ready to stage a release, point the matching release branch
at the approved commit and run the CI workflow manually from that branch with
`stage_release` enabled. CI checks the release number against Maven Central,
strips and tests copies of the native libraries, and records the tested Java
class and native resource digests. The release assembly checks those digests
against the final JARs before staging the signed packages for approval in
Sonatype.

After Maven Central serves the new package, update the public changelog, Maven
examples, and documentation against the published API. Update the published
release validation coordinates and hashes in CI with the public guide. The
`validate_public_examples.py` script compiles and executes the guide's Java
snippets with the released Java, native classifier and Protobuf JARs.

Before publishing, CI verifies the dependency license inventory and the finished
base, source, Javadoc and platform archives. Windows runtime notices come from
the selected compiler distribution.

When correcting a private deployment of the same Maven version, enter its ID
in the optional `replace_deployment` workflow input. After checking the new
archives, CI verifies that the old deployment is validated and contains the
same Maven coordinate, drops that private deployment, then uploads the
corrected bundle for Sonatype validation.
