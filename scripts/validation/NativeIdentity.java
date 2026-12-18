import io.github.hybledav.OpenZLCompressor;
import io.github.hybledav.OpenZLProfile;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;
import java.util.concurrent.TimeUnit;

public class NativeIdentity {
    private static final byte[] ORIGINAL = {1, 2, 3};

    public static void main(String[] args) throws Exception {
        String mode = args.length == 0 ? "matching" : args[0];
        switch (mode) {
            case "matching":
                for (int i = 0; i < 2; i++) {
                    try (OpenZLCompressor compressor = new OpenZLCompressor()) {
                        assertRoundTrip(compressor, compressor.compress(ORIGINAL));
                    }
                }
                break;
            case "write-graph":
                try (OpenZLCompressor compressor = new OpenZLCompressor()) {
                    compressor.configureProfile(OpenZLProfile.SERIAL);
                    Files.write(Path.of(args[1]), compressor.serializeCompressor());
                }
                break;
            case "profile":
                // This helper is the very first native operation in this JVM.
                assertRoundTrip(OpenZLCompressor.compressWithProfileNative("serial", ORIGINAL));
                break;
            case "serialized":
                // Use a serialized graph from a separate JVM.
                byte[] graph = Files.readAllBytes(Path.of(args[1]));
                assertRoundTrip(OpenZLCompressor.compressWithSerializedNative("serial", graph, ORIGINAL));
                break;
            case "shadowed-handle":
                // If the field is resolved lazily from the runtime subclass, this
                // very first operation reads the hidden (zero) field.
                try (ShadowedCompressor compressor = new ShadowedCompressor()) {
                    assertRoundTrip(compressor, compressor.compress(ORIGINAL));
                    if (compressor.nativeHandle != 0) throw new AssertionError("Subclass field changed");
                }
                try (OpenZLCompressor compressor = new OpenZLCompressor()) {
                    assertRoundTrip(compressor, compressor.compress(ORIGINAL));
                }
                break;
            case "concurrent-handles":
                checkConcurrentHandles();
                break;
            case "mismatch":
                byte[] saved = args.length > 1 ? Files.readAllBytes(Path.of(args[1])) : new byte[] {1, 2, 3};
                for (int i = 0; i < 2; i++) {
                    assertMismatch(() -> {
                        try (OpenZLCompressor ignored = new OpenZLCompressor()) {
                            throw new AssertionError("Mismatched artifacts were accepted");
                        }
                    });
                }
                // The incompatible library was already loaded in this JVM.
                // Neither static helper may invoke its native symbols now.
                assertMismatch(() -> OpenZLCompressor.compressWithProfileNative("serial", ORIGINAL));
                assertMismatch(() -> OpenZLCompressor.compressWithSerializedNative("serial", saved, ORIGINAL));
                break;
            default:
                throw new IllegalArgumentException("Unknown identity check: " + mode);
        }
    }

    private static final class ShadowedCompressor extends OpenZLCompressor {
        // This is a different field from the private field in OpenZLCompressor.
        private long nativeHandle;
    }

    private static void checkConcurrentHandles() throws Exception {
        int count = 8;
        var ready = new CountDownLatch(count);
        var start = new CountDownLatch(1);
        var pool = Executors.newFixedThreadPool(count);
        try {
            List<Future<?>> tasks = new ArrayList<>();
            for (int i = 0; i < count; i++) {
                final boolean shadowed = i % 2 == 0;
                tasks.add(pool.submit(() -> {
                    ready.countDown();
                    start.await();
                    for (int attempt = 0; attempt < 32; attempt++) {
                        try (OpenZLCompressor compressor = shadowed
                                ? new ShadowedCompressor() : new OpenZLCompressor()) {
                            assertRoundTrip(compressor, compressor.compress(ORIGINAL));
                        }
                    }
                    return null;
                }));
            }
            if (!ready.await(10, TimeUnit.SECONDS)) throw new AssertionError("Workers failed to start");
            start.countDown();
            for (Future<?> task : tasks) task.get(30, TimeUnit.SECONDS);
        } finally {
            pool.shutdownNow();
        }
    }

    private static void assertRoundTrip(byte[] frame) {
        try (OpenZLCompressor compressor = new OpenZLCompressor()) {
            assertRoundTrip(compressor, frame);
        }
    }

    private static void assertRoundTrip(OpenZLCompressor compressor, byte[] frame) {
        if (!Arrays.equals(ORIGINAL, compressor.decompress(frame))) {
            throw new AssertionError("Round-trip failure");
        }
    }

    private static void assertMismatch(Runnable operation) {
        try {
            operation.run();
            throw new AssertionError("Mismatched artifacts were accepted");
        } catch (UnsatisfiedLinkError e) {
            if (!e.getMessage().contains("Java/native build mismatch")) throw e;
            System.out.println("Rejected mismatched artifacts");
        }
    }
}
