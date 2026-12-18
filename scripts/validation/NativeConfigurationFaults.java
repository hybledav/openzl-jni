import io.github.hybledav.*;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;

/** Tests transactional trained graph/dictionary replacement with a late native allocation failure. */
public class NativeConfigurationFaults {
    private static void require(boolean condition, String reason) {
        if (!condition) throw new AssertionError(reason);
    }

    private static byte[] sample(String tag, int number) {
        return (tag + number + " customer=account-" + number
                + " region=eu-central status=accepted currency=EUR product=openzl-sample quantity=3 price=19.99 "
                + (tag + " Reusable dictionary training sample for purchase orders. ").repeat(3))
                .getBytes(StandardCharsets.UTF_8);
    }

    private static TrainedCompressor train(String tag) {
        byte[][] samples = new byte[128][];
        for (int i = 0; i < samples.length; i++) samples[i] = sample(tag, i);
        var options = new TrainOptions();
        options.dictionaryTraining = true;
        var result = OpenZLCompressor.trainCandidates("zstd", samples, options)[0];
        require(result.hasDictionaryBundle(), "Dictionary fixture lacks a dictionary");
        return result;
    }

    public static void main(String[] args) throws Exception {
        Path marker = Path.of(System.getenv("OPENZL_TEST_ARENA_FAILURE_MARKER"));
        Files.deleteIfExists(marker);
        var first = train("PURCHASE-");
        var second = train("INVOICE-");
        byte[] source = sample("PURCHASE-", 17);
        try (var compressor = new OpenZLCompressor()) {
            compressor.configureTrained(first);
            compressor.setDataArena(OpenZLCompressor.OpenZLDataArena.STACK);
            compressor.setTryGraphCacheBudget(1048576);
            byte[] baselineGraph = compressor.serializeCompressor();
            byte[] frame = compressor.compress(source);
            require(OpenZLCompressor.getDictionaryBundleId(frame).length == 32, "Initial frame lacks dictionary ID");
            compressor.setCompressionOptions(CompressionOptions.builder().formatVersion(26).build());
            Files.createFile(marker);
            boolean failed = false;
            try {
                compressor.configureTrained(second);
            } catch (OutOfMemoryError expected) {
                failed = true;
            }
            require(failed && !Files.exists(marker), "Late arena allocation failure was not injected");
            require(compressor.getDataArena() == OpenZLCompressor.OpenZLDataArena.STACK, "Active arena was replaced");
            require(compressor.getTryGraphCacheBudget() == 1048576, "Active cache budget was lost");
            require(compressor.getFormatVersion() == 26, "Active context options were reset on failure");
            require(Arrays.equals(baselineGraph, compressor.serializeCompressor()), "Active graph was replaced");
            require(Arrays.equals(source, compressor.decompress(frame)), "Active dictionary was lost");
            compressor.setCompressionOptions(CompressionOptions.builder().build());
            require(Arrays.equals(frame, compressor.compress(source)), "Compression context lost its original graph");

            compressor.configureTrained(second);
            require(compressor.getDataArena() == OpenZLCompressor.OpenZLDataArena.STACK, "Retry lost arena selection");
            require(compressor.getTryGraphCacheBudget() == 1048576, "Retry lost cache budget");
            require(compressor.getFormatVersion() == 27, "Retry did not install candidate's format");
            byte[] otherFrame = compressor.compress(source);
            require(!Arrays.equals(OpenZLCompressor.getDictionaryBundleId(frame),
                    OpenZLCompressor.getDictionaryBundleId(otherFrame)), "Retry retained first dictionary");
            require(Arrays.equals(source, compressor.decompress(otherFrame)), "Retry produced an unreadable frame");
        }
        try (var next = new OpenZLCompressor()) {
            require(next.getDataArena() == OpenZLCompressor.OpenZLDataArena.HEAP, "Stack arena leaked to next owner");
            require(next.getTryGraphCacheBudget() == 0, "Cache budget leaked to next owner");
            require(Arrays.equals(source, next.decompress(next.compress(source))), "Recycled context failed round trip");
        }
        System.out.println("VALIDATION_OK transactional trained configuration");
    }
}
