package io.github.hybledav;

import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.Descriptors;
import com.google.protobuf.InvalidProtocolBufferException;

import java.nio.charset.StandardCharsets;
import java.nio.ByteBuffer;
import java.util.HashSet;
import java.util.Objects;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Bridging helpers for OpenZL's Protobuf support. The native implementation mirrors the
 * behaviour of the {@code protobuf_cli} utility: payloads can be converted between raw
 * protobuf, OpenZL, and JSON representations, and compressors can be trained directly
 * from protobuf samples.
 */
public final class OpenZLProtobuf {
    private OpenZLProtobuf() {}

    private static final Set<String> REGISTERED_FILE_NAMES = ConcurrentHashMap.newKeySet();

    /** Bounds serialized protobuf, decoded streams, and reflection reconstruction of a legacy frame. */
    public static byte[] decompress(byte[] frame, Descriptors.Descriptor descriptor, int maxWireBytes,
            long maxWorkingBytes) {
        Objects.requireNonNull(frame, "frame");
        Objects.requireNonNull(descriptor, "descriptor");
        if (maxWireBytes < 0) {
            throw new IllegalArgumentException("maxWireBytes must be non-negative");
        }
        OpenZLDecodedStreams.checkOutputLimit(frame, maxWorkingBytes);
        registerSchema(descriptor.getFile());
        return decompressBoundedNative(frame, descriptor.getFullName(), maxWireBytes, maxWorkingBytes);
    }

    private static native byte[] decompressBoundedNative(byte[] frame, String typeName, int maxWireBytes,
            long maxWorkingBytes);

    /**
     * Converts using a complete candidate returned by this class's trainCandidates.
     * The candidate's dictionary is available for both encoding and decoding.
     * Kept separate from convert(..., byte[], ...) to preserve calls passing null.
     */
    public static byte[] convertWithCandidate(byte[] payload, Protocol inputProtocol,
            Protocol outputProtocol, TrainedCompressor candidate, String messageType) {
        Objects.requireNonNull(candidate, "candidate");
        if (!"protobuf".equals(candidate.profileName())) {
            throw new IllegalArgumentException("A Protobuf training candidate is required");
        }
        return convertWithBundle(payload, inputProtocol, outputProtocol,
                candidate.serializedCompressor(), candidate.dictionaryBundle(), messageType);
    }

    public static byte[] convertWithCandidate(byte[] payload, Protocol inputProtocol,
            Protocol outputProtocol, TrainedCompressor candidate, Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(descriptor, "descriptor");
        registerSchema(descriptor.getFile());
        return convertWithCandidate(payload, inputProtocol, outputProtocol, candidate, descriptor.getFullName());
    }

    /**
     * Direct-buffer convenience for candidate conversions. Copies the requested
     * remaining bytes; leaves the source position and limit unchanged.
     */
    public static byte[] convertWithCandidate(ByteBuffer payload, int length, Protocol inputProtocol,
            Protocol outputProtocol, TrainedCompressor candidate, Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(payload, "payload");
        if (!payload.isDirect()) throw new IllegalArgumentException("payload must be direct");
        Objects.checkFromIndexSize(0, length, payload.remaining());
        byte[] bytes = new byte[length];
        payload.duplicate().get(bytes);
        return convertWithCandidate(bytes, inputProtocol, outputProtocol, candidate, descriptor);
    }

    /** Decodes an OpenZL Protobuf frame with a bundle, without needing its trained graph. */
    public static byte[] convertWithDictionary(byte[] frame, Protocol outputProtocol,
            byte[] bundle, String messageType) {
        return convertWithBundle(frame, Protocol.ZL, outputProtocol, null, bundle, messageType);
    }

    public static byte[] convertWithDictionary(byte[] frame, Protocol outputProtocol,
            byte[] bundle, Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(descriptor, "descriptor");
        registerSchema(descriptor.getFile());
        return convertWithDictionary(frame, outputProtocol, bundle, descriptor.getFullName());
    }

