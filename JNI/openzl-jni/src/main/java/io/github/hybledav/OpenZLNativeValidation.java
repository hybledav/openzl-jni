package io.github.hybledav;

import com.google.protobuf.Descriptors;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Objects;

/**
 * Measures structured compression and typed decompression using native thread CPU and wall clocks.
 * Use trusted snapshots, graphs and descriptors. Codec costs exclude transport and Java
 * reconstruction. The current backend returns UNSUPPORTED_PLATFORM outside Linux.
 */
public final class OpenZLNativeValidation {
    public static final int BLOCKS = 6, MAX_SAMPLES = 500, MAX_GRAPHS = 130;
    static final long MAGIC, VERSION;
    public static final long MAX_SNAPSHOT_BYTES, MAX_GRAPH_BYTES;

    // javac -h emits different long literal suffixes on Windows and Unix. Keep these Java
    // values out of the generated C header without changing their types or arithmetic.
    static {
        MAGIC = 0x5A4C4556L;
        VERSION = 1L;
        MAX_SNAPSHOT_BYTES = 64L << 20;
        MAX_GRAPH_BYTES = 16L << 20;
    }

    private OpenZLNativeValidation() {}

    public enum Status {
        VALID,
        GRAPH_REJECTED,
        RAW_FALLBACK,
        UNSUPPORTED_ROUTE,
        TIMER_FAILURE,
        INVARIANT_FAILURE,
        BUDGET_EXCEEDED,
        INVALID_INPUT,
        BACKEND_FAILURE,
        UNSUPPORTED_PLATFORM;

        static Status decode(long n) {
            if (n < 0 || n >= values().length)
                throw new IllegalStateException("unknown native validation status");
            return values()[(int) n];
        }
    }

    /**
     * Evaluate serialized graphs on the same validation partition. Inputs must remain immutable
     * during this call. Registration and copying are outside all timed intervals. Checks compare
     * decoded typed lanes with the supplied snapshots and reconstructed messages with the default
     * graph's canonical output. Original Protobuf bytes and fitting records are unavailable here.
     * The caller must establish the partition independently.
     *
     * @param snapshots complete structured snapshots with explicit message terminators
     * @param protobufSizes corresponding serialized lengths, used to check fallback
     * @param graphs null default at index zero followed by unique serialized graphs
     * @param incumbent reference index, either zero or one
     * @param disjointValidation caller confirms that validation positions were excluded from
     *     fitting
     * @param descriptor registered message type
     * @param maxWireBytes per-message reconstructed wire size limit
     * @param maxWorkingBytes reconstruction budget, excluding native codec-internal allocations
     * @param maxPackedBytes capacity of the caller's typed receive workspace
     * @return an immutable batch with no timing rows on failure
     * @throws IllegalArgumentException for invalid graph, partition or budget arguments
     */
    public static Batch evaluate(
            byte[][] snapshots,
            int[] protobufSizes,
            byte[][] graphs,
            int incumbent,
            boolean disjointValidation,
            Descriptors.Descriptor descriptor,
            int maxWireBytes,
            long maxWorkingBytes,
            int maxPackedBytes) {
        Objects.requireNonNull(snapshots, "snapshots");
        Objects.requireNonNull(protobufSizes, "protobufSizes");
        Objects.requireNonNull(graphs, "graphs");
        Objects.requireNonNull(descriptor, "descriptor");
        if (snapshots.length != protobufSizes.length
                || snapshots.length < 2
                || snapshots.length > MAX_SAMPLES
                || graphs.length < 2
                || graphs.length > MAX_GRAPHS
                || graphs[0] != null
                || incumbent < 0
                || incumbent > 1
                || incumbent >= graphs.length
                || !disjointValidation
                || maxWireBytes < 0
                || maxWorkingBytes < 0
                || maxPackedBytes < 4
                || maxPackedBytes > maxWorkingBytes) {
            throw new IllegalArgumentException("native validation input/budget");
        }
        long bytes = 0, wire = 0, graphBytes = 0;
        for (int i = 0; i < snapshots.length; i++) {
            byte[] sample = Objects.requireNonNull(snapshots[i], "sample");
            if (sample.length < 16
                    || protobufSizes[i] < 0
                    || protobufSizes[i] > maxWireBytes
                    || sample.length > MAX_SNAPSHOT_BYTES - bytes
                    || protobufSizes[i] > MAX_SNAPSHOT_BYTES - wire)
                throw new IllegalArgumentException("validation snapshot/expected wire cap");
            bytes += sample.length;
            wire += protobufSizes[i];
        }
        for (int i = 1; i < graphs.length; i++) {
            byte[] graph = Objects.requireNonNull(graphs[i], "graph");
            if (graph.length == 0 || graph.length > MAX_GRAPH_BYTES - graphBytes)
                throw new IllegalArgumentException("validation serialized graph cap");
            graphBytes += graph.length;
            for (int j = 1; j < i; j++)
                if (Arrays.equals(graph, graphs[j]))
                    throw new IllegalArgumentException("duplicate validation graph identity");
        }
        // Bind native input graph identities to the eventual decision. No caller-owned
        // graph array/element is retained after this call.
        byte[][] ownedGraphs = cloneGraphs(graphs);
        // Verify the full schema before dispatch by name.
        OpenZLProtobuf.registerSchema(descriptor);
        OpenZLNative.load();
        long[] raw =
                evaluateNative(
                        snapshots,
                        protobufSizes,
                        ownedGraphs,
                        incumbent,
                        disjointValidation,
                        descriptor.getFullName(),
                        maxWireBytes,
                        maxWorkingBytes,
                        maxPackedBytes);
        return parse(raw, ownedGraphs, snapshots.length, incumbent);
    }

