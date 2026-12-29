package io.github.hybledav;

import static org.junit.jupiter.api.Assertions.*;

import com.google.protobuf.Descriptors;
import com.google.protobuf.StringValue;

import io.github.hybledav.OpenZLNativeValidation.Batch;
import io.github.hybledav.OpenZLNativeValidation.Status;

import org.junit.jupiter.api.Test;

import java.util.Arrays;
import java.util.stream.IntStream;

class TestNativeValidation {
    private static final int CAPACITY = 1 << 20;

    private static StringValue message(int id) {
        return StringValue.of(("station-" + id + " precipitation ").repeat(160));
    }

    private static byte[] capture(int id, boolean stop) {
        var fields = new OpenZLStructuredProtoInputs();
        int tag =
                OpenZLStructuredProtoInputs.fieldTag(OpenZLStructuredProtoInputs.rootPathHash(), 1);
        fields.writeStringField(1, tag, message(id).getValue());
        if (stop) fields.writeStop();
        return fields.snapshot();
    }

    private static Batch evaluate(
            byte[][] samples, int[] sizes, byte[][] graphs, boolean disjoint) {
        return OpenZLNativeValidation.evaluate(
                samples,
                sizes,
                graphs,
                0,
                disjoint,
                StringValue.getDescriptor(),
                CAPACITY,
                CAPACITY * 8L,
                CAPACITY);
    }

    @Test
    void trainedGraphProducesCompleteBlocksOrExplicitUnsupportedStatus() {
        var type = StringValue.getDescriptor();
        OpenZLProtobuf.registerSchema(type);
        byte[][] fit =
                IntStream.range(1, 26).mapToObj(i -> capture(i, true)).toArray(byte[][]::new);
        var options = new TrainOptions();
        options.maxTimeSecs = 1;
        options.maxNumCandidates = 1;
        byte[] graph = OpenZLStructuredProtobuf.train(fit, options, type)[0];
        byte[][] pool = {null, graph.clone()};
        // Distinct observations may contain the same message, even across partitions.
        int[] indices = {1, 41, 41};
        var sizes = Arrays.stream(indices).map(i -> message(i).getSerializedSize()).toArray();
        var samples = Arrays.stream(indices).mapToObj(i -> capture(i, true)).toArray(byte[][]::new);
        var batch = evaluate(samples, sizes, pool, true);
        if (!System.getProperty("os.name").startsWith("Linux")) {
            assertEquals(Status.UNSUPPORTED_PLATFORM, batch.status);
            assertTrue(batch.pairs.isEmpty());
            return;
        }
        assertEquals(Status.VALID, batch.status);
        assertEquals(6, batch.pairs.size());
        assertEquals(3, batch.pairs.stream().filter(p -> p.referenceFirst).count());
        for (var probe : batch.probes) {
            long bytes = 0;
            for (int i = 0; i < samples.length; i++) {
                byte[] frame =
                        OpenZLStructuredProtobuf.compressSample(
                                samples[i], pool[probe.index], type);
                assertArrayEquals(
                        message(indices[i]).toByteArray(),
                        OpenZLStructuredProtobuf.decompress(frame, type));
                bytes += frame.length;
            }
            assertEquals(bytes, probe.bytes);
        }
        for (var row : batch.pairs) {
            assertEquals(33, row.challenger.operations);
            assertEquals(row.reference.operations, row.challenger.operations);
            assertTrue(row.reference.encodeCpuNanos > 0 && row.challenger.decodeWallNanos > 0);
        }
        var summary = batch.summarize().get(0);
        assertEquals(6, summary.encodeCpu.count);
        assertTrue(Double.isFinite(summary.decodeWall.variance));
        assertTrue(summary.pairedEncodeCpuRatio.min > 0);
        assertTrue(batch.matchesGraphs(pool));
        pool[1][0] ^= 1;
        batch.graphIdentity(1)[0] ^= 1;
        assertFalse(batch.matchesGraphs(pool));
        assertTrue(batch.matchesGraph(1, graph));
        assertThrows(UnsupportedOperationException.class, batch.pairs::clear);
    }

