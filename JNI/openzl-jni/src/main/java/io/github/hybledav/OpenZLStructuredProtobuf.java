package io.github.hybledav;

import com.google.protobuf.Descriptors;

import java.nio.ByteBuffer;
import java.nio.ReadOnlyBufferException;

/**
 * Compression and training for protobuf field streams. Register the message schema with
 * {@link OpenZLProtobuf#registerSchema(Descriptors.Descriptor)} before using these operations.
 * Default graph construction and training require an acyclic descriptor graph. They throw
 * {@link IllegalStateException} for recursive schemas or schemas that exceed 100 message
 * levels or 65,536 field paths.
 */
public final class OpenZLStructuredProtobuf {
    /** Integer metadata key used for the protobuf field-stream tag. */
    public static final int FIELD_STREAM_TAG_METADATA_KEY = 0;

    private OpenZLStructuredProtobuf() {}

    public static byte[] compress(OpenZLStructuredProtoInputs inputs, byte[] compressor, Descriptors.Descriptor descriptor) {
        if (inputs == null) {
            throw new NullPointerException("inputs");
        }
        if (descriptor == null) {
            throw new NullPointerException("descriptor");
        }
        OpenZLNative.load();
        byte[] compressed = compressStructuredNative(inputs, compressor, descriptor.getFullName());
        if (compressed == null) {
            throw new IllegalStateException("Native structured protobuf compression failed");
        }
        return compressed;
    }

    /** Writes a frame into a writable direct buffer, starting at its current position. Based on the
     * required frame size, returns {@code -size - 1} if the buffer is too small. On success, the
     * limit is set to the end of the frame and the position is preserved. */
    public static int compressInto(OpenZLStructuredProtoInputs inputs,
                                   byte[] compressor,
                                   Descriptors.Descriptor descriptor,
                                   ByteBuffer output) {
        if (inputs == null) {
            throw new NullPointerException("inputs");
        }
        if (descriptor == null) {
            throw new NullPointerException("descriptor");
        }
        if (output == null) {
            throw new NullPointerException("output");
        }
        if (!output.isDirect()) {
            throw new IllegalArgumentException("output must be a direct ByteBuffer");
        }
        if (output.isReadOnly()) {
            throw new ReadOnlyBufferException();
        }
        OpenZLNative.load();
        int outputPosition = output.position();
        int written = compressStructuredIntoNative(
                inputs,
                compressor,
                descriptor.getFullName(),
                output,
                outputPosition,
                output.remaining());
        if (written >= 0) {
            output.limit(outputPosition + written);
            output.position(outputPosition);
        }
        return written;
    }

    public static byte[] decompress(byte[] payload, Descriptors.Descriptor descriptor) {
        if (payload == null) {
            throw new NullPointerException("payload");
        }
        if (descriptor == null) {
            throw new NullPointerException("descriptor");
        }
        OpenZLNative.load();
        byte[] proto = decompressStructuredNative(payload, descriptor.getFullName());
        if (proto == null) {
            throw new IllegalStateException("Native structured protobuf decompression failed");
        }
        return proto;
    }

    /** Bounds serialized protobuf, decoded streams, and reflection reconstruction of a structured frame. */
    public static byte[] decompress(byte[] payload, Descriptors.Descriptor descriptor, int maxWireBytes,
            long maxWorkingBytes) {
        java.util.Objects.requireNonNull(payload, "payload");
        java.util.Objects.requireNonNull(descriptor, "descriptor");
        requireWireLimit(maxWireBytes);
        OpenZLDecodedStreams.checkOutputLimit(payload, maxWorkingBytes);
        return decompressBoundedNative(payload, descriptor.getFullName(), maxWireBytes, maxWorkingBytes);
    }

    /** Reconstructs protobuf wire bytes from outputs in an active typed visitor. */
    public static byte[] reconstruct(OpenZLDecodedStreams.Frame frame, Descriptors.Descriptor descriptor) {
        java.util.Objects.requireNonNull(frame, "frame");
        java.util.Objects.requireNonNull(descriptor, "descriptor");
        byte[] proto = reconstructStructuredNative(frame.requireOpen(), descriptor.getFullName());
        if (proto == null) {
            throw new IllegalStateException("Native structured protobuf reconstruction failed");
        }
        return proto;
    }

    /** Bounds reflection reconstruction and serialized protobuf for scoped outputs. */
    public static byte[] reconstruct(OpenZLDecodedStreams.Frame frame, Descriptors.Descriptor descriptor, int maxWireBytes,
            long maxWorkingBytes) {
        java.util.Objects.requireNonNull(frame, "frame");
        java.util.Objects.requireNonNull(descriptor, "descriptor");
        requireWireLimit(maxWireBytes);
        if (maxWorkingBytes < 0) {
            throw new IllegalArgumentException("maxWorkingBytes must be non-negative");
        }
        return reconstructBoundedNative(frame.requireOpen(), descriptor.getFullName(), maxWireBytes, maxWorkingBytes);
    }

