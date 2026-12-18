package io.github.hybledav.bench.protobuf;

import org.junit.jupiter.api.Test;

import java.nio.charset.StandardCharsets;
import java.util.List;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

class BenchmarkInputIdentityTest {
    @Test
    void rejectsUnknownPayloadModeBeforeUsingAnyDataset() {
        assertEquals("sao", ProtobufCodecBenchMain.payloadMode(" SAO "));
        assertEquals("dynamic", ProtobufCodecBenchMain.payloadMode("dynamic"));
        assertThrows(IllegalArgumentException.class, () -> ProtobufCodecBenchMain.payloadMode("saoo"));
        assertThrows(IllegalArgumentException.class, () -> ProtobufCodecBenchMain.payloadMode(""));
    }

    @Test
    void digestIncludesPayloadBoundariesAndOrder() throws Exception {
        String original = ProtobufCodecBenchMain.payloadSequenceDigest(List.of(bytes("ab"), bytes("c")));
        assertEquals(original, ProtobufCodecBenchMain.payloadSequenceDigest(List.of(bytes("ab"), bytes("c"))));
        assertNotEquals(original, ProtobufCodecBenchMain.payloadSequenceDigest(List.of(bytes("a"), bytes("bc"))));
        assertNotEquals(original, ProtobufCodecBenchMain.payloadSequenceDigest(List.of(bytes("c"), bytes("ab"))));
    }

    private static byte[] bytes(String value) {
        return value.getBytes(StandardCharsets.UTF_8);
    }
}
