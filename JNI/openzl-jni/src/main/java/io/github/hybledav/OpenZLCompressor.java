package io.github.hybledav;

import java.lang.ref.Cleaner;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Locale;
import java.util.Map;
import java.util.Objects;

public class OpenZLCompressor implements AutoCloseable {
    private static final class CleanerHolder {
        private static final Cleaner INSTANCE = Cleaner.create();
    }

    private static Cleaner cleaner() {
        return CleanerHolder.INSTANCE;
    }

    private final OpenZLGraph graph;
    private long nativeHandle;
    private DictionaryBundleProvider dictionaryBundleProvider;
    private byte[] resolvedBundleId;
    private boolean resolvingDictionary;
    private final Cleaner.Cleanable cleanable;
    private final NativeHandleCleaner nativeHandleCleaner;
    private static final int META_ORIGINAL_SIZE = 0;
    private static final int META_COMPRESSED_SIZE = 1;
    private static final int META_OUTPUT_TYPE = 2;
    private static final int META_GRAPH_ID = 3;
    private static final int META_ELEMENT_COUNT = 4;
    private static final int META_FORMAT_VERSION = 5;
    private static final int META_LENGTH = 6;
    private static final int OUTPUT_META_LENGTH = 3;
    private static final int CPARAM_COMPRESSION_LEVEL = 2;
    private static final int CPARAM_FORMAT_VERSION = 4;

    public OpenZLCompressor() {
        this(OpenZLGraph.ZSTD);
    }

    public OpenZLCompressor(OpenZLGraph graph) {
        this.graph = requireCompressionGraph(graph, "graph");
        OpenZLNative.load();
        nativeHandle = nativeCreate(this.graph.id());
        if (nativeHandle == 0) {
            throw new IllegalStateException("Unable to initialise OpenZL native compressor");
        }
        nativeHandleCleaner = new NativeHandleCleaner(nativeHandle);
        cleanable = cleaner().register(this, nativeHandleCleaner);
    }

    private static OpenZLGraph requireCompressionGraph(OpenZLGraph graph, String name) {
        Objects.requireNonNull(graph, name);
        if (graph == OpenZLGraph.UNKNOWN) {
            throw new IllegalArgumentException("UNKNOWN is only a frame inspection result");
        }
        return graph;
    }

    public OpenZLGraph graph() {
        return graph;
    }

    private void ensureOpen() {
        if (nativeHandle == 0) {
            throw new IllegalStateException("Compressor already closed");
        }
    }

    /**
     * Compresses typed streams in order using the configured graph. {@code GENERIC} accepts mixed streams.
     * Inputs created with a {@code TypedInput.direct*} factory borrow their payload bytes until this call returns.
     */
    public byte[] compressInputs(TypedInput... inputs) {
        ensureOpen();
        Objects.requireNonNull(inputs, "inputs");
        if (inputs.length == 0) throw new IllegalArgumentException("At least one input is required");
        TypedInput[] snapshot = inputs.clone();
        boolean hasDirectInputs = false;
        for (TypedInput input : snapshot) {
            hasDirectInputs |= Objects.requireNonNull(input, "input").directData != null;
        }
        return hasDirectInputs ? compressBorrowedInputsNative(snapshot) : compressInputsNative(snapshot);
    }
    public TypedOutput[] decompressOutputs(byte[] frame) {
        ensureOpen();
        Objects.requireNonNull(frame, "frame");
        resolveDictionary(frame, 0, frame.length);
        return decompressOutputsNative(frame);
    }
    /** Copies remaining frame bytes; accepts heap/direct/read-only buffers and preserves cursors. */
    public TypedOutput[] decompressOutputs(ByteBuffer frame) {
        return decompressOutputs(TypedInput.copy(frame));
    }
    /** Apply a complete options snapshot. A rejected update leaves all prior settings intact. */
    public void setCompressionOptions(CompressionOptions options) {
        ensureOpen();
        setOptionsNative(false, Objects.requireNonNull(options, "options").values);
    }
    public void setDecompressionOptions(DecompressionOptions options) {
        ensureOpen();
        setOptionsNative(true, Objects.requireNonNull(options, "options").values);
    }
    /** Select the LZ graph with local controls; global context options remain in effect. */
    public void configureLz(LzOptions options) {
        ensureOpen();
        configureLzNative(Objects.requireNonNull(options, "options").values);
    }
    /** Snapshot warnings from the most recent compression or decompression operation.
     * Inspect before reset or another operation invalidates upstream warning storage.
     */
    public OpenZLWarning[] getCompressionWarnings() {
        ensureOpen();
        return getWarningsNative(false);
    }
    /** Snapshot warnings from the most recent decompression. Empty after reset or on a new instance. */
    public OpenZLWarning[] getDecompressionWarnings() {
        ensureOpen();
        return getWarningsNative(true);
    }
    private native byte[] compressInputsNative(TypedInput[] inputs);
    private native byte[] compressBorrowedInputsNative(TypedInput[] inputs);
    private native TypedOutput[] decompressOutputsNative(byte[] frame);
    private native void setOptionsNative(boolean decompression, int[] values);
    private native void configureLzNative(int[] values);
    private native OpenZLWarning[] getWarningsNative(boolean decompression);