    private static byte[][] cloneGraphs(byte[][] graphs) {
        byte[][] copy = new byte[graphs.length][];
        for (int i = 0; i < graphs.length; i++)
            copy[i] = graphs[i] == null ? null : graphs[i].clone();
        return copy;
    }

    private static native long[] evaluateNative(
            byte[][] snapshots,
            int[] sizes,
            byte[][] graphs,
            int incumbent,
            boolean disjoint,
            String descriptor,
            int maxWire,
            long maxWorking,
            int maxPacked);

    /** Untimed check for one graph. Missing counters are -1. */
    public static final class Probe {
        public final int index;
        public final Status status;
        public final long bytes, fallbacks;

        private Probe(int i, Status s, long b, long f) {
            index = i;
            status = s;
            bytes = b;
            fallbacks = f;
        }
    }

    /** Bytes for one pass and cumulative clock readings across all operations in one block. */
    public static final class Stats {
        public final Status status;
        public final long bytes,
                fallbacks,
                operations,
                encodeCpuNanos,
                decodeCpuNanos,
                encodeWallNanos,
                decodeWallNanos;

        private Stats(long[] a, int i) {
            status = Status.decode(a[i]);
            bytes = a[i + 1];
            fallbacks = a[i + 2];
            operations = a[i + 3];
            encodeCpuNanos = a[i + 4];
            decodeCpuNanos = a[i + 5];
            encodeWallNanos = a[i + 6];
            decodeWallNanos = a[i + 7];
            if (status == Status.VALID) {
                if (bytes <= 0
                        || fallbacks != 0
                        || operations <= 0
                        || encodeCpuNanos <= 0
                        || decodeCpuNanos <= 0
                        || encodeWallNanos <= 0
                        || decodeWallNanos <= 0
                        || encodeCpuNanos > encodeWallNanos
                        || decodeCpuNanos > decodeWallNanos)
                    throw new IllegalStateException("invalid successful native observation");
            } else if (bytes != -1
                    || fallbacks != -1
                    || operations != -1
                    || encodeCpuNanos != -1
                    || decodeCpuNanos != -1
                    || encodeWallNanos != -1
                    || decodeWallNanos != -1) {
                throw new IllegalStateException("failure cannot use plausible zero metrics");
            }
        }

        private double metric(int type) {
            if (status != Status.VALID) throw new IllegalStateException("incomplete observation");
            switch (type) {
                case 0:
                    return (double) encodeCpuNanos / operations;
                case 1:
                    return (double) decodeCpuNanos / operations;
                case 2:
                    return (double) encodeWallNanos / operations;
                case 3:
                    return (double) decodeWallNanos / operations;
                default:
                    throw new IllegalArgumentException("metric");
            }
        }
    }

    /** A comparison between a challenger and the reference in one block. */
    public static final class Pair {
        public final int candidate, block;
        public final boolean referenceFirst;
        public final Stats reference, challenger;

        private Pair(int c, int b, boolean r, Stats a, Stats d) {
            candidate = c;
            block = b;
            referenceFirst = r;
            reference = a;
            challenger = d;
        }
    }

