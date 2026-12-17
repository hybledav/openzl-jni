package io.github.hybledav;

import static org.junit.jupiter.api.Assertions.*;

import java.nio.charset.StandardCharsets;
import java.util.Map;
import org.junit.jupiter.api.Test;

class TestCompressorSerialRoundTrip {

    @Test
    void serialProfileRoundTrip() {
        byte[] payload = "serial-graph-roundtrip".getBytes(StandardCharsets.UTF_8);
        try (OpenZLCompressor compressor = new OpenZLCompressor()) {
            compressor.configureProfile(OpenZLProfile.SERIAL, Map.of());
            byte[] compressed = compressor.compress(payload);
            assertNotNull(compressed);
            byte[] restored = compressor.decompress(compressed);
            assertArrayEquals(payload, restored);
        }
    }

    @Test
    void largeArrayOutputsSurviveScratchReleaseAndCompressorReuse() {
        byte[] serial = new byte[2 * 1024 * 1024];
        long[] numeric = new long[serial.length / Long.BYTES];
        for (int i = 0; i < serial.length; i++) {
            serial[i] = (byte) i;
        }
        for (int i = 0; i < numeric.length; i++) {
            numeric[i] = i;
        }

        byte[] serialFrame;
        try (var compressor = new OpenZLCompressor()) {
            serialFrame = compressor.compress(serial);
            assertArrayEquals(serial, compressor.decompress(serialFrame));
        }
        try (var compressor = new OpenZLCompressor(OpenZLGraph.NUMERIC)) {
            assertArrayEquals(numeric, compressor.decompressLongs(compressor.compressLongs(numeric)));
            compressor.reset();
            assertArrayEquals(new long[] {3, 5}, compressor.decompressLongs(compressor.compressLongs(new long[] {3, 5})));
            assertArrayEquals(serial, compressor.decompress(serialFrame));
        }
    }
}
