# OpenZL JNI

[![Maven Central](https://img.shields.io/maven-central/v/io.github.hybledav/openzl-jni.svg)](https://central.sonatype.com/artifact/io.github.hybledav/openzl-jni)
[![CI](https://github.com/hybledav/openzl-jni/actions/workflows/ci.yml/badge.svg)](https://github.com/hybledav/openzl-jni/actions/workflows/ci.yml)

Java bindings for Meta’s OpenZL compression engine. Compress byte arrays and
primitive arrays, or use a schema to compress structured data field by field.
OpenZL JNI also supports direct buffers and compressors trained on your samples.

[Changelog](CHANGELOG.md) · [API guide](https://hybledav.github.io/openzl-jni/)

## Install

OpenZL JNI runs on Java 11 or newer. Add the Java artifact and one native artifact
for your platform. Use the same version for both. Development and CI builds can
share a Maven version, so install both jars from the same CI run. Starting with
the next release, Java checks the native binding source identity when it loads.

```xml
<properties>
    <openzl-jni.version>0.3.0-3</openzl-jni.version>
</properties>

<dependencies>
    <dependency>
        <groupId>io.github.hybledav</groupId>
        <artifactId>openzl-jni</artifactId>
        <version>${openzl-jni.version}</version>
    </dependency>
    <dependency>
        <groupId>io.github.hybledav</groupId>
        <artifactId>openzl-jni</artifactId>
        <version>${openzl-jni.version}</version>
        <classifier>linux_amd64</classifier>
        <scope>runtime</scope>
    </dependency>
</dependencies>
```

| Platform | Native classifier |
| --- | --- |
| Linux x86-64 | `linux_amd64` |
| macOS Apple Silicon | `macos_arm64` |
| Windows x86-64 | `windows_amd64` |

The base JAR and classifier JAR share the same Java classes and automatic
module name. For a manually assembled class path or module path, use just
the matching classifier JAR and its dependencies.

On Java 24 or newer, grant native access at launch with
`--enable-native-access=ALL-UNNAMED` if you run the application on the class path.
See [Java runtime and native access](docs/JAVA_25.md).

## Quick start

```java
import io.github.hybledav.OpenZLCompressor;
import java.nio.charset.StandardCharsets;

byte[] input = "Hello, OpenZL!".getBytes(StandardCharsets.UTF_8);

try (var compressor = new OpenZLCompressor()) {
    byte[] frame = compressor.compress(input);
    byte[] decoded = compressor.decompress(frame);
    System.out.println(new String(decoded, StandardCharsets.UTF_8));
}
```

Reuse a compressor for sequential calls. Use a separate instance for each
concurrent operation. For primitive arrays, see the
[numeric graph examples](https://hybledav.github.io/openzl-jni/#numeric).

## Structured Protobuf

Register a message descriptor, then write the fields into an
`OpenZLStructuredProtoInputs` buffer. This example uses Protobuf’s
`Int32Value`, whose only field is an integer.

```java
import com.google.protobuf.Int32Value;
import io.github.hybledav.OpenZLProtobuf;
import io.github.hybledav.OpenZLStructuredProtoInputs;
import io.github.hybledav.OpenZLStructuredProtobuf;

var message = Int32Value.of(42);
var descriptor = Int32Value.getDescriptor();
OpenZLProtobuf.registerSchema(descriptor);

var fields = new OpenZLStructuredProtoInputs();
int number = Int32Value.VALUE_FIELD_NUMBER;
int tag = OpenZLStructuredProtoInputs.fieldTag(
        OpenZLStructuredProtoInputs.rootPathHash(), number);
fields.writeInt32Field(number, tag, message.getValue());
fields.writeStop();

byte[] frame = OpenZLStructuredProtobuf.compress(fields, null, descriptor);
Int32Value decoded = Int32Value.parseFrom(
        OpenZLStructuredProtobuf.decompress(frame, descriptor));
System.out.println(decoded.getValue());
```

The `null` argument selects the descriptor’s default graph. Pass a serialized
trained graph to use it instead. Call `reset()` to reuse the field buffer on
the same thread before writing the next message.

### Native validation for trained graphs

`OpenZLNativeValidation.evaluate` compares trained graphs against a reference
on a separate validation partition. Register the message descriptor first.
Pass trusted structured snapshots in stable order, the corresponding Protobuf
sizes, the default graph (`null`) at index zero and distinct serialized graphs.
Keep inputs immutable until the call returns. The caller must verify that the
validation samples were excluded from fitting. The partition flag records
this assertion. The evaluator cannot inspect the training set. It checks
decoded lanes against the trusted snapshots and candidate reconstructions
against the default graph's canonical output. It receives original Protobuf
lengths only, so byte identity with the producer's original serialization must
be checked separately. Oversized inputs are rejected.

Linux measures per-thread CPU and monotonic wall time for compression and
typed decompression across six paired blocks. Copying, setup, correctness
checks, Java message construction and transport are outside the clock intervals.
Any nonpositive clock interval or thread CPU time exceeding its enclosing wall
interval invalidates the batch. No clock value is clamped.
Only `VALID` batches expose complete pairs and descriptive statistics through
`summarize()`. The caller owns scoring and selection. Discard a batch reporting
`INVARIANT_FAILURE` without retrying those graphs in another selector.
Other platforms return `UNSUPPORTED_PLATFORM`.

## More examples

- [Direct buffers and pooling](https://hybledav.github.io/openzl-jni/#buffers)
  for caller-managed storage.
- [SDDL](https://hybledav.github.io/openzl-jni/#sddl) for describing a binary
  layout and compressing its fields.
- [Profiles and compression levels](https://hybledav.github.io/openzl-jni/#profiles)
  for choosing a graph and tuning compression.
- [Training](https://hybledav.github.io/openzl-jni/#training) and
  [dictionary bundles](https://hybledav.github.io/openzl-jni/#dictionaries)
  for fitting and saving compressors from representative samples.
- [Frame compatibility](https://hybledav.github.io/openzl-jni/#compatibility)
  for interoperability with older OpenZL readers.

## Build from source

The published package was built from [this source revision](https://github.com/hybledav/openzl-jni/tree/4af32f8d7bff3d8fd8f9c7b997a138344b4c0e08)
with JDK 21. To build the current checkout on Linux x86-64, install CMake
3.20.2 or newer and Python 3, then set `JAVA_HOME` to your build JDK. Use a fresh CMake build
directory when switching JDKs.

```bash
mvn -f JNI/pom.xml -pl openzl-jni -am -Dnative.build=true -Dgpg.skip=true clean package
```

Use `JNI/openzl-jni/target/openzl-jni-<version>-linux_amd64.jar` from this
build. Maven also emits macOS and Windows classifier JARs. Each needs its
matching native library staged before packaging to be usable on that platform.

See the [CI build matrix](.github/workflows/ci.yml) for macOS and Windows and
the [contributing guide](CONTRIBUTING.md) for development and release procedures.

## License

OpenZL JNI is distributed under the BSD 3-Clause license.
[License](LICENSE) · [Notices](NOTICE) · [Third-party dependencies](THIRD_PARTY.md)