    /** Descriptive statistics across complete blocks. Variance uses the sample denominator. */
    public static final class Dispersion {
        public final int count;
        public final double median, mad, min, max, iqr, variance;

        private Dispersion(double[] x) {
            if (x.length != BLOCKS) throw new IllegalArgumentException("incomplete observations");
            double[] sorted = x.clone();
            Arrays.sort(sorted);
            for (double d : sorted)
                if (!Double.isFinite(d) || d < 0)
                    throw new IllegalStateException("nonfinite metric");
            count = sorted.length;
            median = quantile(sorted, .5);
            min = sorted[0];
            max = sorted[count - 1];
            double mean = Arrays.stream(sorted).average().orElseThrow();
            variance =
                    Arrays.stream(sorted).map(xi -> (xi - mean) * (xi - mean)).sum() / (count - 1);
            double[] deviations = new double[count];
            for (int i = 0; i < count; i++) deviations[i] = Math.abs(sorted[i] - median);
            Arrays.sort(deviations);
            mad = quantile(deviations, .5);
            iqr = quantile(sorted, .75) - quantile(sorted, .25);
        }

        // Linear interpolation at (N-1)*p, fixed definition; no outlier filtering.
        private static double quantile(double[] sorted, double p) {
            double index = (sorted.length - 1) * p;
            int lo = (int) index, hi = Math.min(lo + 1, sorted.length - 1);
            return sorted[lo] + (index - lo) * (sorted[hi] - sorted[lo]);
        }
    }

    /** Per-operation nanoseconds and paired challenger/reference CPU ratios. */
    public static final class CandidateSummary {
        public final int candidate;
        public final Dispersion encodeCpu, decodeCpu, encodeWall, decodeWall;
        public final Dispersion pairedEncodeCpuRatio, pairedDecodeCpuRatio;

        private CandidateSummary(int c, List<Pair> pairs) {
            candidate = c;
            double[][] values = new double[6][pairs.size()];
            for (int i = 0; i < pairs.size(); i++) {
                Pair p = pairs.get(i);
                for (int m = 0; m < 4; m++) values[m][i] = p.challenger.metric(m);
                values[4][i] = (double) p.challenger.encodeCpuNanos / p.reference.encodeCpuNanos;
                values[5][i] = (double) p.challenger.decodeCpuNanos / p.reference.decodeCpuNanos;
            }
            encodeCpu = new Dispersion(values[0]);
            decodeCpu = new Dispersion(values[1]);
            encodeWall = new Dispersion(values[2]);
            decodeWall = new Dispersion(values[3]);
            pairedEncodeCpuRatio = new Dispersion(values[4]);
            pairedDecodeCpuRatio = new Dispersion(values[5]);
        }
    }

    /** Complete observations with detached graph identities. */
    public static final class Batch {
        public final Status status;
        public final int samples, reference, passes;
        public final List<Probe> probes;
        public final List<Pair> pairs;
        private final byte[][] graphIdentity;

        private Batch(
                Status s,
                int n,
                int r,
                int p,
                List<Probe> probes,
                List<Pair> pairs,
                byte[][] ownedGraphs) {
            status = s;
            samples = n;
            reference = r;
            passes = p;
            this.probes = Collections.unmodifiableList(new ArrayList<>(probes));
            this.pairs = Collections.unmodifiableList(new ArrayList<>(pairs));
            graphIdentity = ownedGraphs; // detached before native call and never exposed
        }

        public byte[] graphIdentity(int index) {
            byte[] graph = graphIdentity[index];
            return graph == null ? null : graph.clone();
        }

        public boolean matchesGraphs(byte[][] graphs) {
            return Arrays.deepEquals(graphIdentity, graphs);
        }

        public boolean matchesGraph(int index, byte[] graph) {
            return Arrays.equals(graphIdentity[index], graph);
        }

        public List<CandidateSummary> summarize() {
            if (status != Status.VALID)
                throw new IllegalStateException("native round unavailable; no partial scoring");
            List<CandidateSummary> out = new ArrayList<>();
            for (Probe p : probes) {
                if (p.index == 0 || p.index == reference || p.status != Status.VALID) continue;
                List<Pair> group = new ArrayList<>();
                for (Pair row : pairs) if (row.candidate == p.index) group.add(row);
                if (group.isEmpty())
                    throw new IllegalStateException("missing candidate observations");
                out.add(new CandidateSummary(p.index, group));
            }
            return Collections.unmodifiableList(out);
        }
    }

