package io.github.hybledav;

import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import static org.junit.jupiter.api.Assertions.*;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;

public class TestTraining {

    // Helper to create a set of tiny inputs
    private static byte[][] makeSamples(int n, String base) {
        byte[][] arr = new byte[n][];
        for (int i = 0; i < n; i++) {
            arr[i] = (base + "-" + i).getBytes(StandardCharsets.UTF_8);
        }
        return arr;
    }

    private static byte[][] makeCsvSamples(int n, String base) {
        byte[][] arr = new byte[n][];
        for (int i = 0; i < n; i++) {
            arr[i] = ("col1,col2\n" + base + i + ",value" + i + "\n")
                    .getBytes(StandardCharsets.UTF_8);
        }
        return arr;
    }

    @Test
    public void trainSerialDefaultOptions() {
        byte[][] inputs = makeSamples(3, "alpha");
        byte[][] trained = OpenZLCompressor.train("serial", inputs, null);
        assertNotNull(trained, "trained result should not be null");
        assertTrue(trained.length > 0, "should return at least one trained compressor");
    }

    @Test
    public void trainSerialWithOptions() {
        byte[][] inputs = makeSamples(5, "beta");
        TrainOptions opts = new TrainOptions();
        opts.maxTimeSecs = 1;
        opts.threads = 1;
        opts.numSamples = 0;
        opts.paretoFrontier = false;
        byte[][] trained = OpenZLCompressor.train("serial", inputs, opts);
        assertNotNull(trained);
        assertTrue(trained.length >= 1);
    }

    @Test
    public void trainCsvProfileSmall() {
        byte[][] inputs = makeCsvSamples(4, "csvline");
        byte[][] trained = OpenZLCompressor.train("csv", inputs, new TrainOptions());
        assertNotNull(trained);
    }

    @Test
    public void trainSddlProfileNoPareto() {
        byte[][] inputs = makeSamples(2, "sddl");
        TrainOptions opts = new TrainOptions();
        opts.paretoFrontier = false;
        assertThrows(IllegalArgumentException.class, () -> OpenZLCompressor.train("sddl", inputs, opts));
    }

    @Test
    public void trainSddlProfileParetoTrue() {
        byte[][] inputs = makeSamples(2, "sddl2");
        TrainOptions opts = new TrainOptions();
        opts.paretoFrontier = true;
        assertThrows(IllegalArgumentException.class, () -> OpenZLCompressor.train("sddl2", inputs, opts));
    }

    @Test
    void trainSddlFromArraysWithDescription(@TempDir Path directory) throws Exception {
        Path description = Files.writeString(directory.resolve("values.sddl"), ": UInt32LE[64];\n");
        byte[][] inputs = numericSamples();
        byte[][] trained = OpenZLCompressor.train("sddl", inputs, description.toString(), new TrainOptions());
        assertTrue(trained.length > 0);
        Files.delete(description);
        assertTrainedRoundTrip(new TrainedCompressor("sddl", trained[0], new byte[0]), inputs[0]);
    }

    @Test
    void sddlDescriptionPathCanStartWithAHyphen() throws Exception {
        Path description = Files.createTempFile(Path.of("."), "-openzl-sddl-", ".sddl");
        try {
            Files.writeString(description, ": UInt32LE[64];\n");
            String relativeDescription = description.getFileName().toString();
            byte[][] inputs = numericSamples();
            try (var compressor = new OpenZLCompressor()) {
                compressor.configureProfile(OpenZLProfile.SDDL, Map.of("descriptionPath", relativeDescription));
                assertArrayEquals(inputs[0], compressor.decompress(compressor.compress(inputs[0])));
            }
            byte[][] trained = OpenZLCompressor.train("sddl", inputs, relativeDescription, new TrainOptions());
            assertTrue(trained.length > 0);
            assertTrainedRoundTrip(new TrainedCompressor("sddl", trained[0], new byte[0]), inputs[0]);
        } finally {
            Files.delete(description);
        }
    }

    @Test
    void trainSddl2FromDirectoryWithDescription(@TempDir Path directory) throws Exception {
        Path description = Files.writeString(directory.resolve("values.sddl"), "values: UInt32LE[64]\n");
        Path samples = Files.createDirectory(directory.resolve("samples"));
        byte[][] inputs = numericSamples();
        for (int i = 0; i < inputs.length; ++i) {
            Files.write(samples.resolve(Integer.toString(i)), inputs[i]);
        }
        var trained = OpenZLCompressor.trainCandidatesFromDirectory(
                "sddl2", samples.toString(), description.toString(), new TrainOptions());
        assertTrue(trained.length > 0);
        Files.delete(description);
        assertTrainedRoundTrip(trained[0], inputs[0]);
    }

    @Test
    void trainingRejectsAnArgumentTheProfileDoesNotUse() {
        byte[][] inputs = makeSamples(2, "serial");
        assertThrows(IllegalArgumentException.class,
                () -> OpenZLCompressor.trainCandidates("serial", inputs, "ignored", null));
    }

    private static byte[][] numericSamples() {
        byte[][] samples = new byte[4][];
        for (int i = 0; i < samples.length; ++i) {
            ByteBuffer input = ByteBuffer.allocate(64 * Integer.BYTES).order(ByteOrder.LITTLE_ENDIAN);
            for (int j = 0; j < 64; ++j) {
                input.putInt(j + i);
            }
            samples[i] = input.array();
        }
        return samples;
    }