    /** Resolves a frame's dictionary by ID before entering native conversion. */
    public static byte[] convertWithDictionaryProvider(byte[] frame, Protocol outputProtocol,
            DictionaryBundleProvider provider, String messageType) {
        Objects.requireNonNull(provider, "provider");
        byte[] id = DictionarySupport.bundleId(frame, 0, frame.length);
        byte[] bundle = id.length == 0 ? new byte[0] : DictionarySupport.resolve(provider, id);
        return convertWithDictionary(frame, outputProtocol, bundle, messageType);
    }

    public static byte[] convertWithDictionaryProvider(byte[] frame, Protocol outputProtocol,
            DictionaryBundleProvider provider, Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(descriptor, "descriptor");
        registerSchema(descriptor.getFile());
        return convertWithDictionaryProvider(frame, outputProtocol, provider, descriptor.getFullName());
    }

    private static byte[] convertWithBundle(byte[] payload, Protocol inputProtocol,
            Protocol outputProtocol, byte[] graph, byte[] bundle, String messageType) {
        Objects.requireNonNull(payload, "payload");
        Objects.requireNonNull(inputProtocol, "inputProtocol");
        Objects.requireNonNull(outputProtocol, "outputProtocol");
        Objects.requireNonNull(bundle, "bundle");
        Objects.requireNonNull(messageType, "messageType");
        OpenZLNative.load();
        byte[] converted = convertWithBundleNative(payload, inputProtocol.id(), outputProtocol.id(),
                graph, bundle, messageType);
        if (converted == null) throw new IllegalStateException("Native protobuf conversion failed");
        return converted;
    }

    /** Releases the calling thread's cached dictionary conversion context. */
    public static void clearDictionaryCache() {
        OpenZLNative.load();
        clearDictionaryCacheNative();
    }

    private static native byte[] convertWithBundleNative(byte[] payload, int inputProtocol,
            int outputProtocol, byte[] graph, byte[] bundle, String messageType);
    private static native void clearDictionaryCacheNative();

    public enum Protocol {
        PROTO(0),
        ZL(1),
        JSON(2);

        private final int id;

        Protocol(int id) {
            this.id = id;
        }

        int id() {
            return id;
        }
    }

    /**
     * Converts the payload using the supplied message type.
     *
     * @param payload       input data, interpreted by {@code inputProtocol}
     * @param inputProtocol protocol describing {@code payload}
     * @param outputProtocol target protocol
     * @param messageType   fully-qualified protobuf message name
     */
    public static byte[] convert(byte[] payload,
            Protocol inputProtocol,
            Protocol outputProtocol,
            String messageType) {
        return convert(payload, inputProtocol, outputProtocol, null, messageType);
    }

    /**
     * Converts the payload, optionally supplying a trained compressor.
     */
    public static byte[] convert(byte[] payload,
            Protocol inputProtocol,
            Protocol outputProtocol,
            byte[] compressor,
            String messageType) {
        Objects.requireNonNull(payload, "payload");
        Objects.requireNonNull(inputProtocol, "inputProtocol");
        Objects.requireNonNull(outputProtocol, "outputProtocol");
        Objects.requireNonNull(messageType, "messageType");
        OpenZLNative.load();
        byte[] converted = convertNative(payload,
                inputProtocol.id(),
                outputProtocol.id(),
                compressor,
                messageType);
        if (converted == null) {
            throw new IllegalStateException("Native protobuf conversion failed");
        }
        return converted;
    }

    /**
     * Convenience wrapper for descriptor-backed conversions. The descriptor's defining file is
     * registered with the native bridge before conversion.
     */
    public static byte[] convert(byte[] payload,
            Protocol inputProtocol,
            Protocol outputProtocol,
            Descriptors.Descriptor descriptor) {
        return convert(payload, inputProtocol, outputProtocol, null, descriptor);
    }

    /**
     * Overrides the minimum number of protobuf samples collected before training a compressor for
     * the supplied descriptor. Values &lt;= 0 leave the default behaviour unchanged.
     */
    public static void configureTraining(Descriptors.Descriptor descriptor, int minSamples) {
        Objects.requireNonNull(descriptor, "descriptor");
        if (minSamples <= 0) {
            return;
        }
        registerSchema(descriptor.getFile());
        configureTraining(descriptor.getFullName(), minSamples);
    }

