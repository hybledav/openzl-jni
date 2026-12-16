# Protobuf codec benchmark

This development benchmark compares trained and untrained OpenZL, gzip, Zstd,
LZ4, and uncompressed Protobuf. The same payload collection feeds training and
measurement. Use it for codec diagnostics and local iteration.

## Run

Run from the repository root with the native build prerequisites in the
[project README](../../README.md#build-from-source). To benchmark the published
package’s code, start from its linked source revision.

```bash
mvn -f JNI/pom.xml -pl openzl-bench -am -Dnative.build=true -DskipTests install
mvn -f JNI/pom.xml -pl openzl-bench exec:java
```

To select a different SAO file, use `sao.path`.

```bash
mvn -f JNI/pom.xml -pl openzl-bench exec:java -Dsao.path=/path/to/sao.bz2
```

## Options

- `-Dbench.payload.mode=sao` uses the columnar SAO schema. Use `dynamic` for the synthetic schema.
- `-Dbench.payload.count=256`
- `-Dbench.payload.chunk.bytes=4096`
- `-Dbench.warmup.iterations=1000`
- `-Dbench.measure.iterations=10000`
- `-Dbench.threads` defaults to half of the available processors, with a minimum of one.
- `-Dbench.openzl.train.max.secs=120`
- `-Dbench.openzl.train.threads=4`
- `-Dbench.openzl.train.samples` defaults to the payload count.
- `-Dbench.openzl.train.pareto=true`
- `-Dbench.openzl.candidates=5`
- `-Dbench.rank.weight.encode=0.45`
- `-Dbench.rank.weight.decode=0.25`
- `-Dbench.rank.weight.ratio=0.30`
- `-Dbench.openzl.inspect=false`
- `-Dbench.openzl.inspect.dir=.bench-logs/openzl-graphs`

## Extending with new codecs

1. Implement `Codec` in `src/main/java/io/github/hybledav/bench/protobuf/`.
2. Register it in `CodecRegistry.defaultCodecs(...)`.
3. Re-run benchmark.
