package io.github.hybledav;

import static org.junit.jupiter.api.Assertions.*;

import java.nio.ByteBuffer;
import java.util.List;
import java.util.OptionalLong;
import org.junit.jupiter.api.Test;

class TestCompressionInfoGuards {

    @Test
    void dataFlavorMappingIncludesFallback() {
        assertEquals(OpenZLCompressionInfo.DataFlavor.SERIAL, OpenZLCompressionInfo.DataFlavor.fromNative(1));
        assertEquals(OpenZLCompressionInfo.DataFlavor.STRUCT, OpenZLCompressionInfo.DataFlavor.fromNative(2));
        assertEquals(OpenZLCompressionInfo.DataFlavor.NUMERIC, OpenZLCompressionInfo.DataFlavor.fromNative(4));
        assertEquals(OpenZLCompressionInfo.DataFlavor.STRING, OpenZLCompressionInfo.DataFlavor.fromNative(8));
        assertEquals(OpenZLCompressionInfo.DataFlavor.UNKNOWN, OpenZLCompressionInfo.DataFlavor.fromNative(999));
    }

    @Test
    void elementCountEmptyWhenNegative() {
        OpenZLCompressionInfo info = new OpenZLCompressionInfo(
                100,
                10,
                OpenZLGraph.ZSTD,
                OpenZLCompressionInfo.DataFlavor.SERIAL,
                -1,
                1, List.of());
        assertEquals(OptionalLong.empty(), info.elementCount());
    }

    @Test
    void elementCountPresentWhenNonNegative() {
        OpenZLCompressionInfo info = new OpenZLCompressionInfo(
                100,
                10,
                OpenZLGraph.ZSTD,
                OpenZLCompressionInfo.DataFlavor.SERIAL,
                42,
                1, List.of());
        assertEquals(OptionalLong.of(42), info.elementCount());
    }

    @Test
    void compressionRatioZeroWhenOriginalZero() {
        OpenZLCompressionInfo info = new OpenZLCompressionInfo(
                0,
                10,
                OpenZLGraph.ZSTD,
                OpenZLCompressionInfo.DataFlavor.SERIAL,
                0,
                1, List.of());
        assertEquals(0.0d, info.compressionRatio());
    }

    @Test
    void toStringIncludesElementCount() {
        OpenZLCompressionInfo info = new OpenZLCompressionInfo(
                100,
                10,
                OpenZLGraph.ZSTD,
                OpenZLCompressionInfo.DataFlavor.NUMERIC,
                12,
                3, List.of());
        String rendered = info.toString();
        assertTrue(rendered.contains("elements=12"));
        assertTrue(rendered.contains("version=3"));
    }

    @Test
    void toStringHandlesUnknownElementCount() {
        OpenZLCompressionInfo info = new OpenZLCompressionInfo(
                50,
                5,
                OpenZLGraph.ZSTD,
                OpenZLCompressionInfo.DataFlavor.STRING,
                -1,
                2, List.of());
        assertTrue(info.toString().contains("elements=n/a"));
        assertEquals(2, info.formatVersion());
    }

    @Test
    void reportsMixedOutputsAndTheWholeDecodedPayloadOnBothPaths() {
        byte[] serial = {7};
        byte[] strings = {1, 2, 3, 4};
        int[] lengths = {1, 0, 3};
        int[] numbers = {10, 20, 30, 40};
        long originalSize = serial.length + strings.length + numbers.length * Integer.BYTES;

        try (var compressor = new OpenZLCompressor(OpenZLGraph.GENERIC)) {
            byte[] frame = compressor.compressInputs(
                    TypedInput.serial(serial), TypedInput.strings(strings, lengths), TypedInput.ints(numbers));
            var direct = ByteBuffer.allocateDirect(frame.length + 3);
            direct.position(3);
            direct.put(frame).flip().position(3);

            for (var info : List.of(compressor.inspect(frame), compressor.inspect(direct.asReadOnlyBuffer()))) {
                assertEquals(originalSize, info.originalSize());
                assertEquals(frame.length, info.compressedSize());
                assertEquals((double) frame.length / originalSize, info.compressionRatio());
                assertEquals(OpenZLGraph.UNKNOWN, info.graph());
                assertEquals(OpenZLCompressionInfo.DataFlavor.MIXED, info.flavor());
                assertEquals(OptionalLong.empty(), info.elementCount());
                var outputs = info.outputs();
                assertEquals(3, outputs.size());
                assertOutput(outputs.get(0), OpenZLCompressionInfo.DataFlavor.SERIAL, 1, OptionalLong.of(1));
                assertOutput(outputs.get(1), OpenZLCompressionInfo.DataFlavor.STRING, 4, OptionalLong.of(3));
                assertOutput(outputs.get(2), OpenZLCompressionInfo.DataFlavor.NUMERIC, 16, OptionalLong.empty());
            }
        }
    }

    private static void assertOutput(OpenZLCompressionInfo.OutputInfo output, OpenZLCompressionInfo.DataFlavor flavor,
            long decodedSize, OptionalLong count) {
        assertEquals(flavor, output.flavor());
        assertEquals(decodedSize, output.decodedSize());
        assertEquals(count, output.elementCount());
    }
}