    /**
     * Overrides the minimum number of protobuf samples collected before training a compressor for
     * the supplied message type. Values &lt;= 0 leave the default behaviour unchanged.
     */
    public static void configureTraining(String messageType, int minSamples) {
        Objects.requireNonNull(messageType, "messageType");
        if (minSamples <= 0) {
            return;
        }
        OpenZLNative.load();
        configureTrainingNative(messageType, minSamples);
    }
    /**
     * Converts a sub-range of the payload, avoiding an intermediate array copy when the caller can
     * expose the backing buffer directly.
     */
    public static byte[] convert(byte[] payload,
            int offset,
            int length,
            Protocol inputProtocol,
            Protocol outputProtocol,
            Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(payload, "payload");
        Objects.requireNonNull(inputProtocol, "inputProtocol");
        Objects.requireNonNull(outputProtocol, "outputProtocol");
        Objects.requireNonNull(descriptor, "descriptor");
        if (offset < 0 || length < 0 || offset + length > payload.length) {
            throw new IndexOutOfBoundsException(
                    "Invalid offset/length: offset=" + offset + ", length=" + length
                            + ", payloadLength=" + payload.length);
        }
        registerSchema(descriptor.getFile());
        return convertSliceNative(payload,
                offset,
                length,
                inputProtocol.id(),
                outputProtocol.id(),
                null,
                descriptor.getFullName());
    }

    /**
     * Converts {@code length} bytes from a direct buffer's current position. Only
     * {@link Protocol#PROTO} input is supported. The source position and limit stay unchanged.
     */
    public static byte[] convert(ByteBuffer payload,
            int length,
            Protocol inputProtocol,
            Protocol outputProtocol,
            Descriptors.Descriptor descriptor) {
        return convert(payload, length, inputProtocol, outputProtocol, null, descriptor);
    }

    /**
     * Converts {@code length} bytes from a direct buffer's current position using an optional
     * compressor. The length must fit within the remaining bytes. Only {@link Protocol#PROTO}
     * input is supported. Read-only input is accepted and its position and limit stay unchanged.
     * The conversion uses the buffer directly without copying it to a Java array.
     */
    public static byte[] convert(ByteBuffer payload,
            int length,
            Protocol inputProtocol,
            Protocol outputProtocol,
            byte[] compressor,
            Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(payload, "payload");
        Objects.requireNonNull(inputProtocol, "inputProtocol");
        Objects.requireNonNull(outputProtocol, "outputProtocol");
        Objects.requireNonNull(descriptor, "descriptor");
        if (!payload.isDirect()) {
            throw new IllegalArgumentException("payload must be a direct ByteBuffer");
        }
        ByteBuffer input = positionedInput(payload, length);
        registerSchema(descriptor.getFile());
        return convertDirectNative(input,
                length,
                inputProtocol.id(),
                outputProtocol.id(),
                compressor,
                descriptor.getFullName());
    }

    /**
     * Converts {@code length} bytes from a direct buffer's current position into a direct output
     * buffer. Only {@link Protocol#PROTO} input is supported. The source position stays
     * unchanged. Returns the number of bytes written, or a negative encoded required-capacity
     * marker when the output buffer is too small.
     */
    public static int convertInto(ByteBuffer payload,
            int length,
            Protocol inputProtocol,
            Protocol outputProtocol,
            ByteBuffer output,
            Descriptors.Descriptor descriptor) {
        return convertInto(payload, length, inputProtocol, outputProtocol, null, descriptor, output);
    }