    @Test
    void malformedControlsCannotProvideAnyTiming() {
        var type = StringValue.getDescriptor();
        OpenZLProtobuf.registerSchema(type);
        byte[][] samples = {capture(1, true), capture(2, false)};
        int[] sizes = {message(1).getSerializedSize(), message(2).getSerializedSize()};
        byte[][] graphs = {null, {1}};
        var b = evaluate(samples, sizes, graphs, true);
        assertEquals(
                System.getProperty("os.name").startsWith("Linux")
                        ? Status.INVALID_INPUT
                        : Status.UNSUPPORTED_PLATFORM,
                b.status);
        assertTrue(b.pairs.isEmpty());
        assertThrows(IllegalStateException.class, b::summarize);
        // The standalone decoder still accepts frames from earlier producers.
        var frame = OpenZLStructuredProtobuf.compressSample(samples[1], null, type);
        assertArrayEquals(
                message(2).toByteArray(), OpenZLStructuredProtobuf.decompress(frame, type));
        assertThrows(IllegalArgumentException.class, () -> evaluate(samples, sizes, graphs, false));
        assertThrows(
                IllegalArgumentException.class,
                () -> evaluate(samples, sizes, new byte[][] {null, {1}, {1}}, true));
    }

    @Test
    void refusesConflictingDescriptorWithSameMessageName() throws Exception {
        var type = StringValue.getDescriptor();
        OpenZLProtobuf.registerSchema(type);
        var replacement = type.getFile().toProto().toBuilder();
        replacement.getMessageTypeBuilder(type.getIndex()).getFieldBuilder(0).setNumber(2);
        var conflict =
                Descriptors.FileDescriptor.buildFrom(
                                replacement.build(), new Descriptors.FileDescriptor[0])
                        .findMessageTypeByName(type.getName());
        assertEquals(type.getFullName(), conflict.getFullName());
        byte[][] samples = {capture(1, true), capture(2, true)};
        int[] sizes = {message(1).getSerializedSize(), message(2).getSerializedSize()};
        assertThrows(
                IllegalArgumentException.class,
                () ->
                        OpenZLNativeValidation.evaluate(
                                samples,
                                sizes,
                                new byte[][] {null, {1}},
                                0,
                                true,
                                conflict,
                                CAPACITY,
                                8L * CAPACITY,
                                CAPACITY));
    }

    @Test
    void validatesEveryClockAndComputesSampleVariance() {
        byte[][] graphs = {null, {1}};
        long[] header = {0x5A4C4556L, 1, 0, 2, 0, 16, 6, 2, 6, 0, 0, 32, 0, 1, 0, 28, 0};
        long[] words = Arrays.copyOf(header, header.length + 19 * 6);
        for (int i = 0; i < 6; i++) {
            long[] row = {
                1, i, i % 2, 0, 32, 0, 32, 32, 32, 64, 64, 0, 28, 0, 32, (i + 1) * 32, 64, 256, 128
            };
            System.arraycopy(row, 0, words, header.length + 19 * i, row.length);
        }
        var stats = OpenZLNativeValidation.parse(words, graphs, 2, 0).summarize().get(0).encodeCpu;
        assertEquals(3.5, stats.median);
        assertEquals(3.5, stats.variance);
        assertEquals(2.5, stats.iqr);
        assertEquals(1.5, stats.mad);
        for (int i : new int[] {7, 8, 9, 10, 15, 16, 17, 18}) {
            for (long invalid : new long[] {-1, 0}) {
                var bad = words.clone();
                bad[header.length + i] = invalid;
                assertThrows(
                        IllegalStateException.class,
                        () -> OpenZLNativeValidation.parse(bad, graphs, 2, 0));
            }
        }
        // A late invalid arm must invalidate the entire batch, including earlier complete pairs.
        for (int i : new int[] {7, 8, 15, 16}) {
            int cpu = header.length + 5 * 19 + i;
            var bad = words.clone();
            bad[cpu] = bad[cpu + 2] + 1;
            assertThrows(
                    IllegalStateException.class,
                    () -> OpenZLNativeValidation.parse(bad, graphs, 2, 0));
            bad[cpu] = bad[cpu + 2];
            assertEquals(6, OpenZLNativeValidation.parse(bad, graphs, 2, 0).pairs.size());
        }
        words[2] = Status.TIMER_FAILURE.ordinal();
        assertThrows(
                IllegalStateException.class,
                () -> OpenZLNativeValidation.parse(words, graphs, 2, 0));
    }
}