    private static void requireWireLimit(int maxWireBytes) {
        if (maxWireBytes < 0) {
            throw new IllegalArgumentException("maxWireBytes must be non-negative");
        }
    }

    /**
     * Reusable, thread-confined workspace for decoding serialized protobuf.
     * Each call can overwrite the bytes returned by the previous call.
     */
    public static final class DecodeWorkspace {
        private final byte[] scratch;
        private final int[] length = new int[1];

        public DecodeWorkspace(int capacity) {
            scratch = new byte[capacity];
        }

        /** Decodes into scratch, allocating an exact-length array when the message exceeds it. */
        public byte[] decompress(byte[] payload, int payloadLength, Descriptors.Descriptor descriptor) {
            java.util.Objects.requireNonNull(payload, "payload");
            java.util.Objects.requireNonNull(descriptor, "descriptor");
            if (payloadLength < 0 || payloadLength > payload.length) {
                throw new IllegalArgumentException("Invalid protobuf frame length");
            }
            OpenZLNative.load();
            byte[] result = decompressStructuredToArrayNative(payload, payloadLength, descriptor.getFullName(), scratch, length);
            if (result == null) {
                throw new IllegalStateException("Native structured protobuf decompression failed");
            }
            return result;
        }

        /** Returns the number of valid bytes in the last successful result. */
        public int length() {
            return length[0];
        }
    }

    /**
     * Trains self-contained field-stream graphs. The returned graphs retain the requested
     * frame format when passed to the structured compression methods.
     *
     * @throws IllegalArgumentException if the options request dictionary training, an
     *         unsupported frame format, or a negative training limit
     */
    public static byte[][] train(byte[][] samples, TrainOptions options, Descriptors.Descriptor descriptor) {
        if (samples == null) {
            throw new NullPointerException("samples");
        }
        if (descriptor == null) {
            throw new NullPointerException("descriptor");
        }
        for (int i = 0; i < samples.length; i++) {
            if (samples[i] == null) {
                throw new NullPointerException("samples[" + i + "]");
            }
        }
        TrainOptions opts = options == null ? new TrainOptions() : options;
        opts.requireSelfContained();
        OpenZLNative.load();
        byte[][] trained = trainStructuredWithOptionsNative(
                samples,
                opts.maxTimeSecs,
                opts.threads,
                opts.numSamples,
                opts.paretoFrontier,
                opts.maxNumCandidates,
                opts.formatVersion,
                descriptor.getFullName());
        if (trained == null) {
            throw new IllegalStateException("Native structured protobuf training failed");
        }
        return trained;
    }

    public static byte[] compressSample(byte[] sample, byte[] compressor, Descriptors.Descriptor descriptor) {
        if (sample == null) {
            throw new NullPointerException("sample");
        }
        if (descriptor == null) {
            throw new NullPointerException("descriptor");
        }
        OpenZLNative.load();
        byte[] compressed = compressStructuredSampleNative(sample, compressor, descriptor.getFullName());
        if (compressed == null) {
            throw new IllegalStateException("Native structured protobuf sample compression failed");
        }
        return compressed;
    }

    private static native byte[] compressStructuredNative(OpenZLStructuredProtoInputs inputs, byte[] compressor, String typeName);
    private static native int compressStructuredIntoNative(OpenZLStructuredProtoInputs inputs,
                                                           byte[] compressor,
                                                           String typeName,
                                                           ByteBuffer output,
                                                           int outputPosition,
                                                           int outputLength);
    private static native byte[] decompressStructuredToArrayNative(
            byte[] payload, int payloadLength, String typeName, byte[] output, int[] length);
    private static native byte[] decompressStructuredNative(byte[] payload, String typeName);
    private static native byte[] reconstructStructuredNative(long handle, String typeName);
    private static native byte[] decompressBoundedNative(byte[] payload, String typeName, int maxWireBytes,
            long maxWorkingBytes);
    private static native byte[] reconstructBoundedNative(long handle, String typeName, int maxWireBytes,
            long maxWorkingBytes);
    private static native byte[][] trainStructuredWithOptionsNative(byte[][] samples, int maxTimeSecs,
            int threads, int numSamples, boolean paretoFrontier, int maxNumCandidates, int formatVersion,
            String typeName);
    private static native byte[] compressStructuredSampleNative(byte[] sample, byte[] compressor, String typeName);
}
