package io.github.hybledav.bench.protobuf;

import com.google.protobuf.Descriptors;
import io.github.hybledav.OpenZLProtobuf;
import io.github.hybledav.TrainOptions;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Locale;
import java.util.List;

final class OpenZLTrainer {
    private static final int WARMUP_ITERATIONS = 3;
    private static final int MEASURE_ITERATIONS = 10;
    private static final int EVALUATION_SAMPLE_COUNT = 8;
    private static final String SELECTOR_MODE =
            System.getProperty("bench.openzl.selector", "diverse").trim().toLowerCase(Locale.ROOT);
    private static final double MIN_COMPETITIVE_RATIO =
            Double.parseDouble(System.getProperty("bench.openzl.min.ratio", "1.0"));
    private static final long MAX_ENCODE_MICROS =
            Long.getLong("bench.openzl.max.encode.us", -1L);
    private static final long MAX_DECODE_MICROS =
            Long.getLong("bench.openzl.max.decode.us", -1L);
    private static final long MAX_TOTAL_MICROS =
            Long.getLong("bench.openzl.max.total.us", -1L);
    private static final long EXPECTED_TOTAL_MICROS =
            Long.getLong("bench.openzl.expected.total.us", -1L);
    private static final long EXPECTED_TOLERANCE_MICROS =
            Long.getLong("bench.openzl.expected.tolerance.us", -1L);

    private OpenZLTrainer() {}

    static TrainingResult trainCandidateCodecs(Descriptors.Descriptor descriptor,
                                                byte[][] trainingSamples,
                                                TrainOptions options,
                                                int maxCandidates) {
        if (!"diverse".equals(SELECTOR_MODE) && !"thresholds".equals(SELECTOR_MODE)) {
            throw new IllegalArgumentException("bench.openzl.selector must be diverse or thresholds");
        }
        if (!Double.isFinite(MIN_COMPETITIVE_RATIO) || MIN_COMPETITIVE_RATIO < 0) {
            throw new IllegalArgumentException("bench.openzl.min.ratio must be finite and nonnegative");
        }
        String messageType = descriptor.getFullName();
        long fitStart = System.nanoTime();
        byte[][] trained = OpenZLProtobuf.train(trainingSamples, OpenZLProtobuf.Protocol.PROTO, options, messageType);
        long fitNanos = System.nanoTime() - fitStart;
        if (trained == null || trained.length == 0) {
            throw new IllegalStateException("OpenZL training returned no compressors");
        }

        long selectionStart = System.nanoTime();
        byte[][] evaluationSamples = selectEvaluationSamples(trainingSamples, EVALUATION_SAMPLE_COUNT);
        List<OpenZLCandidate> evaluated = new ArrayList<>(trained.length);
        for (int i = 0; i < trained.length; i++) {
            byte[] compressor = trained[i];
            CandidateMetrics metrics = benchmarkCandidate(compressor, evaluationSamples, descriptor);
            evaluated.add(new OpenZLCandidate("openzl-trained-" + i, compressor,
                    metrics.encodeNanos, metrics.decodeNanos, metrics.ratio));
        }

        boolean thresholds = "thresholds".equals(SELECTOR_MODE);
        List<OpenZLCandidate> viable = thresholds ? filterByThresholds(evaluated) : filterByMinRatio(evaluated);
        String constraints = "configured selection constraints satisfied";
        if (viable.isEmpty() && thresholds) {
            viable = filterByMinRatio(evaluated);
            constraints = "relaxed latency thresholds (minimum ratio retained)";
        }
        if (viable.isEmpty()) {
            viable = evaluated;
            constraints = thresholds ? "relaxed latency thresholds and minimum ratio" : "relaxed minimum ratio";
        }
        List<OpenZLCandidate> selected;
        if (trained.length == 1) {
            selected = new ArrayList<>(1);
            addUniqueWithName(selected, viable.get(0), "openzl-trained");
        } else {
            selected = thresholds ? selectThresholdCandidates(viable, maxCandidates)
                    : selectDiverseCandidates(viable, maxCandidates);
        }
        if (thresholds && EXPECTED_TOTAL_MICROS > 0 && EXPECTED_TOLERANCE_MICROS > 0
                && viable.stream().noneMatch(OpenZLTrainer::withinTargetLatency)) {
            constraints += "; no candidate within target latency tolerance";
        }
        List<OpenZLTrainedCodec> codecs = new ArrayList<>(selected.size());
        for (OpenZLCandidate candidate : selected) {
            codecs.add(new OpenZLTrainedCodec(candidate.name, messageType, candidate.bytes));
        }
        return new TrainingResult(codecs, selected, fitNanos, System.nanoTime() - selectionStart,
                evaluated.size(), evaluationSamples.length, constraints);
    }

