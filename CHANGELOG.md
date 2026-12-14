# Changelog

## 0.3.0-4 (pending publication)

- Decode supported structured Protobuf frames directly to Protobuf wire bytes in
  the native codec. Frames that require the Java decoder still decode through
  the existing path.
- Reuse structured field streams and decode buffers. Callers on the same thread
  can reuse an `OpenZLStructuredProtobuf.DecodeWorkspace`.
- Check structured stream lengths and nesting during native decode. Continue to
  accept legacy frames that omit the root terminator.

See the [release pull request](https://github.com/hybledav/openzl-jni/pull/9).

## 0.3.0-3

- Added the library-owned structured Protobuf codec, including descriptor
  registration, structured input buffers, and native encode and training
  support.
- Kept each training sample's field controls alive for the lifetime of the
  native trainer, including when samples have different field counts.

The [structured Protobuf API](README.md#structured-protobuf) uses Meta OpenZL
0.3.0. [Maven Central](https://repo.maven.apache.org/maven2/io/github/hybledav/openzl-jni/0.3.0-3/).

## 0.3.0-2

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

See the [interface guide](docs/UNRELEASED_INTERFACES.md) for examples, lifecycle
rules and testing scope. These APIs are available in `0.3.0-2` on
[Maven Central](https://repo.maven.apache.org/maven2/io/github/hybledav/openzl-jni/0.3.0-2/).
See the [release validation record](docs/VALIDATION_0_3_0_2.md).

## 0.3.0-1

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