    private static int small(long v, int min, int max) {
        if (v < min || v > max) throw new IllegalStateException("invalid batch count/index");
        return (int) v;
    }

    // Header (9 words), one probe per graph (4), then pairs (3 + 8 per arm).
    static Batch parse(long[] a, byte[][] ownedGraphs, int expectedSamples, int expectedReference) {
        int graphCount = ownedGraphs.length;
        if (a == null || a.length < 9 || a[0] != MAGIC || a[1] != VERSION || a[6] != BLOCKS)
            throw new IllegalStateException("native validation result header/version");
        Status status = Status.decode(a[2]);
        int samples = small(a[3], 0, MAX_SAMPLES),
                reference = small(a[4], -1, graphCount - 1),
                passes = small(a[5], 0, 32);
        if (samples != expectedSamples)
            throw new IllegalStateException("validation sample identity mismatch");
        int probeCount = small(a[7], 0, graphCount),
                pairCount = small(a[8], 0, graphCount * BLOCKS);
        if (a.length != 9L + 4L * probeCount + 19L * pairCount)
            throw new IllegalStateException("native result extent");
        int i = 9;
        List<Probe> probes = new ArrayList<>();
        List<Pair> pairs = new ArrayList<>();
        for (int n = 0; n < probeCount; n++, i += 4) {
            if (a[i] != n) throw new IllegalStateException("probe index mismatch");
            Status s = Status.decode(a[i + 1]);
            long bytes = a[i + 2], fallbacks = a[i + 3];
            if (s == Status.VALID
                    ? (bytes <= 0 || fallbacks != 0)
                    : s == Status.RAW_FALLBACK
                            ? (bytes <= 0 || fallbacks <= 0 || fallbacks > samples)
                            : (bytes != -1 || fallbacks != -1))
                throw new IllegalStateException("probe failure/extent");
            probes.add(new Probe(n, s, bytes, fallbacks));
        }
        if (status != Status.VALID) {
            if (pairCount != 0) throw new IllegalStateException("partial native batch");
            return new Batch(status, samples, reference, passes, probes, List.of(), ownedGraphs);
        }
        boolean[][] seen = new boolean[graphCount][BLOCKS];
        int[] counts = new int[graphCount], refFirst = new int[graphCount];
        for (int n = 0; n < pairCount; n++, i += 19) {
            int c = small(a[i], 1, graphCount - 1), b = small(a[i + 1], 0, BLOCKS - 1);
            if (c == reference || seen[c][b] || a[i + 2] < 0 || a[i + 2] > 1)
                throw new IllegalStateException("invalid pair identity");
            seen[c][b] = true;
            counts[c]++;
            if (a[i + 2] == 1) refFirst[c]++;
            Stats r = new Stats(a, i + 3), d = new Stats(a, i + 11);
            if (reference < 0
                    || reference >= probes.size()
                    || c >= probes.size()
                    || r.status != Status.VALID
                    || d.status != Status.VALID
                    || r.bytes != probes.get(reference).bytes
                    || d.bytes != probes.get(c).bytes
                    || r.operations != (long) samples * passes
                    || d.operations != r.operations)
                throw new IllegalStateException("incomparable native pair");
            pairs.add(new Pair(c, b, a[i + 2] == 1, r, d));
        }
        if (probeCount != graphCount
                || reference != expectedReference
                || reference < 0
                || passes != Math.max(1, (32 + samples - 1) / samples)
                || probes.get(0).status != Status.VALID
                || probes.get(reference).status != Status.VALID)
            throw new IllegalStateException("incomplete successful round");
        for (Probe p : probes)
            if (p.index != 0 && p.index != reference) {
                if (p.status == Status.VALID
                        && (counts[p.index] != BLOCKS || refFirst[p.index] != BLOCKS / 2))
                    throw new IllegalStateException("unbalanced candidate pair observations");
                if (p.status != Status.VALID
                        && p.status != Status.GRAPH_REJECTED
                        && p.status != Status.RAW_FALLBACK)
                    throw new IllegalStateException("unsupported probe in successful batch");
                if (p.status != Status.VALID && counts[p.index] != 0)
                    throw new IllegalStateException("scored rejected graph");
            }
        return new Batch(status, samples, reference, passes, probes, pairs, ownedGraphs);
    }
}