    static final class TrainingResult {
        final List<OpenZLTrainedCodec> codecs;
        private final List<OpenZLCandidate> selected;
        final long fitNanos;
        final long selectionNanos;
        final int evaluatedCandidates;
        final int evaluationSamples;
        final String constraints;

        private TrainingResult(List<OpenZLTrainedCodec> codecs, List<OpenZLCandidate> selected,
                               long fitNanos, long selectionNanos, int evaluatedCandidates,
                               int evaluationSamples, String constraints) {
            this.codecs = List.copyOf(codecs);
            this.selected = List.copyOf(selected);
            this.fitNanos = fitNanos;
            this.selectionNanos = selectionNanos;
            this.evaluatedCandidates = evaluatedCandidates;
            this.evaluationSamples = evaluationSamples;
            this.constraints = constraints;
        }

        String selectionSummary() {
            StringBuilder out = new StringBuilder();
            for (OpenZLCandidate candidate : selected) {
                if (out.length() > 0) out.append("\n  ");
                out.append(String.format(Locale.ROOT, "%s: %dB compressor, %.1fus enc, %.1fus dec, %.2fx ratio",
                        candidate.name, candidate.bytes.length, candidate.encodeNanos / 1000.0,
                        candidate.decodeNanos / 1000.0, candidate.ratio));
            }
            return out.toString();
        }
    }

    private static byte[][] selectEvaluationSamples(byte[][] samples, int count) {
        if (samples.length <= count) {
            return samples;
        }
        byte[][] selected = new byte[count][];
        int maxIndex = samples.length - 1;
        for (int i = 0; i < count; i++) {
            int idx = (int) Math.round((double) i * maxIndex / Math.max(1, count - 1));
            selected[i] = samples[idx];
        }
        return selected;
    }

    private static CandidateMetrics benchmarkCandidate(byte[] compressor, byte[][] samples,
                                                       Descriptors.Descriptor descriptor) {
        long encodeNanosTotal = 0L;
        long decodeNanosTotal = 0L;
        long inputBytesTotal = 0L;
        long encodedBytesTotal = 0L;
        String messageType = descriptor.getFullName();

        for (byte[] sample : samples) {
            for (int i = 0; i < WARMUP_ITERATIONS; i++) {
                byte[] encoded = OpenZLProtobuf.convert(sample, OpenZLProtobuf.Protocol.PROTO,
                        OpenZLProtobuf.Protocol.ZL, compressor, messageType);
                if (encoded == null) throw new IllegalStateException("Candidate returned null during warmup");
                OpenZLProtobuf.convert(encoded, OpenZLProtobuf.Protocol.ZL,
                        OpenZLProtobuf.Protocol.PROTO, compressor, messageType);
            }

            byte[][] encoded = new byte[MEASURE_ITERATIONS][];
            long encodeStart = System.nanoTime();
            for (int i = 0; i < MEASURE_ITERATIONS; i++) {
                encoded[i] = OpenZLProtobuf.convert(sample, OpenZLProtobuf.Protocol.PROTO,
                        OpenZLProtobuf.Protocol.ZL, compressor, messageType);
            }
            encodeNanosTotal += System.nanoTime() - encodeStart;
            for (byte[] frame : encoded) {
                if (frame == null) throw new IllegalStateException("Candidate returned null during measured encode");
                inputBytesTotal += sample.length;
                encodedBytesTotal += frame.length;
            }

            byte[][] decoded = new byte[MEASURE_ITERATIONS][];
            long decodeStart = System.nanoTime();
            for (int i = 0; i < MEASURE_ITERATIONS; i++) {
                decoded[i] = OpenZLProtobuf.convert(encoded[i], OpenZLProtobuf.Protocol.ZL,
                        OpenZLProtobuf.Protocol.PROTO, compressor, messageType);
            }
            decodeNanosTotal += System.nanoTime() - decodeStart;
            for (byte[] reply : decoded) {
                BenchmarkRunner.verifyDecoded(descriptor, sample, reply, "Candidate selection round trip failed");
            }
        }

        long measuredCalls = (long) samples.length * MEASURE_ITERATIONS;
        return new CandidateMetrics(encodeNanosTotal / measuredCalls, decodeNanosTotal / measuredCalls,
                encodedBytesTotal > 0 ? (double) inputBytesTotal / encodedBytesTotal : 1.0);
    }