    private native long nativeCreate(int graphId);
    public native void setParameter(int param, int value);
    public native int getParameter(int param);

    /**
     * Returns the same binary configuration as {@link #serializeCompressor()} in standard
     * padded Base64, or an empty string after close. Decode it with
     * {@link java.util.Base64#getDecoder()}.
     *
     * @deprecated Use {@link #serializeCompressor()} for storage or {@link #serializeToJson()}
     *         for inspection.
     */
    @Deprecated
    public native String serialize();

    /** Returns the current compressor configuration as JSON for inspection. */
    public native String serializeToJson();
    public static long maxCompressedSize(int inputSize) {
        if (inputSize < 0) {
            throw new IllegalArgumentException("inputSize must be non-negative");
        }
        OpenZLNative.load();
        long bound = maxCompressedSizeNative(inputSize);
        if (bound < 0) {
            throw new IllegalStateException("Failed to query compression bound");
        }
        return bound;
    }
    public native byte[] compress(byte[] input);
    public byte[] decompress(byte[] input) {
        // Preserve the original byte-array API's null result after close.
        if (nativeHandle != 0) {
            Objects.requireNonNull(input, "input");
            resolveDictionary(input, 0, input.length);
        }
        return decompressNative(input);
    }
    private native byte[] decompressNative(byte[] input);
    private static native long maxCompressedSizeNative(int inputSize);
    private native int compressDirect(ByteBuffer src, int srcPos, int srcLen,
                                      ByteBuffer dst, int dstPos, int dstLen);
    private native int decompressDirect(ByteBuffer src, int srcPos, int srcLen,
                                        ByteBuffer dst, int dstPos, int dstLen);
    private native long getDecompressedSizeNative(byte[] input);
    private native long getDecompressedSizeDirect(ByteBuffer src, int srcPos, int srcLen);
    private native void resetNative();
    private native int compressIntoNative(byte[] src, int srcOffset, int srcLength,
                                          byte[] dst, int dstOffset, int dstLength);
    private native int decompressIntoNative(byte[] src, int srcOffset, int srcLength,
                                            byte[] dst, int dstOffset, int dstLength);
    private native void destroyCompressor();
    private native void configureSddlNative(byte[] compiledDescription);
    private native void configureProfileNative(String profileName, String[] keys, String[] values);

    public int compress(ByteBuffer src, ByteBuffer dst) {
        requireDirect(src, "src");
        requireDirect(dst, "dst");
        if (dst.isReadOnly()) throw new java.nio.ReadOnlyBufferException();
        int srcPos = src.position();
        int dstPos = dst.position();
        int written = compressDirect(src, srcPos, src.remaining(), dst, dstPos, dst.remaining());
        if (written < 0) {
            throw new IllegalStateException("Compression failed");
        }
        src.position(src.limit());
        dst.position(dstPos + written);
        return written;
    }

    public ByteBuffer compress(ByteBuffer src, OpenZLBufferManager buffers) {
        ensureOpen();
        Objects.requireNonNull(buffers, "buffers");
        requireDirect(src, "src");
        long bound = maxCompressedSize(src.remaining());
        ByteBuffer dst = buffers.acquire(checkedCapacity(bound));
        try {
            int written = compress(src, dst);
            dst.limit(written);
            dst.position(0);
            return dst;
        } catch (RuntimeException | Error failure) {
            buffers.release(dst);
            throw failure;
        }
    }

