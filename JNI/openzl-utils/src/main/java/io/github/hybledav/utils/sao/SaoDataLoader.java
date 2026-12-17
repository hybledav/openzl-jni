package io.github.hybledav.utils.sao;

import org.apache.commons.compress.compressors.bzip2.BZip2CompressorInputStream;

import java.io.BufferedInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

public final class SaoDataLoader {
    private static final int HEADER_BYTES = 7 * Integer.BYTES;
    private static final int RECORD_BYTES = 28;
    private static final double DEGREES_TO_MILLIARCSECONDS = 3_600_000.0;

    private SaoDataLoader() {}

    public static byte[] loadRaw(String explicitPath) throws IOException {
        if (explicitPath != null && !explicitPath.isBlank()) {
            return readFile(Path.of(explicitPath));
        }

        String env = System.getenv("SILESIA_SAO_PATH");
        if (env != null && !env.isBlank()) {
            return readFile(Path.of(env));
        }

        throw new IllegalStateException("Specify the SAO dataset with -Dsao.path=<path> or SILESIA_SAO_PATH.");
    }

    private static byte[] readFile(Path path) throws IOException {
        try (InputStream in = Files.newInputStream(path)) {
            return readAllBytes(in, path.toString());
        }
    }

    private static byte[] readAllBytes(InputStream stream, String source) throws IOException {
        try (BufferedInputStream buffered = new BufferedInputStream(stream)) {
            buffered.mark(4);
            int first = buffered.read();
            int second = buffered.read();
            buffered.reset();
            if (first == 'B' && second == 'Z') {
                try (BZip2CompressorInputStream bz = new BZip2CompressorInputStream(buffered, true)) {
                    return bz.readAllBytes();
                }
            }
            return buffered.readAllBytes();
        } catch (IOException ex) {
            throw new IOException("Failed reading SAO from " + source, ex);
        }
    }

    /**
     * Parses the little-endian SAO layout used by the Silesia corpus.
     * Rows have no explicit ID, one magnitude and two proper-motion values.
     */
    public static List<SaoStarRecord> parseCatalog(byte[] saoRaw) {
        ByteBuffer buffer = ByteBuffer.wrap(saoRaw).order(ByteOrder.LITTLE_ENDIAN);
        if (buffer.remaining() < HEADER_BYTES) {
            throw new IllegalArgumentException("Incomplete SAO catalog header");
        }
        buffer.getInt(); // STAR0 converts catalog numbers to sequence numbers.
        int firstStar = buffer.getInt();
        long starCount = Math.abs((long) buffer.getInt());
        int numberingScheme = buffer.getInt();
        int motion = buffer.getInt();
        int magnitudes = Math.abs(buffer.getInt());
        int recordBytes = buffer.getInt();
        if (numberingScheme != 0 || motion != 1 || magnitudes != 1 || recordBytes != RECORD_BYTES) {
            throw new IllegalArgumentException("Unsupported SAO catalog record layout");
        }
        if (firstStar < 1 || (long) firstStar + starCount - 1 > Integer.MAX_VALUE
                || buffer.remaining() != starCount * RECORD_BYTES) {
            throw new IllegalArgumentException("Invalid SAO catalog count, numbering or length");
        }

        List<SaoStarRecord> records = new ArrayList<>((int) starCount);
        for (int i = 0; i < starCount; i++) {
            int ra = radiansToMilliarcseconds(buffer.getDouble());
            int dec = radiansToMilliarcseconds(buffer.getDouble());
            byte spectral0 = buffer.get();
            byte spectral1 = buffer.get();
            int magnitudeBits = Float.floatToRawIntBits(buffer.getShort() / 100.0f);
            records.add(new SaoStarRecord(
                    0, firstStar + i, ra, dec, spectral0, spectral1, magnitudeBits,
                    buffer.getInt(), buffer.getInt(), 0, 0, 0));
        }
        return records;
    }

    private static int radiansToMilliarcseconds(double radians) {
        return Math.toIntExact(Math.round(Math.toDegrees(radians) * DEGREES_TO_MILLIARCSECONDS));
    }
}
