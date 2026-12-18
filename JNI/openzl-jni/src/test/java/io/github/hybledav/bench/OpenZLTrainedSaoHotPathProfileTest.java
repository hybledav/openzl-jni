package io.github.hybledav.bench;

import io.github.hybledav.OpenZLProtobuf.DirectIntoProfileSnapshot;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class OpenZLTrainedSaoHotPathProfileTest {
    @Test
    void disabledInstrumentationReportsZeroSamples() {
        var snapshot = new DirectIntoProfileSnapshot(false, 0, 0, 0, 0);
        String report = OpenZLTrainedSaoHotPathProfile.formatStageProfile(snapshot, snapshot);
        assertTrue(report.contains("calls sampled=0"));
        assertTrue(report.contains("unavailable"));
        assertFalse(report.contains("stage avg"));
    }

    @Test
    void noNewCallsReportsNoStageTiming() {
        var snapshot = new DirectIntoProfileSnapshot(true, 100, 200, 300, 10);
        String report = OpenZLTrainedSaoHotPathProfile.formatStageProfile(snapshot, snapshot);
        assertTrue(report.contains("calls sampled=0"));
        assertFalse(report.contains("stage avg"));
    }

    @Test
    void measuresOnlyNewCalls() {
        var before = new DirectIntoProfileSnapshot(true, 1_000, 2_000, 3_000, 10);
        var after = new DirectIntoProfileSnapshot(true, 5_000, 8_000, 11_000, 12);
        String report = OpenZLTrainedSaoHotPathProfile.formatStageProfile(before, after);
        assertTrue(report.contains("parse=2.000, serialize=3.000, write=4.000, sum=9.000"));
        assertTrue(report.contains("calls sampled=2"));
        assertThrows(IllegalStateException.class, () -> OpenZLTrainedSaoHotPathProfile.formatStageProfile(after, before));
    }
}