    public int decompress(ByteBuffer src, ByteBuffer dst) {
        requireDirect(src, "src");
        requireDirect(dst, "dst");
        if (dst.isReadOnly()) throw new java.nio.ReadOnlyBufferException();
        int srcPos = src.position();
        int dstPos = dst.position();
        if (dictionaryBundleProvider != null && src.remaining() != 0) {
            resolveDictionary(DictionarySupport.bundleId(src));
        }
        int written = decompressDirect(src, srcPos, src.remaining(), dst, dstPos, dst.remaining());
        if (written < 0) {
            throw new IllegalStateException("Decompression failed");
        }
        src.position(src.limit());
        dst.position(dstPos + written);
        return written;
    }

    public ByteBuffer decompress(ByteBuffer src, OpenZLBufferManager buffers) {
        return decompress(src, buffers, Integer.MAX_VALUE);
    }

    /**
     * Decompresses a frame into a pooled direct buffer with a caller-supplied payload size limit.
     * A frame that declares more than {@code maxOutputBytes} bytes is rejected before acquiring a
     * buffer or consuming the source. The pool may supply a buffer with a larger capacity to reuse
     * an allocation, but decompression is restricted to the frame's declared output size.
     *
     * @throws IllegalArgumentException if the limit is negative or the frame declares a larger output
     */
    public ByteBuffer decompress(ByteBuffer src, OpenZLBufferManager buffers, int maxOutputBytes) {
        ensureOpen();
        Objects.requireNonNull(buffers, "buffers");
        requireDirect(src, "src");
        if (maxOutputBytes < 0) {
            throw new IllegalArgumentException("maxOutputBytes must be non-negative");
        }
        ByteBuffer srcView = src.duplicate();
        int outputSize = checkedCapacity(getDecompressedSize(srcView));
        if (outputSize > maxOutputBytes) {
            throw new IllegalArgumentException("Decompressed size " + outputSize + " exceeds limit " + maxOutputBytes);
        }
        ByteBuffer dst = buffers.acquire(outputSize);
        try {
            dst.limit(outputSize);
            int written = decompress(srcView, dst);
            src.position(src.limit());
            dst.limit(written);
            dst.position(0);
            return dst;
        } catch (RuntimeException | Error failure) {
            buffers.release(dst);
            throw failure;
        }
    }

    private static void requireDirect(ByteBuffer buffer, String name) {
        if (buffer == null) {
            throw new NullPointerException(name + " buffer is null");
        }
        if (!buffer.isDirect()) {
            throw new IllegalArgumentException(name + " buffer must be direct");
        }
    }

    public long getDecompressedSize(byte[] input) {
        Objects.requireNonNull(input, "input");
        long result = getDecompressedSizeNative(input);
        if (result < 0) {
            throw new IllegalStateException("Failed to query decompressed size");
        }
        return result;
    }

    public long getDecompressedSize(ByteBuffer input) {
        requireDirect(input, "input");
        long result = getDecompressedSizeDirect(input, input.position(), input.remaining());
        if (result < 0) {
            throw new IllegalStateException("Failed to query decompressed size");
        }
        return result;
    }

    public void reset() {
        resetNative();
    }

    public void configureSddl(byte[] compiledDescription) {
        ensureOpen();
        Objects.requireNonNull(compiledDescription, "compiledDescription");
        if (compiledDescription.length == 0) {
            throw new IllegalArgumentException("compiledDescription must not be empty");
        }
        configureSddlNative(compiledDescription);
    }

    public void configureProfile(OpenZLProfile profile) {
        configureProfile(profile, Map.of());
    }

    /**
     * Configures a profile with at most one argument. SDDL and SDDL2 require a
     * {@code descriptionPath}. CSV accepts a {@code separator}. The key {@code TBD}
     * is a legacy alias for the supported key.
     * @throws IllegalArgumentException if the profile does not accept an argument
     *         or if an unexpected key or multiple keys are supplied
     */
    public void configureProfile(OpenZLProfile profile, Map<String, String> arguments) {
        ensureOpen();
        Objects.requireNonNull(profile, "profile");

        Map<String, String> args = arguments == null ? Map.of() : arguments;
        String[] keys = new String[args.size()];
        String[] values = new String[args.size()];
        int index = 0;
        for (Map.Entry<String, String> entry : args.entrySet()) {
            String key = Objects.requireNonNull(entry.getKey(), "arguments key");
            String value = Objects.requireNonNull(entry.getValue(),
                    () -> "arguments value for key " + key);
            keys[index] = key;
            values[index] = value;
            index++;
        }
        configureProfileNative(profile.profileName(), keys, values);
    }

