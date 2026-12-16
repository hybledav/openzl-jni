# Java runtime and native access

OpenZL JNI 0.3.0-3 targets Java 11 bytecode and runs on Java 11 or newer. The
release build uses JDK 21. Use the same JNI library version for the Java artifact
and your platform’s native classifier.

## Running on JDK 24 and newer

Grant native access explicitly when launching an application from the class path.

```bash
java --enable-native-access=ALL-UNNAMED -cp "your-application-classpath" your.Main
```

The JVM loads the native library from the classifier JAR. The flag grants native
access to class-path code. On Java 11 and 21, use the normal launch command without
this flag. See the [Java 25 launcher documentation](https://docs.oracle.com/en/java/javase/25/docs/specs/man/java.html).

## Building and testing

Set `JAVA_HOME` to the JDK you plan to use and configure CMake in a fresh build
directory when changing JDKs. Follow the [source build instructions](../README.md#build-from-source).
The Maven test profile for JDK 24 and newer grants native access explicitly and
uses `--illegal-native-access=deny` to catch undeclared access. The published
runtime minimum remains Java 11.

See the [historical Java 25 validation record](archive/JAVA_25_VALIDATION.md) for
the original build, sanitizer, and compatibility checks.
