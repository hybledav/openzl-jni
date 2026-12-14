package io.github.hybledav;

import com.google.protobuf.ByteString;
import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto.Type;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import org.junit.jupiter.api.Test;

import java.nio.ByteBuffer;
import java.nio.ReadOnlyBufferException;
import java.util.Arrays;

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

    @Test
    void evaluatesSnapshotsWithTheSameSizesAndIsolatesRejectedGraphs() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);
        var empty = new OpenZLStructuredProtoInputs();
        empty.writeStop();
        byte[][] samples = {sample(false).snapshot(), sample(true).snapshot(), empty.snapshot()};
        byte[][] graphs = {null, new byte[0], null};
        long expectedBytes = 0;
        for (byte[] input : samples) {
            expectedBytes += OpenZLStructuredProtobuf.compressSample(input, null, batch).length;
        }

        long[] result = OpenZLStructuredProtobuf.evaluateSamples(samples, graphs, batch);

        assertEquals(6, result.length);
        assertEquals(expectedBytes, result[0]);
        assertTrue(result[1] > 0);
        assertEquals(-1, result[2]);
        assertEquals(0, result[3]);
        assertEquals(expectedBytes, result[4]);
        assertTrue(result[5] > 0);
        assertThrows(IllegalStateException.class, () -> OpenZLStructuredProtobuf.evaluateSamples(
                new byte[][] {new byte[0]}, new byte[][] {null}, batch));
    }

    @Test
    void batchedEvaluationMatchesSingleSampleEncodingForATrainedGraph() throws Exception {
        var batch = testSchema().findMessageTypeByName("Batch");
        OpenZLProtobuf.registerSchema(batch);
        byte[][] samples = {sample(false).snapshot(), sample(true).snapshot()};
        var options = new TrainOptions();
        options.numSamples = samples.length;
        byte[][] trained = OpenZLStructuredProtobuf.train(samples, options, batch);
        assertTrue(trained.length > 0);

        long expectedBytes = 0;
        for (byte[] input : samples) {
            expectedBytes += OpenZLStructuredProtobuf.compressSample(input, trained[0], batch).length;
        }
        long[] result = OpenZLStructuredProtobuf.evaluateSamples(samples, new byte[][] {trained[0]}, batch);
        assertEquals(2, result.length);
        assertEquals(expectedBytes, result[0]);
        assertTrue(result[1] > 0);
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