    public void setCompressionLevel(OpenZLCompressionLevel level) {
        ensureOpen();
        Objects.requireNonNull(level, "level");
        setParameter(CPARAM_COMPRESSION_LEVEL, level.level());
    }

    public OpenZLCompressionLevel getCompressionLevel() {
        ensureOpen();
        int value = getParameter(CPARAM_COMPRESSION_LEVEL);
        return OpenZLCompressionLevel.fromLevel(value);
    }

    /**
     * Sets the compressor-level frame format. Use 24 for readers running OpenZL 0.2.0,
     * or 0 to restore the native default. A format set in {@link CompressionOptions}
     * takes precedence until the context options are changed or reset.
     *
     * @throws IllegalArgumentException if the native library rejects the version
     */
    public void setFormatVersion(int version) {
        ensureOpen();
        setParameter(CPARAM_FORMAT_VERSION, version);
    }

    /** Returns the effective frame format version, including any context override. */
    public int getFormatVersion() {
        ensureOpen();
        return getEffectiveFormatVersionNative();
    }

    private native int getEffectiveFormatVersionNative();

    public int compress(byte[] input, byte[] output) {
        Objects.requireNonNull(output, "output");
        return compress(input, 0, input.length, output, 0, output.length);
    }

    public int compress(byte[] input, int inputOffset, int inputLength,
            byte[] output, int outputOffset, int outputLength) {
        Objects.requireNonNull(input, "input");
        Objects.requireNonNull(output, "output");
        checkRange(input.length, inputOffset, inputLength, "input");
        checkRange(output.length, outputOffset, outputLength, "output");
        rejectArrayOverlap(input, inputOffset, inputLength, output, outputOffset, outputLength);
        int written = compressIntoNative(input, inputOffset, inputLength, output, outputOffset, outputLength);
        if (written < 0) {
            throw new IllegalStateException("Compression failed");
        }
        return written;
    }

    public int decompress(byte[] input, byte[] output) {
        Objects.requireNonNull(output, "output");
        return decompress(input, 0, input.length, output, 0, output.length);
    }

    public int decompress(byte[] input, int inputOffset, int inputLength,
            byte[] output, int outputOffset, int outputLength) {
        Objects.requireNonNull(input, "input");
        Objects.requireNonNull(output, "output");
        checkRange(input.length, inputOffset, inputLength, "input");
        checkRange(output.length, outputOffset, outputLength, "output");
        rejectArrayOverlap(input, inputOffset, inputLength, output, outputOffset, outputLength);
        resolveDictionary(input, inputOffset, inputLength);
        int written = decompressIntoNative(input, inputOffset, inputLength, output, outputOffset, outputLength);
        if (written < 0) {
            throw new IllegalStateException("Decompression failed");
        }
        return written;
    }

    public byte[] compressInts(int[] data) {
        ensureOpen();
        Objects.requireNonNull(data, "data");
        if (data.length == 0) {
            return new byte[0];
        }
        byte[] result = compressIntsNative(data);
        if (result == null) {
            throw new IllegalStateException("Failed to compress int array");
        }
        return result;
    }

    public byte[] compressLongs(long[] data) {
        ensureOpen();
        Objects.requireNonNull(data, "data");
        if (data.length == 0) {
            return new byte[0];
        }
        byte[] result = compressLongsNative(data);
        if (result == null) {
            throw new IllegalStateException("Failed to compress long array");
        }
        return result;
    }

    public byte[] compressFloats(float[] data) {
        ensureOpen();
        Objects.requireNonNull(data, "data");
        if (data.length == 0) {
            return new byte[0];
        }
        byte[] result = compressFloatsNative(data);
        if (result == null) {
            throw new IllegalStateException("Failed to compress float array");
        }
        return result;
    }

    public byte[] compressDoubles(double[] data) {
        ensureOpen();
        Objects.requireNonNull(data, "data");
        if (data.length == 0) {
            return new byte[0];
        }
        byte[] result = compressDoublesNative(data);
        if (result == null) {
            throw new IllegalStateException("Failed to compress double array");
        }
        return result;
    }

    public int[] decompressInts(byte[] compressed) {
        ensureOpen();
        Objects.requireNonNull(compressed, "compressed");
        if (compressed.length == 0) {
            throw new IllegalArgumentException("compressed must not be empty");
        }
        resolveDictionary(compressed, 0, compressed.length);
        int[] result = decompressIntsNative(compressed);
        if (result == null) {
            throw new IllegalStateException("Failed to decompress int array");
        }
        return result;
    }

