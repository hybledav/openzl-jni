# openzl-jni

[![CI](https://github.com/hybledav/openzl-jni/actions/workflows/ci.yml/badge.svg)](https://github.com/hybledav/openzl-jni/actions/workflows/ci.yml)
[![License: BSD-3-Clause](https://img.shields.io/badge/license-BSD--3--Clause-blue.svg)](LICENSE)
[![Java 11+](https://img.shields.io/badge/java-11%2B-ff69b4.svg)](https://openjdk.org/projects/jdk/11/)
[![Maven Central](https://img.shields.io/maven-central/v/io.github.hybledav/openzl-jni.svg)](https://central.sonatype.com/artifact/io.github.hybledav/openzl-jni)

> Meta’s OpenZL compression engine for the JVM — zero-copy JNI bindings, pooled buffers.

## New in 0.3.0-4

Structured Protobuf decoding writes canonical protobuf directly from native
streams for supported schemas. `OpenZLStructuredProtobuf.DecodeWorkspace`
reuses decode buffers across calls. The decoder also reads legacy structured
frames that omit the root terminator. This revision uses upstream OpenZL 0.3.0.

## New in 0.3.0-2

This wrapper revision adds optional codec-output caching, a Java
`DictionaryBundleProvider`, complete dictionary candidates for Protobuf
training/conversion, typed multi-input frames, native diagnostics, typed options
and configurable LZ controls. It continues to use upstream OpenZL 0.3.0.

- `setTryGraphCacheBudget(bytes)` opts into caching eligible codec trials;
  zero disables it. The budget covers cached entry payloads, not all native memory.
- `setDictionaryBundleProvider(id -> bundleBytes)` loads dictionaries before
  decoding. `getDictionaryBundleId(frame)` supplies the key for your bundle store.
- `OpenZLProtobuf.trainCandidates(...)` returns graph and bundle together.
  Use `convertWithCandidate(...)`, `convertWithDictionary(...)` or
  `convertWithDictionaryProvider(...)` for conversion. The separately named
  methods preserve existing `convert(..., null, ...)` calls.

- `compressInputs(TypedInput...)` and `decompressOutputs(...)` preserve serial,
  numeric, fixed-width and binary string streams in one frame. Array and buffer
  factories snapshot their inputs; buffer cursors are preserved.
- `OpenZLException` includes the upstream code and context for typed operations.
  `getCompressionWarnings()` and `getDecompressionWarnings()` return snapshots.
- `setCompressionOptions(...)` and `setDecompressionOptions(...)` provide typed
  checksum, permissive fallback, format, level and codec-fusion controls.
- `configureLz(LzOptions)` exposes strategy, window, acceleration, hash/search
  settings and entropy thresholds.

See the [new interface guide](docs/UNRELEASED_INTERFACES.md) for examples, lifecycle
rules and testing scope. These APIs are available in `0.3.0-2` on
[Maven Central](https://repo.maven.apache.org/maven2/io/github/hybledav/openzl-jni/0.3.0-2/).
See the [release validation record](docs/VALIDATION_0_3_0_2.md).

## New in 0.3.0-1

This release adds the numeric Compression Transformer (level 7+), the LZ
profile and trainer, reusable training candidates with dictionary bundles,
binary graph persistence and serializable brute-force selection. Big-endian
integer profiles and SDDL2 are also exposed.

Follow the documentation for [numeric Transformer settings](https://hybledav.github.io/openzl-jni/#transformer),
[LZ profiles](https://hybledav.github.io/openzl-jni/#lz),
[training and dictionary persistence](https://hybledav.github.io/openzl-jni/#dictionaries),
and [saving graphs](https://hybledav.github.io/openzl-jni/#saved-graphs).
Read [the upgrade notes](https://hybledav.github.io/openzl-jni/#compatibility)
before writing for older readers: the default frame format is now 27; select
24 explicitly for OpenZL 0.2.0 readers.

A [small published-artifact benchmark](docs/BENCHMARK_0_3_0_1.md) found about
12–33% faster level-6 numeric compression on synthetic inputs, with little
change on the ZSTD byte path. Results are specific to the data and machine.

---

## Getting Started

Java 11 or newer is required at runtime. The release is built with JDK 21.
The 0.3.0-2 source also builds and runs on Java 25 while retaining Java 11
bytecode compatibility. See the [Java 25 guide](docs/JAVA_25.md).

For a Java 25 application using the class path, enable JNI access when launching:

```bash
java --enable-native-access=ALL-UNNAMED -cp "your-application-classpath" your.Main
```

1. **Add the dependency**

     Always declare the base artifact (pure Java façade) **and** the classifier that matches your runtime so Maven pulls in both the APIs and the platform-specific native library.

     ```xml
     <dependency>
         <groupId>io.github.hybledav</groupId>
         <artifactId>openzl-jni</artifactId>
         <version>0.3.0-4</version>
     </dependency>

     <dependency>
         <groupId>io.github.hybledav</groupId>
         <artifactId>openzl-jni</artifactId>
         <version>0.3.0-4</version>
         <classifier>linux_amd64</classifier>
     </dependency>
     ```

     Use the same version for both artifacts. See [Maven Central](https://central.sonatype.com/artifact/io.github.hybledav/openzl-jni) for available versions.

     Swap `linux_amd64` for the classifier that matches your target:

     - `linux_amd64`
     - `macos_arm64`
     - `windows_amd64`

2. **Compress data**

   ```java
   import io.github.hybledav.OpenZLCompressor;

   byte[] payload = ...;
   try (OpenZLCompressor compressor = new OpenZLCompressor()) {
       byte[] compressed = compressor.compress(payload);
       byte[] restored   = compressor.decompress(compressed);
   }
   ```

3. **Select graphs for specialised payloads**

   ```java
   int[] measurements = ...;

   try (OpenZLCompressor compressor = new OpenZLCompressor(OpenZLGraph.NUMERIC)) {
       byte[] compressed = compressor.compressInts(measurements);
       int[] restored = compressor.decompressInts(compressed);

       OpenZLCompressionInfo info = compressor.inspect(compressed);
       System.out.printf("compressed=%d bytes, flavor=%s, graph=%s%n",
               info.compressedSize(), info.flavor(), info.graph());
   }
   ```

---

## OpenZL JNI — Java bindings for OpenZL compression

Java JNI bindings for the OpenZL native compression engine. This project exposes a small, intentionally thin Java API that lets Java applications use OpenZL compressors and graphs, compile SDDL descriptions, and run the training utilities provided by OpenZL.

Key features:

- Zero-copy I/O: direct ByteBuffer support for avoiding extra heap copies when compressing and decompressing.
- Buffer reuse: `OpenZLBufferManager` provides pooled buffers for common allocation patterns.
- Compression profiles: access built-in profiles, select graphs, and serialize/deserialize compressors.
- SDDL support: compile SDDL programs to bytecode and configure compressors to parse structured payloads.
- Training bridge: a minimal, directory-based JNI wrapper to run OpenZL training and return serialized candidate compressors.
- Native artifacts: Maven classifier artifacts include platform-specific native libraries (e.g. `linux_amd64`, `macos_arm64`).
- Buildability: native components are built with CMake; Maven integration is opt-in via `-Dnative.build=true`.

---

## Structured Protobuf

Register the message descriptor with `OpenZLProtobuf.registerSchema`. Write the
message's fields into `OpenZLStructuredProtoInputs`, then use
`OpenZLStructuredProtobuf` to compress or decode a frame. Pass a serialized
graph to use a trained compressor, or pass `null` to use the default graph for
that descriptor. The input buffer is reusable on its owning thread.

## Quick Usage

```java
var payload = "example".getBytes(java.nio.charset.StandardCharsets.UTF_8);

// Byte arrays
try (var compressor = new OpenZLCompressor()) {
    byte[] compressed = compressor.compress(payload);
    byte[] restored = compressor.decompress(compressed);
}

// Direct buffers
try (var compressor = new OpenZLCompressor()) {
    var src = java.nio.ByteBuffer.allocateDirect(payload.length);
    src.put(payload).flip();
    var dst = java.nio.ByteBuffer.allocateDirect(OpenZLCompressor.maxCompressedSize(payload.length));
    compressor.compress(src, dst);
}

// Buffer pooling
try (var buffers = OpenZLBufferManager.builder().build();
     var compressor = new OpenZLCompressor()) {
    var src = buffers.acquire(payload.length);
    src.put(payload).flip();
    var compressed = compressor.compress(src, buffers);
    var restored = compressor.decompress(compressed, buffers);
    buffers.release(src);
    buffers.release(compressed);
    buffers.release(restored);
}
```

`OpenZLCompressor.maxCompressedSize(int)` exposes `ZL_compressBound`, handy when sizing direct buffers.

Return each pooled buffer on the thread that borrowed it, using the exact
object returned by the manager. Views and foreign buffers are ignored, and an
already pooled buffer cannot be inserted twice. Stop using a buffer after
returning it. The pooled compression and decompression overloads return their
destination to the pool if an operation fails. Closing the manager clears the
calling thread's cache. Normal JVM cleanup reclaims direct storage after
references are released. See the [buffer pool validation](docs/BUFFER_POOL_VALIDATION.md).

---

## Structured Data with SDDL

OpenZL ships a Simple Data Description Language (SDDL) graph that can parse structured payloads before handing them to the clustering engine. The JNI bindings let you compile an SDDL program once, cache the bytecode, and reuse it across many compressions. For an in-depth language guide, see the [official docs](https://openzl.org/api/c/graphs/sddl/).

```java
import io.github.hybledav.OpenZLCompressor;
import io.github.hybledav.OpenZLGraph;
import io.github.hybledav.OpenZLSddl;

String rowStreamSddl = String.join("\n",
        "field_width = 4;",
        "Field1 = Byte[field_width];",
        "Field2 = Byte[field_width];",
        "Row = {",
        "  Field1;",
        "  Field2;",
        "};",
        "row_width = sizeof Row;",
        "input_size = _rem;",
        "row_count = input_size / row_width;",
        "expect input_size % row_width == 0;",
        "RowArray = Row[row_count];",
        ": RowArray;");

byte[] compiled = OpenZLSddl.compile(rowStreamSddl, true, 0);
byte[] payload = "12345678".repeat(256).getBytes(java.nio.charset.StandardCharsets.US_ASCII);

byte[] serialCompressed;
try (OpenZLCompressor serial = new OpenZLCompressor()) {
    serial.configureProfile(OpenZLProfile.SERIAL, java.util.Map.of());
    serialCompressed = serial.compress(payload);
}

byte[] sddlCompressed;
try (OpenZLCompressor sddl = new OpenZLCompressor()) {
    sddl.configureSddl(compiled);
    sddlCompressed = sddl.compress(payload);
}

System.out.printf("SERIAL=%d bytes, SDDL=%d bytes%n", serialCompressed.length, sddlCompressed.length);
```

Capture both outputs and choose the one that meets your size or latency goals; the best option depends on the data set.

---

## Compression Profiles & Levels

The Java façade exposes OpenZL’s curated graph presets through the `OpenZLProfile` enum. Load a profile at any time with `configureProfile` (optionally supplying profile-specific arguments).

```java
try (OpenZLCompressor compressor = new OpenZLCompressor()) {
    compressor.setCompressionLevel(OpenZLCompressionLevel.LEVEL_12);
    compressor.configureProfile(OpenZLProfile.CSV);

    byte[] compressed = compressor.compress(payload);
    byte[] restored = compressor.decompress(compressed);
}
```

### Compression levels

`OpenZLCompressionLevel` enumerates the native `compressionLevel` parameter (values 1–22). Higher levels favour density at the cost of CPU; lower levels bias speed. A compressor starts at the engine’s default level, which you can read back using `getCompressionLevel()`.

```java
try (OpenZLCompressor compressor = new OpenZLCompressor()) {
    OpenZLCompressionLevel initial = compressor.getCompressionLevel();

    compressor.setCompressionLevel(OpenZLCompressionLevel.LEVEL_22);
    byte[] high = compressor.compress(payload);

    compressor.setCompressionLevel(OpenZLCompressionLevel.LEVEL_1);
    byte[] fast = compressor.compress(payload);

    // Frames created at the higher level remain fully compatible with lower-level decompressors.
    try (OpenZLCompressor reader = new OpenZLCompressor()) {
        reader.setCompressionLevel(OpenZLCompressionLevel.LEVEL_1);
        byte[] restored = reader.decompress(high);
        assert java.util.Arrays.equals(restored, payload);
    }
}
```

Compression levels persist across profile changes and `reset()` on the same compressor.
Set the level before configuring a profile so its graph generator can use it.
Use independent compressor instances for concurrent operations. Immutable
`TrainedCompressor` candidates can be shared between instances. Caller-supplied
output buffers must be writable, and input/output regions must not overlap.
With OpenZL 0.3.0, `OpenZLGraph.NUMERIC` enables the Compression Transformer at
level 7 and above. The `LZ` and `BIG_ENDIAN_*` profiles accept byte input.
Use `configureProfile(OpenZLProfile.SDDL2, Map.of("TBD", descriptionPath))`
to load an SDDL2 file. `OpenZLSddl.compile` still compiles SDDL v1.

### Frame compatibility

OpenZL 0.3.0 writes format 27 by default and reads frames produced by OpenZL
0.2.0. Call `setFormatVersion(24)` on an `OpenZLCompressor` before writing
frames for OpenZL 0.2.0 readers. The selected graph must support that format.
Pass `0` to restore the native default. Serialized compressor configurations
have separate compatibility rules, and numeric graphs serialized by OpenZL
0.3.0 require a 0.3.0 reader.

Protobuf conversion writes format 27 by default. To produce compatible Protobuf
frames, train with `TrainOptions.formatVersion = 24` and pass the returned graph
to the conversion overload accepting a trained compressor.

---

## Training compressors from samples

```java
import java.nio.file.Files;
import java.nio.file.Path;

Path tmp = Files.createTempDirectory("openzl-train");
try {
    Files.write(tmp.resolve("0"), "col1,col2\n1,2\n".getBytes());
    Files.write(tmp.resolve("1"), "col1,col2\n3,4\n".getBytes());
    TrainOptions opts = new TrainOptions();
    opts.maxTimeSecs = 2;
    byte[][] candidates = OpenZLCompressor.trainFromDirectory("csv", tmp.toString(), opts);
    if (candidates != null && candidates.length > 0) {
        Files.write(Path.of("trained-candidate-0.bin"), candidates[0]);
    }
} finally {
    for (Path p : Files.newDirectoryStream(tmp)) Files.deleteIfExists(p);
    Files.deleteIfExists(tmp);
}
```

`TrainOptions.formatVersion` selects the training target (zero means the native
default). `maxNumCandidates` limits the returned candidates in upstream order;
zero leaves the upstream default. Limits of one through five are supported by
keeping at least six candidates during upstream pruning, then trimming results.
The upstream time budget bounds ACE training as a whole; it does not include
all preprocessing, benchmarking or dictionary optimization.

For dictionary training, retain the complete candidate:

```java
TrainOptions options = new TrainOptions();
options.dictionaryTraining = true;
TrainedCompressor candidate = OpenZLCompressor.trainCandidates("zstd", samples, options)[0];

// Persist both candidate.serializedCompressor() and candidate.dictionaryBundle().
try (OpenZLCompressor writer = new OpenZLCompressor();
     OpenZLCompressor reader = new OpenZLCompressor()) {
    writer.configureTrained(candidate);
    reader.setDictionaryBundle(candidate.dictionaryBundle());
    byte[] compressed = writer.compress(samples[0]);
    byte[] restored = reader.decompress(compressed);
}
```

`reset()` retains the loaded candidate and decoding bundle. `close()` releases
their state before the native contexts enter the pool. Dictionary-backed frames
require a decoder with the matching bundle and format 25 or newer. Existing
`byte[][]` training methods, including legacy Protobuf training, reject
dictionary training because their return type cannot carry bundles. Starting with `0.3.0-2`, Protobuf's separate `trainCandidates` API preserves bundles.

`OpenZLGraph.TRANSFORMER_NUMERIC` selects the Transformer directly. To try several
built-in graphs on each input, call
`configureBruteForce(OpenZLGraph.ZSTD, OpenZLGraph.HUFFMAN, OpenZLGraph.STORE)`.
`serializeCompressor()` returns binary graph data suitable for reloading with
`configureTrained(new TrainedCompressor(profileName, graphBytes, bundleBytes))`.

See [the 0.3.0 port review](docs/OPENZL_0_3_PORT.md) for coverage and remaining API scope.

## Planned features

See [TODO.md](TODO.md) for planned features and improvements.

---

## Building from Source

Set `JAVA_HOME` to the JDK used for the build, including JDK 25. When switching
JDKs, use a fresh CMake build directory so its cached JNI headers match.
Maven enables native access for test JVMs automatically on JDK 24 and newer.

```bash
# build the native library
cmake -S . -B cmake_build -DCMAKE_BUILD_TYPE=Release
cmake --build cmake_build --target openzl_jni

# bundle it into the jar
mkdir -p JNI/openzl-jni/src/main/resources/lib/linux_amd64
cp cmake_build/cli/libopenzl_jni.so JNI/openzl-jni/src/main/resources/lib/linux_amd64/
mvn -f JNI/pom.xml -pl openzl-jni -am clean package
```

---

## License & Attribution

The JNI wrapper is BSD-3-Clause like the upstream project. This repository is not affiliated with Meta Platforms. See [`LICENSE`](LICENSE), [`NOTICE`](NOTICE), and [`THIRD_PARTY.md`](THIRD_PARTY.md) for licensing and upstream provenance details.
