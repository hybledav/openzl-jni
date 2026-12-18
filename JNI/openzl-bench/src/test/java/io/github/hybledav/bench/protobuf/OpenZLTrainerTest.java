package io.github.hybledav.bench.protobuf;

import io.github.hybledav.OpenZLProtobuf;
import io.github.hybledav.TrainOptions;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

class OpenZLTrainerTest {
    @Test
    void selectedSummaryRetainsTheActualEvaluationPopulation() {
        byte[] source = new byte[8_192];
        for (int i = 0; i < source.length; i++) source[i] = (byte) (i % 31);
        byte[][] payloads = DynamicBenchPayloadGenerator.makePayloads(source, 12, 1_024).toArray(new byte[0][]);
        var descriptor = BenchSchema.descriptor();
        OpenZLProtobuf.registerSchema(BenchSchema.descriptorBytes());
        TrainOptions options = new TrainOptions();
        options.maxTimeSecs = 1;
        options.threads = 1;
        options.numSamples = payloads.length;
        options.paretoFrontier = true;

        var result = OpenZLTrainer.trainCandidateCodecs(descriptor, payloads, options, 1);
        assertEquals(8, result.evaluationSamples);
        assertTrue(result.evaluatedCandidates >= 1);
        assertEquals(1, result.codecs.size());
        assertTrue(result.fitNanos > 0);
        assertTrue(result.selectionNanos > 0);
        assertTrue(result.selectionSummary().contains(result.codecs.get(0).name()));
        assertTrue(result.selectionSummary().contains("ratio"));
    }
}