    public long[] decompressLongs(byte[] compressed) {
        ensureOpen();
        Objects.requireNonNull(compressed, "compressed");
        if (compressed.length == 0) {
            throw new IllegalArgumentException("compressed must not be empty");
        }
        resolveDictionary(compressed, 0, compressed.length);
        long[] result = decompressLongsNative(compressed);
        if (result == null) {
            throw new IllegalStateException("Failed to decompress long array");
        }
        return result;
    }

    public float[] decompressFloats(byte[] compressed) {
        ensureOpen();
        Objects.requireNonNull(compressed, "compressed");
        if (compressed.length == 0) {
            throw new IllegalArgumentException("compressed must not be empty");
        }
        resolveDictionary(compressed, 0, compressed.length);
        float[] result = decompressFloatsNative(compressed);
        if (result == null) {
            throw new IllegalStateException("Failed to decompress float array");
        }
        return result;
    }

    public double[] decompressDoubles(byte[] compressed) {
        ensureOpen();
        Objects.requireNonNull(compressed, "compressed");
        if (compressed.length == 0) {
            throw new IllegalArgumentException("compressed must not be empty");
        }
        resolveDictionary(compressed, 0, compressed.length);
        double[] result = decompressDoublesNative(compressed);
        if (result == null) {
            throw new IllegalStateException("Failed to decompress double array");
        }
        return result;
    }

    public OpenZLCompressionInfo inspect(byte[] compressed) {
        ensureOpen();
        Objects.requireNonNull(compressed, "compressed");
        if (compressed.length == 0) {
            throw new IllegalArgumentException("compressed must not be empty");
        }
        long[] meta = describeFrameNative(compressed);
        return toCompressionInfo(meta);
    }

    public OpenZLCompressionInfo inspect(ByteBuffer compressed) {
        ensureOpen();
        requireDirect(compressed, "compressed");
        ByteBuffer view = compressed.duplicate();
        long[] meta = describeFrameDirectNative(view, view.position(), view.remaining());
        return toCompressionInfo(meta);
    }

    private OpenZLCompressionInfo toCompressionInfo(long[] meta) {
        if (meta == null || meta.length <= META_LENGTH || (meta.length - META_LENGTH) % OUTPUT_META_LENGTH != 0) {
            throw new IllegalStateException("Unable to inspect compressed frame");
        }
        var outputs = new ArrayList<OpenZLCompressionInfo.OutputInfo>((meta.length - META_LENGTH) / OUTPUT_META_LENGTH);
        for (int i = META_LENGTH; i < meta.length; i += OUTPUT_META_LENGTH) {
            outputs.add(new OpenZLCompressionInfo.OutputInfo(
                    OpenZLCompressionInfo.DataFlavor.fromNative((int) meta[i]), meta[i + 1], meta[i + 2]));
        }
        OpenZLCompressionInfo.DataFlavor flavor =
                OpenZLCompressionInfo.DataFlavor.fromNative((int) meta[META_OUTPUT_TYPE]);
        OpenZLGraph graph = OpenZLGraph.fromNativeId((int) meta[META_GRAPH_ID]);
        long elementCount = meta[META_ELEMENT_COUNT];
        int formatVersion = (int) meta[META_FORMAT_VERSION];
        return new OpenZLCompressionInfo(
                meta[META_ORIGINAL_SIZE],
                meta[META_COMPRESSED_SIZE],
                graph,
                flavor,
                elementCount,
                formatVersion,
                outputs);
    }

    private native byte[] compressIntsNative(int[] data);
    private native byte[] compressLongsNative(long[] data);
    private native byte[] compressFloatsNative(float[] data);
    private native byte[] compressDoublesNative(double[] data);
    private native int[] decompressIntsNative(byte[] data);
    private native long[] decompressLongsNative(byte[] data);
    private native float[] decompressFloatsNative(byte[] data);
    private native double[] decompressDoublesNative(byte[] data);
    private native long[] describeFrameNative(byte[] data);
    private native long[] describeFrameDirectNative(ByteBuffer data, int position, int length);

    private static void checkRange(int arrayLength, int offset, int length, String name) {
        if (offset < 0 || length < 0 || offset > arrayLength - length) {
            throw new IndexOutOfBoundsException(
                    String.format(Locale.ROOT, "%s range [%d, %d) out of bounds", name, offset, offset + length));
        }
    }

