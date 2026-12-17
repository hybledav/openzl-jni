package io.github.hybledav;

import static org.junit.jupiter.api.Assertions.*;

import org.junit.jupiter.api.Test;

class TestOpenZLGraphMapping {

    @Test
    void knownIdMapsToGraph() {
        assertEquals(OpenZLGraph.ZSTD, OpenZLGraph.fromNativeId(OpenZLGraph.ZSTD.id()));
    }

    @Test
    void unknownIdDoesNotSelectACompressorGraph() {
        assertEquals(OpenZLGraph.UNKNOWN, OpenZLGraph.fromNativeId(9999));
        assertThrows(IllegalArgumentException.class, () -> new OpenZLCompressor(OpenZLGraph.UNKNOWN));
    }
}
