# Java API validation before publication

Historical Linux validation for the API changes first shipped in JNI 0.3.0-2.
For current usage, see the [Java API guide](../JAVA_API.md).

## Validation

Java 25 build and runtime support is also verified locally, including a newer
coverage agent and explicit native-access settings. See the
[Java 25 validation record](JAVA_25_VALIDATION.md). Java 11 remains the minimum runtime.

The full Maven reactor and 236 tests pass locally on Linux x86_64 with Java 21
and `-Xcheck:jni`. The 236-test unit suite also passes on Java 11 and against
the ASan/UBSan build on Java 21. A runtime library hash check confirms the
instrumented unit-test JVM loaded the instrumented native binary. Release and
instrumented stress runs each pass 40,000 iterations; no sanitizer or JNI
findings were observed. Regression coverage includes cache budgets and pooling,
offset/direct decoding, provider failures and reentrancy, shared providers,
Protobuf dictionary persistence, missing/corrupt/wrong bundles, independent
worker contexts, and self-contained format-24 candidates.

The four latest interfaces and their `OpenZLCompressor` entry points have local
JaCoCo 0.8.11 coverage of **98/98 branches (100%)**, with all their executable
lines covered. This is Java coverage, not C/C++ branch coverage or whole-project
100% coverage. No coverage gate or CI workflow changes were added. Tests include
400 deterministic randomized mixed frames across four workers, 300 corrupted
mixed frames, every truncated prefix of a mixed frame, lossless LZ strategies,
a functional window-size compression check, checksum corruption detection and
bypass, fusion on/off, real permissive-fallback warnings, pooling isolation,
and dictionary-provider integration.

Native-source license checks and base/source/Javadoc/Linux JAR checks pass.
macOS and Windows binaries must be rebuilt and tested by CI before release;
old `0.3.0-1` platform libraries must not be relabeled as a new wrapper build.

Sanitizer limits match the previous port validation: UBSan is disabled on
`flags_reflection`, `libprotobuf` and `libprotoc` for the GCC/Abseil compile issue,
with ASan retained. External XGBoost/dmlc and assembly are outside full
instrumentation. LeakSanitizer is disabled for HotSpot; no leak/race guarantee
is implied. These record local validation before the 0.3.0-2 cross-platform CI run;
they do not by themselves establish a published release.
