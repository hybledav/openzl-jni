import io.github.hybledav.OpenZLCompressor;
import java.util.Arrays;
public class NativeIdentity {
    public static void main(String[] args) {
        boolean mismatch = args.length != 0;
        for (int i = 0; i < 2; ++i) {
            try (OpenZLCompressor compressor = new OpenZLCompressor()) {
                if (mismatch) throw new AssertionError("Mismatched artifacts were accepted");
                byte[] original = new byte[] {1, 2, 3};
                if (!Arrays.equals(original, compressor.decompress(compressor.compress(original)))) {
                    throw new AssertionError("Round-trip failure");
                }
            } catch (UnsatisfiedLinkError e) {
                if (!mismatch || !e.getMessage().contains("Java/native build mismatch")) throw e;
                System.out.println("Rejected mismatched artifacts on attempt " + (i + 1));
            }
        }
    }
}