    private static void rejectArrayOverlap(byte[] input, int inputOffset, int inputLength,
            byte[] output, int outputOffset, int outputLength) {
        if (input == output && inputLength > 0 && outputLength > 0
                && inputOffset < outputOffset + outputLength && outputOffset < inputOffset + inputLength) {
            throw new IllegalArgumentException("Input and output ranges must not overlap");
        }
    }

    private static int checkedCapacity(long size) {
        if (size < 0) {
            throw new IllegalStateException("Native reported negative capacity: " + size);
        }
        if (size > Integer.MAX_VALUE) {
            throw new IllegalArgumentException("Required capacity exceeds ByteBuffer limit: " + size);
        }
        return (int) size;
    }

    public enum OpenZLDataArena {
        HEAP,
        STACK
    }

    /** Selects the data arena for this compressor. The selection survives reset(). */
    public void setDataArena(OpenZLDataArena arena) {
        ensureOpen();
        Objects.requireNonNull(arena, "arena");
        setDataArenaNative(arena.ordinal());
    }

    /** Returns the current data arena. Each new compressor starts with the heap arena. */
    public OpenZLDataArena getDataArena() {
        ensureOpen();
        return OpenZLDataArena.values()[getDataArenaNative()];
    }

    private native void setDataArenaNative(int arenaOrdinal);
    private native int getDataArenaNative();
    private static native String[] listProfilesNative();

    public static String[] listProfiles() {
        OpenZLNative.load();
        String[] arr = listProfilesNative();
        return arr == null ? new String[0] : arr;
    }

    private static native byte[][] trainNative(String profileName, byte[][] inputs,
            int maxTimeSecs, int threads, int numSamples, boolean pareto);

    // Keep the historical public signatures. Like the other entry points, these
    // helpers must verify the native library even when called before construction.
    public static byte[] compressWithProfileNative(String profileName, byte[] input) {
        OpenZLNative.load();
        return compressWithProfileCheckedNative(profileName, input);
    }

    public static byte[] compressWithSerializedNative(
            String profileName, byte[] serializedCompressor, byte[] input) {
        OpenZLNative.load();
        return compressWithSerializedCheckedNative(profileName, serializedCompressor, input);
    }

    private static native byte[] compressWithProfileCheckedNative(String profileName, byte[] input);
    private static native byte[] compressWithSerializedCheckedNative(
            String profileName, byte[] serializedCompressor, byte[] input);

    /**
     * Trains self-contained graphs, staging the input files as described by
     * {@link #trainCandidates(String, byte[][], TrainOptions)}.
     */
    public static byte[][] train(String profileName, byte[][] inputs, TrainOptions opts) {
        return train(profileName, inputs, null, opts);
    }

    /**
     * Trains self-contained graphs with the single profile argument accepted by
     * {@link #trainCandidates(String, byte[][], String, TrainOptions)}.
     */
    public static byte[][] train(String profileName, byte[][] inputs, String profileArgument, TrainOptions opts) {
        TrainOptions options = opts == null ? new TrainOptions() : opts;
        options.requireSelfContained();
        return java.util.Arrays.stream(trainCandidates(profileName, inputs, profileArgument, options))
                .map(TrainedCompressor::serializedCompressor).toArray(byte[][]::new);
    }

    private static native byte[][] trainFromDirectoryNative(String profileName, String dirPath,
            int maxTimeSecs, int threads, int numSamples, boolean pareto);

    public static byte[][] trainFromDirectory(String profileName, String dirPath, TrainOptions opts) {
        return trainFromDirectory(profileName, dirPath, null, opts);
    }

    /**
     * Trains self-contained graphs from an existing directory with the single profile argument
     * accepted by {@link #trainCandidatesFromDirectory(String, String, String, TrainOptions)}.
     */
    public static byte[][] trainFromDirectory(String profileName, String dirPath, String profileArgument,
            TrainOptions opts) {
        TrainOptions options = opts == null ? new TrainOptions() : opts;
        options.requireSelfContained();
        return java.util.Arrays.stream(trainCandidatesFromDirectory(profileName, dirPath, profileArgument, options))
                .map(TrainedCompressor::serializedCompressor).toArray(byte[][]::new);
    }

    /**
     * Trains graphs and returns any dictionary data needed to reload them. Each sample is
     * staged in a temporary directory, with null samples written as empty files.
     * The method attempts to remove the directory and its files before returning.
     */
    public static TrainedCompressor[] trainCandidates(String profileName, byte[][] inputs, TrainOptions opts) {
        return trainCandidates(profileName, inputs, null, opts);
    }

