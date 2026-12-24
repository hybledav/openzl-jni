package io.github.hybledav;

import com.google.protobuf.ByteString;
import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto.Type;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import org.junit.jupiter.api.Test;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.ReadOnlyBufferException;
import java.util.Arrays;
import java.util.ArrayList;
import java.util.List;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotSame;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class TestStructuredProtoDecode {
    private static final String LABEL = "líneas 🌍";
    private static final byte[] PAYLOAD = {0, (byte) 0xff, (byte) 0x80};
    private static final double NAN = Double.longBitsToDouble(0x7ff8000000000034L);
    private static final long WORKING_LIMIT = 1024 * 1024;

    @Test
    void enforcesStreamAndProtobufLimitsForValidFrames() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);
        byte[] expected = DynamicMessage.newBuilder(batch)
                .setField(batch.findFieldByNumber(2), ByteString.copyFromUtf8("record payload ".repeat(80)))
                .build().toByteArray();
        byte[] legacy = OpenZLProtobuf.convert(expected, OpenZLProtobuf.Protocol.PROTO, OpenZLProtobuf.Protocol.ZL, batch);
        assertArrayEquals(expected, OpenZLProtobuf.decompress(legacy, batch, expected.length, WORKING_LIMIT));
        assertThrows(IllegalStateException.class, () ->
                OpenZLProtobuf.decompress(legacy, batch, expected.length - 1, WORKING_LIMIT));

        for (boolean reordered : new boolean[] {false, true}) {
            byte[] frame = OpenZLStructuredProtobuf.compress(sample(reordered), null, batch);
            byte[] decoded = OpenZLStructuredProtobuf.decompress(frame, batch);
            assertArrayEquals(decoded, OpenZLStructuredProtobuf.decompress(frame, batch, decoded.length, WORKING_LIMIT));
            assertThrows(IllegalStateException.class, () ->
                    OpenZLStructuredProtobuf.decompress(frame, batch, decoded.length - 1, WORKING_LIMIT));

            var workspace = new OpenZLDecodedStreams.Workspace(4096);
            int packedBytes = OpenZLDecodedStreams.visit(frame, workspace,
                    OpenZLStructuredProtobuf.FIELD_STREAM_TAG_METADATA_KEY, opened -> {
                        assertArrayEquals(decoded,
                                OpenZLStructuredProtobuf.reconstruct(opened, batch, decoded.length, WORKING_LIMIT));
                        assertThrows(IllegalStateException.class, () ->
                                OpenZLStructuredProtobuf.reconstruct(opened, batch, decoded.length - 1, WORKING_LIMIT));
                        return opened.packedSize();
                    });
            assertTrue(packedBytes > 0);
            OpenZLDecodedStreams.checkOutputLimit(frame, packedBytes);
            assertThrows(IllegalStateException.class, () -> OpenZLDecodedStreams.checkOutputLimit(frame, packedBytes - 1L));
        }
    }

    @Test
    void distinguishesLayoutMismatchFromCorruptionAndReconstructionFailure() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);
        var input = new OpenZLStructuredProtoInputs();
        int tag = OpenZLStructuredProtoInputs.fieldTag(OpenZLStructuredProtoInputs.rootPathHash(), 2);
        input.writeBytesField(2, tag, ByteString.copyFrom(PAYLOAD));
        input.writeStop();
        byte[] expected = DynamicMessage.newBuilder(batch)
                .setField(batch.findFieldByNumber(2), ByteString.copyFrom(PAYLOAD)).build().toByteArray();
        byte[] structured = OpenZLStructuredProtobuf.compress(input, null, batch);
        byte[] legacy = OpenZLProtobuf.convertUntrained(expected, OpenZLProtobuf.Protocol.PROTO,
                OpenZLProtobuf.Protocol.ZL, batch.getFullName());

        assertThrows(OpenZLLayoutMismatchException.class,
                () -> OpenZLStructuredProtobuf.decompress(legacy, batch, 1024, WORKING_LIMIT));
        assertThrows(OpenZLLayoutMismatchException.class,
                () -> OpenZLProtobuf.decompress(structured, batch, 1024, WORKING_LIMIT));
        OpenZLDecodedStreams.visit(legacy, new OpenZLDecodedStreams.Workspace(4096),
                OpenZLStructuredProtobuf.FIELD_STREAM_TAG_METADATA_KEY, opened -> {
                    assertThrows(OpenZLLayoutMismatchException.class,
                            () -> OpenZLStructuredProtobuf.reconstruct(opened, batch, 1024, WORKING_LIMIT));
                    return null;
                });
        assertEquals(IllegalStateException.class, assertThrows(IllegalStateException.class,
                () -> OpenZLStructuredProtobuf.decompress(Arrays.copyOf(structured, structured.length - 1),
                        batch, 1024, WORKING_LIMIT)).getClass());
        assertEquals(IllegalStateException.class, assertThrows(IllegalStateException.class,
                () -> OpenZLStructuredProtobuf.decompress(structured, batch, 1, WORKING_LIMIT)).getClass());
    }

    @Test
    void legacyValueBytesThatLookLikeControlHeadersStillAllowFallback() throws Exception {
        final int magic = 0x5A4C5053;
        var descriptor = testSchema().findMessageTypeByName("MagicRecord");
        OpenZLProtobuf.registerSchema(descriptor);
        byte[] unknown = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putInt(magic).putInt(99).array();
        byte[] shortHeader = Arrays.copyOf(unknown, 4);
        for (byte[] bytes : new byte[][] {unknown, shortHeader}) {
            var message = DynamicMessage.newBuilder(descriptor)
                    .setField(descriptor.findFieldByNumber(1), List.of(magic, 1))
                    .setField(descriptor.findFieldByNumber(2), List.of(magic, 1)) // Duplicate control-kind lookalike.
                    .setField(descriptor.findFieldByNumber(3), List.of(Float.intBitsToFloat(magic), Float.intBitsToFloat(2)))
                    .setField(descriptor.findFieldByNumber(4), List.of(Double.longBitsToDouble((3L << 32) | magic)))
                    .setField(descriptor.findFieldByNumber(5), ByteString.copyFrom(bytes)).build();
            byte[] expected = message.toByteArray();
            byte[] legacy = OpenZLProtobuf.convertUntrained(expected, OpenZLProtobuf.Protocol.PROTO,
                    OpenZLProtobuf.Protocol.ZL, descriptor.getFullName());
            byte[] untagged = removeStreamTags(legacy);
            for (byte[] frame : new byte[][] {legacy, untagged}) {
                assertArrayEquals(expected, OpenZLProtobuf.decompress(frame, descriptor, 1024, WORKING_LIMIT));
                assertThrows(OpenZLLayoutMismatchException.class,
                        () -> OpenZLStructuredProtobuf.decompress(frame, descriptor, 1024, WORKING_LIMIT));
                OpenZLDecodedStreams.visit(frame, new OpenZLDecodedStreams.Workspace(4096),
                        OpenZLStructuredProtobuf.FIELD_STREAM_TAG_METADATA_KEY, opened -> {
                            assertThrows(OpenZLLayoutMismatchException.class,
                                    () -> OpenZLStructuredProtobuf.reconstruct(opened, descriptor, 1024, WORKING_LIMIT));
                            return null;
                        });
            }
            // Verify that the re-encoded frame really exercises the untagged
            // scanner with all three magic-like kinds and a duplicate kind.
            OpenZLDecodedStreams.visit(untagged, new OpenZLDecodedStreams.Workspace(4096), 0, opened -> {
                ByteBuffer packed = ByteBuffer.wrap(opened.packedBytes(), 0, opened.packedSize()).order(ByteOrder.LITTLE_ENDIAN);
                int streams = packed.getInt();
                int[] lookalikes = new int[4];
                for (int stream = 0; stream < streams; stream++) {
                    packed.getInt(); packed.getInt(); packed.getInt();
                    assertEquals(0, packed.getInt(), "Expected output without metadata");
                    packed.getInt();
                    int size = packed.getInt();
                    int lengths = packed.getInt();
                    int payload = packed.position();
                    if (size >= 4 && packed.getInt(payload) == magic) {
                        int kind = size >= 8 ? packed.getInt(payload + 4) : 0;
                        if (kind >= 1 && kind <= 3) lookalikes[kind]++;
                        else lookalikes[0]++;
                    }
                    packed.position(payload + size + lengths);
                }
                assertEquals(2, lookalikes[1]);
                assertEquals(1, lookalikes[2]);
                assertEquals(1, lookalikes[3]);
                assertTrue(lookalikes[0] > 0);
                return null;
            });
        }
    }

    @Test
    void untaggedStructuredValueLookalikesRemainOrdinaryValues() throws Exception {
        final int magic = 0x5A4C5053;
        var descriptor = testSchema().findMessageTypeByName("MagicRecord");
        OpenZLProtobuf.registerSchema(descriptor);
        byte[] bytes = ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putInt(magic).putInt(1).array();
        var message = DynamicMessage.newBuilder(descriptor)
                .setField(descriptor.findFieldByNumber(1), List.of(magic, 1))
                .setField(descriptor.findFieldByNumber(5), ByteString.copyFrom(bytes)).build();
        var input = new OpenZLStructuredProtoInputs();
        int root = OpenZLStructuredProtoInputs.rootPathHash();
        input.writeRepeatedInt32Field(1, OpenZLStructuredProtoInputs.fieldTag(root, 1), List.of(magic, 1));
        input.writeBytesField(5, OpenZLStructuredProtoInputs.fieldTag(root, 5), ByteString.copyFrom(bytes));
        input.writeStop();
        byte[] frame = removeStreamTags(OpenZLStructuredProtobuf.compress(input, null, descriptor));
        assertArrayEquals(message.toByteArray(), OpenZLStructuredProtobuf.decompress(frame, descriptor));
        assertThrows(OpenZLLayoutMismatchException.class,
                () -> OpenZLProtobuf.decompress(frame, descriptor, 1024, WORKING_LIMIT));
    }

    private static byte[] removeStreamTags(byte[] frame) {
        try (var codec = new OpenZLCompressor(OpenZLGraph.GENERIC)) {
            List<TypedInput> inputs = new ArrayList<>();
            for (TypedOutput output : codec.decompressOutputs(frame)) {
                switch (output.type()) {
                    case SERIAL: inputs.add(TypedInput.serial(output.bytes())); break;
                    case STRUCT: inputs.add(TypedInput.structs(output.bytes(), output.elementWidth())); break;
                    case NUMERIC: inputs.add(TypedInput.numeric(output.bytes(), output.elementWidth())); break;
                    case STRING: inputs.add(TypedInput.strings(output.bytes(), output.stringLengths())); break;
                    default: throw new AssertionError("Unexpected stream type");
                }
            }
            return codec.compressInputs(inputs.toArray(new TypedInput[0]));
        }
    }

    @Test
    void normalizesOverwrittenValuesWithinTheReconstructionBudget() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);
        var inputs = new OpenZLStructuredProtoInputs();
        int tag = OpenZLStructuredProtoInputs.fieldTag(OpenZLStructuredProtoInputs.rootPathHash(), 2);
        inputs.writeBytesField(2, tag, ByteString.copyFromUtf8("original".repeat(150)));
        var updated = ByteString.copyFromUtf8("updated");
        inputs.writeBytesField(2, tag, updated);
        inputs.writeStop();

        byte[] frame = OpenZLStructuredProtobuf.compress(inputs, null, batch);
        byte[] expected = DynamicMessage.newBuilder(batch).setField(batch.findFieldByNumber(2), updated)
                .build().toByteArray();
        assertArrayEquals(expected, OpenZLStructuredProtobuf.decompress(frame, batch, 64, WORKING_LIMIT));
        OpenZLDecodedStreams.visit(frame, new OpenZLDecodedStreams.Workspace(4096),
                OpenZLStructuredProtobuf.FIELD_STREAM_TAG_METADATA_KEY, opened -> {
                    var rejected = assertThrows(IllegalStateException.class, () ->
                            OpenZLStructuredProtobuf.reconstruct(opened, batch, 64, opened.packedSize()));
                    assertTrue(rejected.getMessage().contains("reconstruction budget"), rejected::getMessage);
                    assertArrayEquals(expected, OpenZLStructuredProtobuf.reconstruct(opened, batch, 64, WORKING_LIMIT));
                    return null;
                });
    }

    @Test
    void boundsLegacyReflectionIndependentlyOfDecodedStreams() throws Exception {
        var descriptor = testSchema().findMessageTypeByName("RequiredRecord");
        byte[] expected = DynamicMessage.newBuilder(descriptor)
                .setField(descriptor.findFieldByNumber(1), ByteString.copyFromUtf8("record".repeat(200)))
                .build().toByteArray();
        byte[] frame = OpenZLProtobuf.convert(expected, OpenZLProtobuf.Protocol.PROTO, OpenZLProtobuf.Protocol.ZL,
                descriptor);
        OpenZLDecodedStreams.checkOutputLimit(frame, 2048);
        var rejected = assertThrows(IllegalStateException.class, () ->
                OpenZLProtobuf.decompress(frame, descriptor, expected.length, 2048));
        assertTrue(rejected.getMessage().contains("reconstruction budget"), rejected::getMessage);
        assertArrayEquals(expected, OpenZLProtobuf.decompress(frame, descriptor, expected.length, WORKING_LIMIT));
    }

    @Test
    void preservesNestedFieldsAndCanonicalizesReorderedRecords() throws Exception {
        var descriptor = testSchema();
        var batch = descriptor.findMessageTypeByName("Batch");
        var item = descriptor.findMessageTypeByName("Item");
        var items = batch.findFieldByNumber(1);
        byte[] expected = DynamicMessage.newBuilder(batch)
                .addRepeatedField(items, item(item, LABEL, NAN))
                .addRepeatedField(items, item(item, "", -0.0))
                .setField(batch.findFieldByNumber(2), ByteString.copyFrom(PAYLOAD)).build().toByteArray();

        OpenZLProtobuf.registerSchema(batch);
        for (boolean reordered : new boolean[] {false, true}) {
            var input = sample(reordered);
            byte[] frame = OpenZLStructuredProtobuf.compress(input, null, batch);
            assertArrayEquals(expected, OpenZLStructuredProtobuf.decompress(frame, batch));
            byte[] fromSample = OpenZLStructuredProtobuf.compressSample(input.snapshot(), null, batch);
            assertArrayEquals(expected, OpenZLStructuredProtobuf.decompress(fromSample, batch));

            ByteBuffer output = ByteBuffer.allocateDirect(frame.length + 7);
            output.position(7);
            assertThrows(ReadOnlyBufferException.class, () ->
                    OpenZLStructuredProtobuf.compressInto(input, null, batch, output.asReadOnlyBuffer()));
            int written = OpenZLStructuredProtobuf.compressInto(input, null, batch, output);
            assertTrue(written > 0);
            assertEquals(7, output.position());
            assertEquals(written, output.remaining());
            byte[] direct = new byte[written];
            output.get(direct);
            assertArrayEquals(expected, OpenZLStructuredProtobuf.decompress(direct, batch));

            byte[] truncated = Arrays.copyOf(frame, frame.length - 1);
            assertThrows(IllegalStateException.class, () ->
                    OpenZLStructuredProtobuf.decompress(truncated, batch));
            assertArrayEquals(expected, OpenZLStructuredProtobuf.decompress(frame, batch));
        }
    }

    @Test
    void decodesIntoReusableStorageAndAllocatesWhenTheMessageDoesNotFit() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);
        var input = new OpenZLStructuredProtoInputs();
        input.writeBytesField(2, OpenZLStructuredProtoInputs.fieldTag(
                OpenZLStructuredProtoInputs.rootPathHash(), 2), ByteString.copyFrom(PAYLOAD));
        input.writeStop();

        byte[] frame = OpenZLStructuredProtobuf.compress(input, null, batch);
        byte[] padded = Arrays.copyOf(frame, frame.length + 37);
        Arrays.fill(padded, frame.length, padded.length, (byte) 0xff);
        byte[] expected = OpenZLStructuredProtobuf.decompress(frame, batch);
        var workspace = new OpenZLStructuredProtobuf.DecodeWorkspace(expected.length + 1);
        byte[] scratch = workspace.decompress(padded, frame.length, batch);
        assertArrayEquals(expected, Arrays.copyOf(scratch, workspace.length()));
        assertSame(scratch, workspace.decompress(frame, frame.length, batch));

        byte[] large = OpenZLStructuredProtobuf.compress(sample(false), null, batch);
        byte[] expanded = workspace.decompress(large, large.length, batch);
        assertNotSame(scratch, expanded);
        assertEquals(expanded.length, workspace.length());
        assertArrayEquals(OpenZLStructuredProtobuf.decompress(large, batch), expanded);

        assertThrows(IllegalStateException.class, () -> workspace.decompress(frame, frame.length - 1, batch));
        assertSame(scratch, workspace.decompress(frame, frame.length, batch));
        assertEquals(expected.length, workspace.length());
    }

    @Test
    void preservesEarlierBytesWhenAFieldStreamGrows() throws Exception {
        var descriptor = testSchema();
        var batch = descriptor.findMessageTypeByName("Batch");
        var item = descriptor.findMessageTypeByName("Item");
        var items = batch.findFieldByNumber(1);
        String large = LABEL.repeat(128);
        ByteString smallBytes = ByteString.copyFrom(PAYLOAD);
        ByteString largeBytes = ByteString.copyFromUtf8(LABEL.repeat(32)).concat(ByteString.copyFromUtf8(large));
        var inputs = new OpenZLStructuredProtoInputs();
        int root = OpenZLStructuredProtoInputs.rootPathHash();
        int nested = OpenZLStructuredProtoInputs.extendPathHash(root, 1);
        int tag = OpenZLStructuredProtoInputs.fieldTag(nested, 1);
        int bytesTag = OpenZLStructuredProtoInputs.fieldTag(nested, 3);
        inputs.writeRepeatedMessageHeader(1, 2);
        inputs.writeStringField(1, tag, LABEL);
        inputs.writeBytesField(3, bytesTag, smallBytes);
        inputs.writeStop();
        inputs.writeStringField(1, tag, large);
        inputs.writeBytesField(3, bytesTag, largeBytes);
        inputs.writeStop();
        inputs.writeStop();

        var expected = DynamicMessage.newBuilder(batch)
                .addRepeatedField(items, DynamicMessage.newBuilder(item)
                        .setField(item.findFieldByNumber(1), LABEL)
                        .setField(item.findFieldByNumber(3), smallBytes).build())
                .addRepeatedField(items, DynamicMessage.newBuilder(item)
                        .setField(item.findFieldByNumber(1), large)
                        .setField(item.findFieldByNumber(3), largeBytes).build())
                .build().toByteArray();

        OpenZLProtobuf.registerSchema(batch);
        byte[] frame = OpenZLStructuredProtobuf.compress(inputs, null, batch);
        assertArrayEquals(expected, OpenZLStructuredProtobuf.decompress(frame, batch));
        byte[] fromSample = OpenZLStructuredProtobuf.compressSample(inputs.snapshot(), null, batch);
        assertArrayEquals(expected, OpenZLStructuredProtobuf.decompress(fromSample, batch));
    }

    @Test
    void keepsOuterFrameAliveAcrossNestedTrainedVisitsAndDecodeFailures() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);
        var first = sample(false);
        var second = sample(true);
        var options = new TrainOptions();
        options.numSamples = 2;
        var graphs = OpenZLStructuredProtobuf.train(
                new byte[][] {first.snapshot(), second.snapshot()}, options, batch);
        assertTrue(graphs.length > 0);
        byte[] outer = OpenZLStructuredProtobuf.compress(first, graphs[0], batch);
        byte[] inner = OpenZLStructuredProtobuf.compress(second, graphs[0], batch);
        byte[] expectedOuter = OpenZLStructuredProtobuf.decompress(outer, batch);
        byte[] expectedInner = OpenZLStructuredProtobuf.decompress(inner, batch);
        int key = OpenZLStructuredProtobuf.FIELD_STREAM_TAG_METADATA_KEY;
        var a = new OpenZLDecodedStreams.Workspace(4096);
        var b = new OpenZLDecodedStreams.Workspace(4096);
        for (int i = 0; i < 3; i++) {
            byte[] actual = OpenZLDecodedStreams.visit(outer, a, key, opened -> {
                byte[] nested = OpenZLDecodedStreams.visit(inner, b, key, frame ->
                        OpenZLStructuredProtobuf.reconstruct(frame, batch, expectedInner.length, WORKING_LIMIT));
                assertArrayEquals(expectedInner, nested);
                return OpenZLStructuredProtobuf.reconstruct(opened, batch, expectedOuter.length, WORKING_LIMIT);
            });
            assertArrayEquals(expectedOuter, actual);
        }

        assertThrows(IllegalStateException.class, () ->
                OpenZLDecodedStreams.visit(inner, inner.length - 1, b, key, frame -> frame.packedSize()));
        byte[] recovered = OpenZLDecodedStreams.visit(outer, a, key, frame ->
                OpenZLStructuredProtobuf.reconstruct(frame, batch, expectedOuter.length, WORKING_LIMIT));
        assertArrayEquals(expectedOuter, recovered);
    }

    @Test
    void trainsWithVaryingSnapshotSizes() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);

        var shortInput = new OpenZLStructuredProtoInputs();
        shortInput.writeBytesField(2, OpenZLStructuredProtoInputs.fieldTag(
                OpenZLStructuredProtoInputs.rootPathHash(), 2), ByteString.copyFrom(PAYLOAD));
        shortInput.writeStop();
        var longInput = sample(false);
        byte[][] samples = {shortInput.snapshot(), longInput.snapshot(), sample(true).snapshot()};
        var options = new TrainOptions();
        options.numSamples = samples.length;
        byte[][] graphs = OpenZLStructuredProtobuf.train(samples, options, batch);
        assertTrue(graphs.length > 0);
    }

    @Test
    void retainsTheTrainedFormatAndLimitsReturnedCandidates() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);
        var input = sample(false);
        byte[][] samples = {input.snapshot(), sample(true).snapshot()};
        var options = new TrainOptions();
        options.formatVersion = 24;
        options.paretoFrontier = true;
        options.maxNumCandidates = 1;
        byte[][] graphs = OpenZLStructuredProtobuf.train(samples, options, batch);
        assertEquals(1, graphs.length);

        byte[] defaultFrame = OpenZLStructuredProtobuf.compress(input, null, batch);
        byte[] expected = OpenZLStructuredProtobuf.decompress(defaultFrame, batch);
        byte[] arrayFrame = OpenZLStructuredProtobuf.compress(input, graphs[0], batch);
        byte[] sampleFrame = OpenZLStructuredProtobuf.compressSample(samples[0], graphs[0], batch);
        var output = ByteBuffer.allocateDirect(4096);
        int written = OpenZLStructuredProtobuf.compressInto(input, graphs[0], batch, output);
        assertTrue(written > 0);
        byte[] directFrame = new byte[written];
        output.get(directFrame);

        try (var inspector = new OpenZLCompressor()) {
            assertEquals(27, inspector.inspect(defaultFrame).formatVersion());
            for (byte[] frame : new byte[][] {arrayFrame, sampleFrame, directFrame}) {
                assertEquals(24, inspector.inspect(frame).formatVersion());
                assertArrayEquals(expected, OpenZLStructuredProtobuf.decompress(frame, batch));
            }
        }
    }

    @Test
    void rejectsUnsupportedStructuredTrainingOptions() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);
        byte[][] samples = {sample(false).snapshot()};
        var options = new TrainOptions();
        options.dictionaryTraining = true;
        var dictionary = assertThrows(IllegalArgumentException.class,
                () -> OpenZLStructuredProtobuf.train(samples, options, batch));
        assertTrue(dictionary.getMessage().contains("Dictionary bundles"));

        options.dictionaryTraining = false;
        options.maxNumCandidates = -1;
        assertThrows(IllegalArgumentException.class,
                () -> OpenZLStructuredProtobuf.train(samples, options, batch));

        options.maxNumCandidates = 0;
        options.formatVersion = Integer.MAX_VALUE;
        assertThrows(IllegalArgumentException.class,
                () -> OpenZLStructuredProtobuf.train(samples, options, batch));

        // The engine recognizes format 8, but structured graphs require newer codecs.
        options.formatVersion = 8;
        assertThrows(IllegalArgumentException.class,
                () -> OpenZLStructuredProtobuf.train(samples, options, batch));
    }

    @Test
    void acceptsOlderFramesThatOmitTheFinalStop() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);
        int root = OpenZLStructuredProtoInputs.rootPathHash();
        int itemPath = OpenZLStructuredProtoInputs.extendPathHash(root, 1);
        var items = batch.findFieldByNumber(1);
        var expected = DynamicMessage.newBuilder(batch)
                .addRepeatedField(items, item(items.getMessageType(), LABEL, 5))
                .build().toByteArray();

        for (boolean reordered : new boolean[] {false, true}) {
            var inputs = new OpenZLStructuredProtoInputs();
            inputs.writeRepeatedMessageHeader(1, 1);
            int labelTag = OpenZLStructuredProtoInputs.fieldTag(itemPath, 1);
            int valueTag = OpenZLStructuredProtoInputs.fieldTag(itemPath, 2);
            if (reordered) inputs.writeDoubleField(2, valueTag, 5);
            inputs.writeStringField(1, labelTag, LABEL);
            if (!reordered) inputs.writeDoubleField(2, valueTag, 5);
            inputs.writeStop();

            var frame = OpenZLStructuredProtobuf.compress(inputs, null, batch);
            assertArrayEquals(expected, OpenZLStructuredProtobuf.decompress(frame, batch));
            var workspace = new OpenZLStructuredProtobuf.DecodeWorkspace(expected.length);
            assertArrayEquals(expected, workspace.decompress(frame, frame.length, batch));
            assertEquals(expected.length, workspace.length());
        }

        var empty = OpenZLStructuredProtobuf.compress(new OpenZLStructuredProtoInputs(), null, batch);
        assertArrayEquals(new byte[0], OpenZLStructuredProtobuf.decompress(empty, batch));
    }

    @Test
    void compressesLargeControlStreamsBeforeReusingTheWorkspace() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        var items = batch.findFieldByNumber(1);
        var item = item(items.getMessageType(), LABEL, 5);
        var expected = DynamicMessage.newBuilder(batch);
        var inputs = new OpenZLStructuredProtoInputs();
        int path = OpenZLStructuredProtoInputs.extendPathHash(OpenZLStructuredProtoInputs.rootPathHash(), 1);
        int labelTag = OpenZLStructuredProtoInputs.fieldTag(path, 1);
        int valueTag = OpenZLStructuredProtoInputs.fieldTag(path, 2);
        int rows = 24 * 1024;
        inputs.writeRepeatedMessageHeader(1, rows);
        for (int i = 0; i < rows; i++) {
            inputs.writeStringField(1, labelTag, LABEL);
            inputs.writeDoubleField(2, valueTag, 5);
            inputs.writeStop();
            expected.addRepeatedField(items, item);
        }
        inputs.writeStop();

        var frame = OpenZLStructuredProtobuf.compress(inputs, null, batch);
        assertArrayEquals(expected.build().toByteArray(), OpenZLStructuredProtobuf.decompress(frame, batch));
        inputs.reset().writeStop();
        var empty = OpenZLStructuredProtobuf.compress(inputs, null, batch);
        assertArrayEquals(new byte[0], OpenZLStructuredProtobuf.decompress(empty, batch));
    }

    @Test
    void rejectsIncompleteStructuredMessages() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);

        var incomplete = new OpenZLStructuredProtoInputs();
        incomplete.writeRepeatedMessageHeader(1, 2);
        incomplete.writeStop();
        byte[] missingChild = OpenZLStructuredProtobuf.compress(incomplete, null, batch);
        assertThrows(IllegalStateException.class, () -> OpenZLStructuredProtobuf.decompress(missingChild, batch));
    }

    private static Descriptors.FileDescriptor testSchema() throws Descriptors.DescriptorValidationException {
        var file = DescriptorProtos.FileDescriptorProto.newBuilder()
                .setName("structured_decode_test.proto").setPackage("structured_decode_test").setSyntax("proto2")
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("Item")
                        .addField(field("label", 1, Type.TYPE_STRING))
                        .addField(field("value", 2, Type.TYPE_DOUBLE))
                        .addField(field("payload", 3, Type.TYPE_BYTES)))
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("Batch")
                        .addField(field("items", 1, Type.TYPE_MESSAGE).setTypeName(".structured_decode_test.Item")
                                .setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_REPEATED))
                        .addField(field("payload", 2, Type.TYPE_BYTES)))
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("MagicRecord")
                        .addField(field("signed_values", 1, Type.TYPE_INT32).setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_REPEATED))
                        .addField(field("unsigned_values", 2, Type.TYPE_UINT32).setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_REPEATED))
                        .addField(field("floats", 3, Type.TYPE_FLOAT).setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_REPEATED))
                        .addField(field("doubles", 4, Type.TYPE_DOUBLE).setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_REPEATED))
                        .addField(field("payload", 5, Type.TYPE_BYTES)))
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("RequiredRecord")
                        .addField(field("payload", 1, Type.TYPE_BYTES)
                                .setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_REQUIRED)))
                .build();
        return Descriptors.FileDescriptor.buildFrom(file, new Descriptors.FileDescriptor[0]);
    }

    private static DescriptorProtos.FieldDescriptorProto.Builder field(String name, int number, Type type) {
        return DescriptorProtos.FieldDescriptorProto.newBuilder().setName(name).setNumber(number).setType(type)
                .setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_OPTIONAL);
    }

    private static DynamicMessage item(Descriptors.Descriptor type, String label, double value) {
        return DynamicMessage.newBuilder(type).setField(type.findFieldByNumber(1), label)
                .setField(type.findFieldByNumber(2), value).build();
    }

    private static OpenZLStructuredProtoInputs sample(boolean reordered) {
        var inputs = new OpenZLStructuredProtoInputs();
        int root = OpenZLStructuredProtoInputs.rootPathHash();
        int path = OpenZLStructuredProtoInputs.extendPathHash(root, 1);
        int labelTag = OpenZLStructuredProtoInputs.fieldTag(path, 1);
        int valueTag = OpenZLStructuredProtoInputs.fieldTag(path, 2);
        inputs.writeRepeatedMessageHeader(1, 2);
        if (reordered) inputs.writeDoubleField(2, valueTag, NAN);
        inputs.writeStringField(1, labelTag, LABEL);
        if (!reordered) inputs.writeDoubleField(2, valueTag, NAN);
        inputs.writeStop();
        inputs.writeStringField(1, labelTag, "");
        inputs.writeDoubleField(2, valueTag, -0.0);
        inputs.writeStop();
        inputs.writeBytesField(2, OpenZLStructuredProtoInputs.fieldTag(root, 2), ByteString.copyFrom(PAYLOAD));
        inputs.writeStop();
        return inputs;
    }
}
