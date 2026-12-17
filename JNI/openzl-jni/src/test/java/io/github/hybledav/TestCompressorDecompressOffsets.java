package io.github.hybledav;

import static org.junit.jupiter.api.Assertions.*;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import org.junit.jupiter.api.Test;

class TestCompressorDecompressOffsets {

    @Test
    void decompressIntoOffsetBuffer() {
        byte[] payload = "offset-roundtrip".getBytes(StandardCharsets.UTF_8);
        try (OpenZLCompressor compressor = new OpenZLCompressor()) {
            byte[] compressed = compressor.compress(payload);
            assertNotNull(compressed);

            byte[] target = new byte[payload.length + 10];
            Arrays.fill(target, (byte) 0x55);
            int offset = 5;
            int written = compressor.decompress(compressed, 0, compressed.length, target, offset, payload.length);
            assertEquals(payload.length, written);
            assertArrayEquals(payload, Arrays.copyOfRange(target, offset, offset + payload.length));
            for (int i = 0; i < offset; ++i) {
                assertEquals((byte) 0x55, target[i]);
            }
        }
    }

    @Test
    void arrayCodecsWriteOnlyTheProducedRangeBetweenDisjointSlices() {
        byte[] payload = "disjoint-slices".getBytes(StandardCharsets.UTF_8);
        int inputOffset = 5;
        int frameOffset = inputOffset + payload.length + 7;
        int frameCapacity = Math.toIntExact(OpenZLCompressor.maxCompressedSize(payload.length));
        int outputOffset = frameOffset + frameCapacity + 7;
        byte[] buffer = new byte[outputOffset + payload.length + 9];
        Arrays.fill(buffer, (byte) 0x55);
        System.arraycopy(payload, 0, buffer, inputOffset, payload.length);
        byte[] expected = buffer.clone();

        try (OpenZLCompressor compressor = new OpenZLCompressor()) {
            byte[] frame = compressor.compress(payload);
            int written = compressor.compress(buffer, inputOffset, payload.length, buffer, frameOffset, frameCapacity);
            assertEquals(frame.length, written);
            System.arraycopy(frame, 0, expected, frameOffset, written);
            assertArrayEquals(expected, buffer);

            int restored = compressor.decompress(buffer, frameOffset, written, buffer, outputOffset, payload.length + 4);
            assertEquals(payload.length, restored);
            System.arraycopy(payload, 0, expected, outputOffset, restored);
            assertArrayEquals(expected, buffer);
        }
    }

    @Test
    void pooledDecompressionRejectsOutputAboveLimitAndAllowsExactFit() {
        byte[] payload = "bounded direct round trip".getBytes(StandardCharsets.UTF_8);
        try (OpenZLCompressor compressor = new OpenZLCompressor();
                OpenZLBufferManager buffers = OpenZLBufferManager.builder().build()) {
            byte[] frame = compressor.compress(payload);
            ByteBuffer source = ByteBuffer.allocateDirect(frame.length + 4);
            source.position(2).put(frame).flip().position(2);
            int position = source.position();
            int limit = source.limit();

            assertThrows(IllegalArgumentException.class, () -> compressor.decompress(source, buffers, -1));
            int tooSmall = payload.length - 1;
            IllegalArgumentException rejected = assertThrows(IllegalArgumentException.class,
                    () -> compressor.decompress(source, buffers, tooSmall));
            assertEquals("Decompressed size " + payload.length + " exceeds limit " + tooSmall, rejected.getMessage());
            assertEquals(position, source.position());
            assertEquals(limit, source.limit());

            ByteBuffer result = compressor.decompress(source, buffers, payload.length);
            assertEquals(limit, source.position());
            assertEquals(payload.length, result.remaining());
            byte[] actual = new byte[result.remaining()];
            result.get(actual);
            assertArrayEquals(payload, actual);
            buffers.release(result);
        }
    }

    @Test
    void pooledDecompressionAllowsAnEmptyPayloadWithZeroLimit() {
        try (OpenZLCompressor compressor = new OpenZLCompressor();
                OpenZLBufferManager buffers = OpenZLBufferManager.builder().build()) {
            byte[] frame = compressor.compress(new byte[0]);
            ByteBuffer source = ByteBuffer.allocateDirect(frame.length).put(frame).flip();
            ByteBuffer result = compressor.decompress(source, buffers, 0);
            assertEquals(0, result.remaining());
            assertEquals(0, source.remaining());
            buffers.release(result);
        }
    }
}