    /**
     * Trains from samples staged in a temporary directory with the single profile argument
     * accepted by {@link #trainCandidatesFromDirectory(String, String, String, TrainOptions)}.
     */
    public static TrainedCompressor[] trainCandidates(String profileName, byte[][] inputs, String profileArgument,
            TrainOptions opts) {
        Objects.requireNonNull(profileName, "profileName");
        Objects.requireNonNull(inputs, "inputs");
        TrainOptions options = opts == null ? new TrainOptions() : opts;
        options.validate();
        if (inputs.length == 0) throw new IllegalArgumentException("inputs must not be empty");
        try {
            java.nio.file.Path tmp = java.nio.file.Files.createTempDirectory("openzl-train");
            try {
                for (int i = 0; i < inputs.length; ++i) {
                    java.nio.file.Files.write(tmp.resolve(Integer.toString(i)),
                            inputs[i] == null ? new byte[0] : inputs[i]);
                }
                return trainCandidatesFromDirectory(profileName, tmp.toString(), profileArgument, options);
            } finally {
                try (var files = java.nio.file.Files.newDirectoryStream(tmp)) {
                    for (var file : files) java.nio.file.Files.deleteIfExists(file);
                }
                java.nio.file.Files.deleteIfExists(tmp);
            }
        } catch (java.io.IOException ex) {
            throw new IllegalStateException("Failed to prepare training inputs", ex);
        }
    }

    public static TrainedCompressor[] trainCandidatesFromDirectory(String profileName, String dirPath, TrainOptions opts) {
        return trainCandidatesFromDirectory(profileName, dirPath, null, opts);
    }

    /**
     * Trains graphs from an existing sample directory with one upstream profile argument. Use
     * an SDDL or SDDL2 description path, a one-byte CSV separator, or a compressor directory for
     * {@code numeric-ml-selector-64}. Pass null for profiles that have no argument or to use
     * a profile's default. Keep the SDDL description outside the sample directory.
     */
    public static TrainedCompressor[] trainCandidatesFromDirectory(String profileName, String dirPath,
            String profileArgument, TrainOptions opts) {
        Objects.requireNonNull(profileName, "profileName");
        Objects.requireNonNull(dirPath, "dirPath");
        TrainOptions options = opts == null ? new TrainOptions() : opts;
        options.validate();
        OpenZLNative.load();
        if (profileArgument == null) {
            return trainCandidatesFromDirectoryNative(profileName, dirPath,
                    options.maxTimeSecs, options.threads, options.numSamples, options.paretoFrontier,
                    options.maxNumCandidates, options.formatVersion, options.dictionaryTraining);
        }
        return trainCandidatesWithArgumentFromDirectoryNative(profileName, dirPath, profileArgument,
                options.maxTimeSecs, options.threads, options.numSamples, options.paretoFrontier,
                options.maxNumCandidates, options.formatVersion, options.dictionaryTraining);
    }

    private static native TrainedCompressor[] trainCandidatesFromDirectoryNative(String profileName, String dirPath,
            int maxTimeSecs, int threads, int numSamples, boolean pareto,
            int maxNumCandidates, int formatVersion, boolean dictionaryTraining);

    private static native TrainedCompressor[] trainCandidatesWithArgumentFromDirectoryNative(
            String profileName, String dirPath, String profileArgument,
            int maxTimeSecs, int threads, int numSamples, boolean pareto,
            int maxNumCandidates, int formatVersion, boolean dictionaryTraining);

    /** Replace the current graph with a saved candidate, including its optional dictionaries. */
    public void configureTrained(TrainedCompressor candidate) {
        ensureOpen();
        Objects.requireNonNull(candidate, "candidate");
        try {
            configureTrainedNative(candidate.profileName(), candidate.serializedCompressor(), candidate.dictionaryBundle());
        } finally {
            // Native configuration may have replaced the loader before failing.
            resolvedBundleId = null;
        }
    }

    private native void configureTrainedNative(String profileName, byte[] serialized, byte[] dictionaryBundle);

    /** Replace the decoding dictionary bundle. An empty array clears it; reset() retains it. */
    public void setDictionaryBundle(byte[] bundle) {
        ensureOpen();
        setDictionaryBundleNative(Objects.requireNonNull(bundle, "bundle"));
        resolvedBundleId = null;
    }

    private native void setDictionaryBundleNative(byte[] bundle);