    private static void assertTrainedRoundTrip(TrainedCompressor trained, byte[] input) {
        try (var compressor = new OpenZLCompressor()) {
            compressor.configureTrained(trained);
            assertArrayEquals(input, compressor.decompress(compressor.compress(input)));
        }
    }

    @Test
    public void trainWithZeroLengthInputs() {
        byte[][] inputs = new byte[3][];
        inputs[0] = new byte[0];
        inputs[1] = "a".getBytes(StandardCharsets.UTF_8);
        inputs[2] = new byte[0];
        byte[][] trained = OpenZLCompressor.train("serial", inputs, new TrainOptions());
        assertNotNull(trained);
    }

    @Test
    public void trainUnknownProfileShouldThrow() {
        byte[][] inputs = makeSamples(2, "x");
        assertThrows(IllegalArgumentException.class, () -> OpenZLCompressor.train("no-such-profile", inputs, null));
    }

    @Test
    public void trainFromDirectoryDirectCall() throws Exception {
        // Use same helper as OpenZLCompressor.train but call trainFromDirectory directly
        java.nio.file.Path tmp = java.nio.file.Files.createTempDirectory("openzl-train-test");
        try {
            for (int i = 0; i < 3; i++) {
                java.nio.file.Files.write(tmp.resolve(Integer.toString(i)), ("v" + i).getBytes(StandardCharsets.UTF_8));
            }
            TrainOptions opts = new TrainOptions();
            byte[][] trained = OpenZLCompressor.trainFromDirectory("serial", tmp.toString(), opts);
            assertNotNull(trained);
            assertTrue(trained.length >= 1);
        } finally {
            for (java.nio.file.Path p : java.nio.file.Files.newDirectoryStream(tmp)) {
                try { java.nio.file.Files.deleteIfExists(p); } catch (Exception ignored) {}
            }
            java.nio.file.Files.deleteIfExists(tmp);
        }
    }

    @Test
    public void trainManySmallSamples() {
        byte[][] inputs = makeSamples(10, "many");
        TrainOptions opts = new TrainOptions();
        opts.maxTimeSecs = 1;
        byte[][] trained = OpenZLCompressor.train("serial", inputs, opts);
        assertNotNull(trained);
    }

    @Test
    public void trainParallelThreads() {
        byte[][] inputs = makeSamples(6, "par");
        TrainOptions opts = new TrainOptions();
        opts.threads = 2;
        byte[][] trained = OpenZLCompressor.train("serial", inputs, opts);
        assertNotNull(trained);
    }

    @Test
    public void trainCsvParetoAndThreads() {
        byte[][] inputs = makeCsvSamples(6, "csvpar");
        TrainOptions opts = new TrainOptions();
        opts.threads = 1;
        opts.paretoFrontier = true;
        byte[][] trained = OpenZLCompressor.train("csv", inputs, opts);
        assertNotNull(trained);
    }

    @Test
    public void trainedShouldBeatUntrainedSerial() {
        byte[][] inputs = makeSamples(8, "improve");
        // Train using serial profile
        byte[][] trained = OpenZLCompressor.train("serial", inputs, new TrainOptions());
        assertNotNull(trained);
        assertTrue(trained.length > 0);
        byte[] serializedCompressor = trained[0];

        // Pick a sample input to compare
        byte[] sample = inputs[0];

        // Compress with untrained (profile) compressor
        byte[] untrainedCompressed = OpenZLCompressor.compressWithProfileNative("serial", sample);
        assertNotNull(untrainedCompressed);

        // Compress with trained compressor
        byte[] trainedCompressed = OpenZLCompressor.compressWithSerializedNative("serial", serializedCompressor, sample);
        assertNotNull(trainedCompressed);

        assertTrue(trainedCompressed.length <= untrainedCompressed.length,
                () -> String.format("trained %d <= untrained %d", trainedCompressed.length, untrainedCompressed.length));
    }

    @Test
    public void trainedShouldBeatUntrainedCsv() {
        byte[][] inputs = new byte[12][];
        for (int i = 0; i < 12; ++i) {
            String s = "col1,col2,col3\n" + "row" + i + ",val" + i + ",x\n";
            inputs[i] = s.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        }
        TrainOptions opts = new TrainOptions();
        opts.maxTimeSecs = 1;
        byte[][] trained = OpenZLCompressor.train("csv", inputs, opts);
        assertNotNull(trained);
        assertTrue(trained.length > 0);
        byte[] serializedCompressor = trained[0];

        byte[] sample = inputs[1];
        byte[] untrainedCompressed = OpenZLCompressor.compressWithProfileNative("csv", sample);
        assertNotNull(untrainedCompressed);
        byte[] trainedCompressed = OpenZLCompressor.compressWithSerializedNative("csv", serializedCompressor, sample);
        assertNotNull(trainedCompressed);

        assertTrue(trainedCompressed.length <= untrainedCompressed.length,
                () -> String.format("trained %d <= untrained %d", trainedCompressed.length, untrainedCompressed.length));
    }
}
