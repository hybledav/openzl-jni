import io.github.hybledav.OpenZLCompressor;
import io.github.hybledav.OpenZLProfile;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;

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