    /**
     * Installs a lazy bundle provider for decoding. Null disables callbacks while
     * retaining the most recently loaded bundle. Only the most recent ID is
     * cached per compressor; reset retains it and close releases the provider.
     */
    public void setDictionaryBundleProvider(DictionaryBundleProvider provider) {
        ensureOpen();
        dictionaryBundleProvider = provider;
        resolvedBundleId = null;
    }

    /** Returns the frame's 32-byte bundle ID, or an empty array when absent. */
    public static byte[] getDictionaryBundleId(byte[] frame) {
        return DictionarySupport.bundleId(frame, 0, frame.length);
    }

    /** Reads a direct buffer's remaining frame without changing its position. */
    public static byte[] getDictionaryBundleId(ByteBuffer frame) {
        return DictionarySupport.bundleId(frame);
    }

    private void resolveDictionary(byte[] frame, int offset, int length) {
        if (dictionaryBundleProvider != null && length != 0) {
            resolveDictionary(DictionarySupport.bundleId(frame, offset, length));
        }
    }

    private void resolveDictionary(byte[] id) {
        ensureOpen();
        if (id.length == 0 || java.util.Arrays.equals(id, resolvedBundleId)) return;
        if (resolvingDictionary) throw new IllegalStateException("Recursive dictionary lookup");
        DictionaryBundleProvider provider = dictionaryBundleProvider;
        resolvingDictionary = true;
        try {
            byte[] bundle = DictionarySupport.resolve(provider, id);
            ensureOpen();
            if (provider != dictionaryBundleProvider) {
                throw new IllegalStateException("Dictionary provider changed during lookup");
            }
            setResolvedDictionaryBundleNative(bundle, id);
            resolvedBundleId = id;
        } finally {
            resolvingDictionary = false;
        }
    }

    private native void setResolvedDictionaryBundleNative(byte[] bundle, byte[] expectedId);

    /**
     * Enables the native tryGraph codec-output cache with an entry-payload budget.
     * Zero disables it (the default). The budget is not a limit on all native
     * memory. Only eligible deterministic single-input standard codecs are cached;
     * dictionary-backed/custom codecs are excluded. Changing the budget drops
     * existing entries. The setting survives reset and graph changes; close
     * releases the cache before the context can be reused by another instance.
     */
    public void setTryGraphCacheBudget(long bytes) {
        ensureOpen();
        if (bytes < 0) throw new IllegalArgumentException("Cache budget must not be negative");
        setTryGraphCacheBudgetNative(bytes);
    }

    /** Returns the configured entry-payload budget, or zero when disabled. */
    public long getTryGraphCacheBudget() {
        ensureOpen();
        return getTryGraphCacheBudgetNative();
    }

    private native void setTryGraphCacheBudgetNative(long bytes);
    private native long getTryGraphCacheBudgetNative();

    /**
     * Select the smallest encoding among these graphs for each input.
     * @throws IllegalArgumentException if no candidate is supplied or a candidate is {@link OpenZLGraph#UNKNOWN}
     */
    public void configureBruteForce(OpenZLGraph... candidates) {
        ensureOpen();
        Objects.requireNonNull(candidates, "candidates");
        if (candidates.length == 0) throw new IllegalArgumentException("At least one candidate graph is required");
        int[] ids = new int[candidates.length];
        for (int i = 0; i < ids.length; i++) {
            ids[i] = requireCompressionGraph(candidates[i], "candidate").id();
        }
        configureBruteForceNative(ids);
    }

    private native void configureBruteForceNative(int[] candidateIds);

    /**
     * Returns the binary graph configuration for storage. Keep the profile name and any
     * dictionary bundle needed to reload it with {@link #configureTrained(TrainedCompressor)}.
     */
    public byte[] serializeCompressor() {
        ensureOpen();
        return serializeCompressorNative();
    }

    private native byte[] serializeCompressorNative();

    @Override
    public void close() {
        cleanable.clean();
        nativeHandle = 0;
        dictionaryBundleProvider = null;
        resolvedBundleId = null;
    }

    private static synchronized void destroyCompressorHandle(long handle) {
        if (handle == 0) {
            return;
        }
        destroyCompressorHandleNative(handle);
    }

    private static native void destroyCompressorHandleNative(long handle);

    private static final class NativeHandleCleaner implements Runnable {
        private long handle;

        private NativeHandleCleaner(long handle) {
            this.handle = handle;
        }

        @Override
        public synchronized void run() {
            if (handle == 0) {
                return;
            }
            destroyCompressorHandle(handle);
            handle = 0;
        }
    }
}
