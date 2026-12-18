# Protobuf codec benchmark

This development benchmark compares trained and untrained OpenZL, gzip, Zstd,
LZ4, and uncompressed Protobuf. The same payload collection feeds training and
measurement. Use it for codec diagnostics and local iteration.

The latency columns average individual codec calls. The throughput columns
measure total operations over elapsed time across the workers for each phase.
Decoding reuses the measured encoded batch, and decoded Protobuf is checked
before results are ranked. Encoded and decoded batches remain in memory through
validation, so larger measurement counts use more memory. The ratio uses total
input and output bytes. The `pure` codec returns its input byte arrays directly
as a pass-through baseline.

`openzl-untrained` uses the built-in generic Protobuf graph throughout the run.
Its warmup and measurement calls do not feed automatic training or use graphs
learned by other conversions in the same process.

## Run

Run on Linux x86-64 from the repository root with the native build prerequisites in the
[project README](../../README.md#build-from-source). To benchmark the published
package’s code, start from its linked source revision.

```bash
mvn -f JNI/pom.xml -pl openzl-bench -am -Dnative.build=true -Dgpg.skip=true -DskipTests install
mvn -f JNI/pom.xml -pl openzl-bench exec:java -Dsao.path=/path/to/sao.bz2
```

Both payload modes require an explicit SAO file in the Silesia little-endian catalog layout,
provided uncompressed or bzip2-compressed via `sao.path` or `SILESIA_SAO_PATH`. The `dynamic`
mode embeds chunks of the input bytes in a different synthetic message schema. A missing file
or an unrecognized mode fails the run. The report records SHA-256 digests of the expanded input,
FileDescriptorSet, and ordered length-prefixed serialized payloads. The JNI SAO proto2 schema
contains 11 fields with fixed-width quantities and synthetic zero fields. The Managed traffic
suite's NASA SAO dataset uses a different representation; compare codec results only when input
and schema digests establish matching serialized payloads.

Native fitting, candidate selection and measured codec loops are timed separately. Candidate
selection measures up to eight evenly spaced samples from the training collection. Its summary
reports those actual observations, identifies any relaxed selection limits, and verifies decoded
candidate frames. The main table and balanced ranking use the measured cyclic payload collection.
The diagnostic uses a single process, a fixed codec order and the fitting collection for replay.

## Options

- `-Dbench.payload.mode=sao` uses repeated SAO records. Use `dynamic` for the synthetic schema.
- `-Dbench.payload.count=256`
- `-Dbench.payload.chunk.bytes=4096`
- `-Dbench.warmup.iterations=1000`
- `-Dbench.measure.iterations=10000`
- `-Dbench.threads` defaults to half of the available processors, with a minimum of one.
  The report shows the requested thread count and the actual workers, capped by the number of measurements.
- `-Dbench.openzl.train.max.secs=120`
- `-Dbench.openzl.train.threads=4`
- `-Dbench.openzl.train.samples` defaults to the payload count.
- `-Dbench.openzl.train.pareto=true`
- `-Dbench.openzl.candidates=5`
- `-Dbench.openzl.selector=diverse` or `thresholds`; the report identifies any fallback to relaxed thresholds.
- `-Dbench.rank.weight.encode=0.45`
- `-Dbench.rank.weight.decode=0.25`
- `-Dbench.rank.weight.ratio=0.30`
- `-Dbench.openzl.inspect=false`
- `-Dbench.openzl.inspect.dir=.bench-logs/openzl-graphs`

## Extending with new codecs

1. Implement `Codec` in `src/main/java/io/github/hybledav/bench/protobuf/`.
2. Register it in `CodecRegistry.defaultCodecs(...)`.
3. Re-run benchmark.