    /**
     * Converts {@code length} bytes from a direct buffer's current position using an optional
     * compressor. The length must fit within the remaining bytes. Only {@link Protocol#PROTO}
     * input is supported. Read-only input is accepted and its position stays unchanged.
     * On success the output position stays unchanged and the output limit marks the end of the
     * result. If the output is too small, returns a negative required-capacity marker and leaves
     * the output position and limit unchanged.
     */
    public static int convertInto(ByteBuffer payload,
            int length,
            Protocol inputProtocol,
            Protocol outputProtocol,
            byte[] compressor,
            Descriptors.Descriptor descriptor,
            ByteBuffer output) {
        Objects.requireNonNull(payload, "payload");
        Objects.requireNonNull(inputProtocol, "inputProtocol");
        Objects.requireNonNull(outputProtocol, "outputProtocol");
        Objects.requireNonNull(descriptor, "descriptor");
        Objects.requireNonNull(output, "output");
        if (!payload.isDirect()) {
            throw new IllegalArgumentException("payload must be a direct ByteBuffer");
        }
        if (!output.isDirect()) {
            throw new IllegalArgumentException("output must be a direct ByteBuffer");
        }
        if (output.isReadOnly()) throw new java.nio.ReadOnlyBufferException();
        ByteBuffer input = positionedInput(payload, length);
        registerSchema(descriptor.getFile());
        int outputPosition = output.position();
        int written = convertDirectIntoNative(input,
                length,
                inputProtocol.id(),
                outputProtocol.id(),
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

    private static ByteBuffer positionedInput(ByteBuffer payload, int length) {
        if (length < 0 || length > payload.remaining()) {
            throw new IllegalArgumentException("length out of bounds: " + length);
        }
        // JNI reads from the view's base address. Slicing rebases it without copying.
        return payload.position() == 0 ? payload : payload.slice();
    }

    /**
     * Descriptor-backed conversion with optional compressor.
     */
    public static byte[] convert(byte[] payload,
            Protocol inputProtocol,
            Protocol outputProtocol,
            byte[] compressor,
            Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(descriptor, "descriptor");
        registerSchema(descriptor.getFile());
        return convert(payload,
                inputProtocol,
                outputProtocol,
                compressor,
                descriptor.getFullName());
    }

    /**
     * Convenience for JSON payloads.
     */
    public static String convertJson(String payload,
            Protocol inputProtocol,
            Protocol outputProtocol,
            String messageType) {
        Objects.requireNonNull(payload, "payload");
        byte[] bytes = convert(payload.getBytes(StandardCharsets.UTF_8),
                inputProtocol,
                outputProtocol,
                messageType);
        return new String(bytes, StandardCharsets.UTF_8);
    }

    public static String convertJson(String payload,
            Protocol inputProtocol,
            Protocol outputProtocol,
            Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(descriptor, "descriptor");
        registerSchema(descriptor.getFile());
        return convertJson(payload,
                inputProtocol,
                outputProtocol,
                descriptor.getFullName());
    }

    /**
     * Trains a compressor using the provided message type.
     */
    public static byte[][] train(byte[][] samples,
            Protocol inputProtocol,
            TrainOptions options,
            String messageType) {
        Objects.requireNonNull(samples, "samples");
        Objects.requireNonNull(inputProtocol, "inputProtocol");
        Objects.requireNonNull(messageType, "messageType");
        for (int i = 0; i < samples.length; ++i) {
            if (samples[i] == null) {
                throw new NullPointerException("samples[" + i + "]");
            }
        }

        TrainOptions opts = options == null ? new TrainOptions() : options;
        opts.requireSelfContained();
        OpenZLNative.load();
        byte[][] trained = trainNative(samples,
                inputProtocol.id(),
                opts.maxTimeSecs,
                opts.threads,
                opts.numSamples,
                opts.paretoFrontier,
                opts.maxNumCandidates,
                opts.formatVersion,
                messageType);
        if (trained == null) {
            throw new IllegalStateException("Native protobuf training failed");
        }
        return trained;
    }

    /**
     * Trains complete Protobuf candidates, preserving optional dictionary bundles.
     * Candidate profile names are "protobuf"; load them with convertWithCandidate.
     */
    public static TrainedCompressor[] trainCandidates(byte[][] samples, Protocol inputProtocol,
            TrainOptions options, String messageType) {
        Objects.requireNonNull(samples, "samples");
        Objects.requireNonNull(inputProtocol, "inputProtocol");
        Objects.requireNonNull(messageType, "messageType");
        if (samples.length == 0) throw new IllegalArgumentException("samples must not be empty");
        for (byte[] sample : samples) Objects.requireNonNull(sample, "sample");
        TrainOptions opts = options == null ? new TrainOptions() : options;
        opts.validate();
        if (opts.dictionaryTraining && opts.formatVersion > 0 && opts.formatVersion < 25) {
            throw new IllegalArgumentException("Dictionary-backed frames require format 25 or newer");
        }
        OpenZLNative.load();
        TrainedCompressor[] trained = trainCandidatesNative(samples, inputProtocol.id(),
                opts.maxTimeSecs, opts.threads, opts.numSamples, opts.paretoFrontier,
                opts.maxNumCandidates, opts.formatVersion, opts.dictionaryTraining, messageType);
        if (trained == null) throw new IllegalStateException("Native protobuf training failed");
        return trained;
    }

    public static TrainedCompressor[] trainCandidates(byte[][] samples, Protocol inputProtocol,
            TrainOptions options, Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(descriptor, "descriptor");
        registerSchema(descriptor.getFile());
        return trainCandidates(samples, inputProtocol, options, descriptor.getFullName());
    }

    private static native TrainedCompressor[] trainCandidatesNative(byte[][] samples,
            int inputProtocol, int maxTimeSecs, int threads, int numSamples, boolean pareto,
            int maxNumCandidates, int formatVersion, boolean dictionaryTraining, String messageType);

    public static byte[][] train(byte[][] samples,
            Protocol inputProtocol,
            TrainOptions options,
            Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(descriptor, "descriptor");
        registerSchema(descriptor.getFile());
        return train(samples,
                inputProtocol,
                options,
                descriptor.getFullName());
    }

    /**
     * Returns a JSON representation of the native compressor graph used for the
     * provided protobuf message type.
     */
    public static String graphJson(String messageType) {
        Objects.requireNonNull(messageType, "messageType");
        OpenZLNative.load();
        String json = graphJsonNative(messageType);
        if (json == null) {
            throw new IllegalStateException("Native protobuf graph export failed");
        }
        return sanitizeGraphJson(json);
    }

    /**
     * Returns a JSON representation of a trained compressor instance.
     */
    public static String graphJsonFromCompressor(byte[] compressorBytes) {
        Objects.requireNonNull(compressorBytes, "compressorBytes");
        OpenZLNative.load();
        String json = graphJsonFromCompressorNative(compressorBytes);
        if (json == null) {
            throw new IllegalStateException("Native compressor graph export failed");
        }
        return sanitizeGraphJson(json);
    }

    /**
     * Descriptor-backed graph export.
     */
    public static String graphJson(Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(descriptor, "descriptor");
        registerSchema(descriptor.getFile());
        return graphJson(descriptor.getFullName());
    }

    /**
     * Returns a detailed JSON structure describing the native graph topology.
     */
    public static String graphDetailJson(String messageType) {
        Objects.requireNonNull(messageType, "messageType");
        OpenZLNative.load();
        String json = graphDetailJsonNative(messageType);
        if (json == null) {
            throw new IllegalStateException("Native protobuf graph detail export failed");
        }
        return sanitizeGraphJson(json);
    }

    /**
     * Descriptor-backed graph detail export.
     */
    public static String graphDetailJson(Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(descriptor, "descriptor");
        registerSchema(descriptor.getFile());
        return graphDetailJson(descriptor.getFullName());
    }

    private static String sanitizeGraphJson(String json) {
        if (json == null || json.isBlank()) {
            return json;
        }
        // OpenZL emits numeric object keys without quotes; make it valid JSON.
        String normalized = json.replaceAll("(?m)^(\\s*)(-?\\d+)(\\s*:)", "$1\"$2\"$3");
        normalized = normalized.replaceAll("([\\{,]\\s*)(-?\\d+)(\\s*:)", "$1\"$2\"$3");
        return prettyPrintJson(normalized);
    }

    private static String prettyPrintJson(String json) {
        StringBuilder out = new StringBuilder(json.length() + 128);
        int indent = 0;
        boolean inString = false;
        boolean escape = false;
        for (int i = 0; i < json.length(); i++) {
            char c = json.charAt(i);
            if (inString) {
                out.append(c);
                if (escape) {
                    escape = false;
                } else if (c == '\\') {
                    escape = true;
                } else if (c == '"') {
                    inString = false;
                }
                continue;
            }
            switch (c) {
                case '"':
                    inString = true;
                    out.append(c);
                    break;
                case '{':
                case '[':
                    out.append(c).append('\n');
                    indent++;
                    appendIndent(out, indent);
                    break;
                case '}':
                case ']':
                    out.append('\n');
                    indent = Math.max(0, indent - 1);
                    appendIndent(out, indent);
                    out.append(c);
                    break;
                case ',':
                    out.append(c).append('\n');
                    appendIndent(out, indent);
                    break;
                case ':':
                    out.append(": ");
                    break;
                default:
                    if (!Character.isWhitespace(c)) {
                        out.append(c);
                    }
                    break;
            }
        }
        return out.toString().trim();
    }

    private static void appendIndent(StringBuilder out, int indent) {
        for (int i = 0; i < indent; i++) {
            out.append("  ");
        }
    }

    /**
     * Registers all descriptors reachable from the supplied descriptor.
     */
    public static void registerSchema(Descriptors.Descriptor descriptor) {
        Objects.requireNonNull(descriptor, "descriptor");
        registerSchema(descriptor.getFile());
    }

    public static void registerSchema(Descriptors.FileDescriptor fileDescriptor) {
        Objects.requireNonNull(fileDescriptor, "fileDescriptor");
        Set<String> fileNames = new HashSet<>();
        collectFileNames(fileDescriptor, fileNames);
        if (fileNames.isEmpty()) {
            return;
        }
        synchronized (REGISTERED_FILE_NAMES) {
            if (REGISTERED_FILE_NAMES.containsAll(fileNames)) {
                return;
            }
        }
        DescriptorProtos.FileDescriptorSet descriptorSet = buildDescriptorSet(fileDescriptor);
        registerSchemaInternal(descriptorSet, fileNames);
    }

    public static void registerSchema(byte[] descriptorSet) {
        Objects.requireNonNull(descriptorSet, "descriptorSet");
        DescriptorProtos.FileDescriptorSet set;
        try {
            set = DescriptorProtos.FileDescriptorSet.parseFrom(descriptorSet);
        } catch (InvalidProtocolBufferException e) {
            throw new IllegalArgumentException("Invalid descriptor set", e);
        }
        if (set.getFileCount() == 0) {
            return;
        }
        Set<String> fileNames = new HashSet<>();
        for (DescriptorProtos.FileDescriptorProto file : set.getFileList()) {
            fileNames.add(file.getName());
        }
        registerSchemaInternal(set, fileNames);
    }

    private static DescriptorProtos.FileDescriptorSet buildDescriptorSet(
            Descriptors.FileDescriptor file) {
        DescriptorProtos.FileDescriptorSet.Builder builder =
                DescriptorProtos.FileDescriptorSet.newBuilder();
        Set<String> seen = new HashSet<>();
        collectFileDescriptors(file, builder, seen);
        return builder.build();
    }

    private static void collectFileDescriptors(Descriptors.FileDescriptor file,
            DescriptorProtos.FileDescriptorSet.Builder builder,
            Set<String> seen) {
        if (file == null) {
            return;
        }
        if (!seen.add(file.getName())) {
            return;
        }
        builder.addFile(file.toProto());
        for (Descriptors.FileDescriptor dependency : file.getDependencies()) {
            collectFileDescriptors(dependency, builder, seen);
        }
    }

    private static void collectFileNames(Descriptors.FileDescriptor file, Set<String> sink) {
        if (file == null) {
            return;
        }
        if (!sink.add(file.getName())) {
            return;
        }
        for (Descriptors.FileDescriptor dependency : file.getDependencies()) {
            collectFileNames(dependency, sink);
        }
    }

    public static long[] directIntoProfileValues() {
        OpenZLNative.load();
        long[] values = directIntoProfileNative();
        if (values == null || values.length < 5) {
            throw new IllegalStateException("Native direct-into profile snapshot failed");
        }
        return values;
    }

    public static DirectIntoProfileSnapshot directIntoProfile() {
        long[] values = directIntoProfileValues();
        return new DirectIntoProfileSnapshot(
                values[0] != 0L,
                values[1],
                values[2],
                values[3],
                values[4]);
    }

    public static long[] structuredProfileValues() {
        OpenZLNative.load();
        long[] values = structuredProfileNative();
        if (values == null || values.length < 6) {
            throw new IllegalStateException("Native structured profile snapshot failed");
        }
        return values;
    }

    public static StructuredProfileSnapshot structuredProfile() {
        long[] values = structuredProfileValues();
        return new StructuredProfileSnapshot(
                values[0] != 0L,
                values[1],
                values[2],
                values[3],
                values[4],
                values[5]);
    }

    public static final class DirectIntoProfileSnapshot {
        private final boolean enabled;
        private final long parseNanos;
        private final long serializeNanos;
        private final long writeNanos;
        private final long calls;

        public DirectIntoProfileSnapshot(boolean enabled,
                                         long parseNanos,
                                         long serializeNanos,
                                         long writeNanos,
                                         long calls) {
            this.enabled = enabled;
            this.parseNanos = parseNanos;
            this.serializeNanos = serializeNanos;
            this.writeNanos = writeNanos;
            this.calls = calls;
        }

        public boolean enabled() {
            return enabled;
        }

        public long parseNanos() {
            return parseNanos;
        }

        public long serializeNanos() {
            return serializeNanos;
        }

        public long writeNanos() {
            return writeNanos;
        }

        public long calls() {
            return calls;
        }
    }

    public static final class StructuredProfileSnapshot {
        private final boolean enabled;
        private final long pinNanos;
        private final long buildNanos;
        private final long compressNanos;
        private final long outNanos;
        private final long calls;

        public StructuredProfileSnapshot(boolean enabled,
                                         long pinNanos,
                                         long buildNanos,
                                         long compressNanos,
                                         long outNanos,
                                         long calls) {
            this.enabled = enabled;
            this.pinNanos = pinNanos;
            this.buildNanos = buildNanos;
            this.compressNanos = compressNanos;
            this.outNanos = outNanos;
            this.calls = calls;
        }

        public boolean enabled() {
            return enabled;
        }

        public long pinNanos() {
            return pinNanos;
        }

        public long buildNanos() {
            return buildNanos;
        }

        public long compressNanos() {
            return compressNanos;
        }

        public long outNanos() {
            return outNanos;
        }

        public long calls() {
            return calls;
        }
    }

    private static void registerSchemaInternal(
            DescriptorProtos.FileDescriptorSet descriptorSet,
            Set<String> fileNames) {
        if (descriptorSet == null || descriptorSet.getFileCount() == 0 || fileNames.isEmpty()) {
            return;
        }
        synchronized (REGISTERED_FILE_NAMES) {
            if (REGISTERED_FILE_NAMES.containsAll(fileNames)) {
                return;
            }
            OpenZLNative.load();
            registerSchemaNative(descriptorSet.toByteArray());
            REGISTERED_FILE_NAMES.addAll(fileNames);
        }
    }

    private static native byte[] convertNative(byte[] payload,
            int inputProtocol,
            int outputProtocol,
            byte[] compressor,
            String messageType);
    private static native byte[] convertSliceNative(byte[] payload,
            int offset,
            int length,
            int inputProtocol,
            int outputProtocol,
            byte[] compressor,
            String messageType);

    private static native byte[] convertDirectNative(ByteBuffer payload,
            int length,
            int inputProtocol,
            int outputProtocol,
            byte[] compressor,
            String messageType);

    private static native int convertDirectIntoNative(ByteBuffer payload,
            int length,
            int inputProtocol,
            int outputProtocol,
            byte[] compressor,
            String messageType,
            ByteBuffer output,
            int outputPosition,
            int outputLength);

    private static native long[] directIntoProfileNative();
    private static native long[] structuredProfileNative();

    private static native byte[][] trainNative(byte[][] samples,
            int inputProtocol,
            int maxTimeSecs,
            int threads,
            int numSamples,
            boolean pareto,
            int maxNumCandidates,
            int formatVersion,
            String messageType);

    private static native void configureTrainingNative(String messageType, int minSamples);

    private static native void registerSchemaNative(byte[] descriptorSet);

    private static native String graphJsonNative(String messageType);
    private static native String graphJsonFromCompressorNative(byte[] compressorBytes);

    private static native String graphDetailJsonNative(String messageType);
}