    /**
     * Selects diverse candidates covering different performance trade-offs:
     * - fastest-encode: best for write-heavy workloads
     * - fastest-decode: best for read-heavy workloads
     * - best-ratio: best for storage-constrained scenarios
     * - balanced: good overall performance (geometric mean of normalized metrics)
     * - speed-optimized: best combined encode+decode speed
     */
    private static List<OpenZLCandidate> selectDiverseCandidates(List<OpenZLCandidate> viable,
                                                                    int maxCandidates) {

        List<OpenZLCandidate> selected = new ArrayList<>();

        // Find best in each category
        OpenZLCandidate fastestEncode = null;
        OpenZLCandidate fastestDecode = null;
        OpenZLCandidate bestRatio = null;
        OpenZLCandidate balanced = null;
        OpenZLCandidate speedOptimized = null;

        // Compute normalization bounds
        long minEncode = Long.MAX_VALUE, maxEncode = 0;
        long minDecode = Long.MAX_VALUE, maxDecode = 0;
        double minRatio = Double.MAX_VALUE, maxRatio = 0;

        for (OpenZLCandidate c : viable) {
            if (c.encodeNanos < minEncode) minEncode = c.encodeNanos;
            if (c.encodeNanos > maxEncode) maxEncode = c.encodeNanos;
            if (c.decodeNanos < minDecode) minDecode = c.decodeNanos;
            if (c.decodeNanos > maxDecode) maxDecode = c.decodeNanos;
            if (c.ratio < minRatio) minRatio = c.ratio;
            if (c.ratio > maxRatio) maxRatio = c.ratio;
        }

        double bestBalancedScore = -1;
        double bestSpeedScore = -1;

        for (OpenZLCandidate c : viable) {
            // Fastest encode
            if (fastestEncode == null || c.encodeNanos < fastestEncode.encodeNanos) {
                fastestEncode = c;
            }
            // Fastest decode
            if (fastestDecode == null || c.decodeNanos < fastestDecode.decodeNanos) {
                fastestDecode = c;
            }
            // Best ratio
            if (bestRatio == null || c.ratio > bestRatio.ratio) {
                bestRatio = c;
            }

            // Balanced score (geometric mean of normalized metrics, higher is better)
            double encodeNorm = (maxEncode > minEncode)
                    ? 1.0 - (double)(c.encodeNanos - minEncode) / (maxEncode - minEncode)
                    : 1.0;
            double decodeNorm = (maxDecode > minDecode)
                    ? 1.0 - (double)(c.decodeNanos - minDecode) / (maxDecode - minDecode)
                    : 1.0;
            double ratioNorm = (maxRatio > minRatio)
                    ? (c.ratio - minRatio) / (maxRatio - minRatio)
                    : 1.0;

            // Balanced: equal weight to all three
            double balancedScore = Math.pow(encodeNorm * decodeNorm * ratioNorm, 1.0/3.0);
            if (balancedScore > bestBalancedScore) {
                bestBalancedScore = balancedScore;
                balanced = c;
            }

            // Speed-optimized: prioritize encode+decode speed
            double speedScore = Math.pow(encodeNorm * decodeNorm, 0.5);
            if (speedScore > bestSpeedScore) {
                bestSpeedScore = speedScore;
                speedOptimized = c;
            }
        }

        // Add candidates with meaningful names, avoiding duplicates
        addUniqueWithName(selected, fastestEncode, "openzl-trained-fast-enc");
        addUniqueWithName(selected, fastestDecode, "openzl-trained-fast-dec");
        addUniqueWithName(selected, bestRatio, "openzl-trained-best-ratio");
        addUniqueWithName(selected, balanced, "openzl-trained-balanced");
        addUniqueWithName(selected, speedOptimized, "openzl-trained-speed");

        // Trim to maxCandidates if needed
        if (maxCandidates > 0 && selected.size() > maxCandidates) {
            return new ArrayList<>(selected.subList(0, maxCandidates));
        }
        return selected;
    }

    private static List<OpenZLCandidate> selectThresholdCandidates(List<OpenZLCandidate> viable,
                                                                   int maxCandidates) {

        List<OpenZLCandidate> selected = new ArrayList<>();

        OpenZLCandidate bestRatio = null;
        OpenZLCandidate fastestTotal = null;
        OpenZLCandidate nearestLatency = null;
        double nearestDistance = Double.POSITIVE_INFINITY;

        for (OpenZLCandidate c : viable) {
            if (bestRatio == null || c.ratio > bestRatio.ratio) {
                bestRatio = c;
            }

            if (fastestTotal == null || totalNanos(c) < totalNanos(fastestTotal)) {
                fastestTotal = c;
            }

            if (EXPECTED_TOTAL_MICROS > 0) {
                double distance = Math.abs(totalNanos(c) / 1_000.0 - EXPECTED_TOTAL_MICROS);
                if (!withinTargetLatency(c)) {
                    continue;
                }
                if (nearestLatency == null || distance < nearestDistance
                        || (distance == nearestDistance && c.ratio > nearestLatency.ratio)) {
                    nearestLatency = c;
                    nearestDistance = distance;
                }
            }
        }

        addUniqueWithName(selected, nearestLatency, "openzl-trained-target-latency");
        addUniqueWithName(selected, bestRatio, "openzl-trained-threshold-best-ratio");
        addUniqueWithName(selected, fastestTotal, "openzl-trained-threshold-fastest");

        if (maxCandidates > 0 && selected.size() > maxCandidates) {
            return new ArrayList<>(selected.subList(0, maxCandidates));
        }
        return selected;
    }

    private static List<OpenZLCandidate> filterByThresholds(List<OpenZLCandidate> candidates) {
        List<OpenZLCandidate> filtered = new ArrayList<>();
        for (OpenZLCandidate c : candidates) {
            if (c.ratio < MIN_COMPETITIVE_RATIO) {
                continue;
            }
            double encodeMicros = c.encodeNanos / 1_000.0;
            double decodeMicros = c.decodeNanos / 1_000.0;
            double totalMicros = totalNanos(c) / 1_000.0;
            if (MAX_ENCODE_MICROS > 0 && encodeMicros > MAX_ENCODE_MICROS) {
                continue;
            }
            if (MAX_DECODE_MICROS > 0 && decodeMicros > MAX_DECODE_MICROS) {
                continue;
            }
            if (MAX_TOTAL_MICROS > 0 && totalMicros > MAX_TOTAL_MICROS) {
                continue;
            }
            filtered.add(c);
        }
        return filtered;
    }

    private static List<OpenZLCandidate> filterByMinRatio(List<OpenZLCandidate> candidates) {
        List<OpenZLCandidate> viable = new ArrayList<>();
        for (OpenZLCandidate c : candidates) {
            if (c.ratio >= MIN_COMPETITIVE_RATIO) {
                viable.add(c);
            }
        }
        return viable;
    }

    private static boolean withinTargetLatency(OpenZLCandidate candidate) {
        return EXPECTED_TOLERANCE_MICROS <= 0
                || Math.abs(totalNanos(candidate) / 1_000.0 - EXPECTED_TOTAL_MICROS) <= EXPECTED_TOLERANCE_MICROS;
    }

    private static long totalNanos(OpenZLCandidate candidate) {
        return candidate.encodeNanos + candidate.decodeNanos;
    }

    private static void addUniqueWithName(List<OpenZLCandidate> target,
                                          OpenZLCandidate candidate,
                                          String name) {
        if (candidate == null) return;

        // Check if this exact compressor is already added
        for (OpenZLCandidate existing : target) {
            if (Arrays.equals(existing.bytes, candidate.bytes)) {
                return; // Already have this compressor
            }
        }

        target.add(new OpenZLCandidate(name, candidate.bytes,
                candidate.encodeNanos, candidate.decodeNanos, candidate.ratio));
    }

    private static final class CandidateMetrics {
        final long encodeNanos;
        final long decodeNanos;
        final double ratio;

        CandidateMetrics(long encodeNanos, long decodeNanos, double ratio) {
            this.encodeNanos = encodeNanos;
            this.decodeNanos = decodeNanos;
            this.ratio = ratio;
        }
    }

    private static final class OpenZLCandidate {
        final String name;
        final byte[] bytes;
        final long encodeNanos;
        final long decodeNanos;
        final double ratio;

        OpenZLCandidate(String name, byte[] bytes, long encodeNanos, long decodeNanos, double ratio) {
            this.name = name;
            this.bytes = bytes;
            this.encodeNanos = encodeNanos;
            this.decodeNanos = decodeNanos;
            this.ratio = ratio;
        }
    }
}
