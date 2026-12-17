package io.github.hybledav;

import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto.Type;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.function.Executable;

import java.nio.ByteBuffer;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class TestStructuredProtoSchemas {
    private static final String SCHEMA_PACKAGE = "structured_graph_schemas";

    @Test
    void rejectsSelfRecursiveSchemaForDefaultCompression() throws Exception {
        var node = schema().findMessageTypeByName("Node");
        OpenZLProtobuf.registerSchema(node);
        var inputs = new OpenZLStructuredProtoInputs();
        inputs.writeStop();

        assertRecursiveSchema(() -> OpenZLStructuredProtobuf.compress(inputs, null, node));
        assertRecursiveSchema(() -> OpenZLStructuredProtobuf.compressInto(
                inputs, null, node, ByteBuffer.allocateDirect(4096)));
        assertRecursiveSchema(() -> OpenZLStructuredProtobuf.compressSample(inputs.snapshot(), null, node));
    }

    @Test
    void rejectsMutuallyRecursiveSchemaForTraining() throws Exception {
        var first = schema().findMessageTypeByName("First");
        OpenZLProtobuf.registerSchema(first);
        var inputs = new OpenZLStructuredProtoInputs();
        inputs.writeStop();

        assertRecursiveSchema(() -> OpenZLStructuredProtobuf.train(
                new byte[][] { inputs.snapshot() }, null, first));
    }

    @Test
    void acceptsAcyclicParentsThatShareAChildDescriptor() throws Exception {
        var pair = schema().findMessageTypeByName("Pair");
        OpenZLProtobuf.registerSchema(pair);
        var child = pair.findFieldByNumber(1).getMessageType();
        var inputs = new OpenZLStructuredProtoInputs();
        var expected = DynamicMessage.newBuilder(pair);
        for (int field = 1; field <= 2; field++) {
            int path = OpenZLStructuredProtoInputs.extendPathHash(
                    OpenZLStructuredProtoInputs.rootPathHash(), field);
            int tag = OpenZLStructuredProtoInputs.fieldTag(path, 1);
            inputs.writeMessageHeader(field);
            inputs.writeInt32Field(1, tag, field * 10);
            inputs.writeStop();
            expected.setField(pair.findFieldByNumber(field), DynamicMessage.newBuilder(child)
                    .setField(child.findFieldByNumber(1), field * 10).build());
        }
        inputs.writeStop();

        byte[] frame = OpenZLStructuredProtobuf.compress(inputs, null, pair);
        assertArrayEquals(expected.build().toByteArray(), OpenZLStructuredProtobuf.decompress(frame, pair));
    }

    private static void assertRecursiveSchema(Executable operation) {
        var failure = assertThrows(IllegalStateException.class, operation);
        assertTrue(failure.getMessage().contains("Recursive protobuf schema"), failure::getMessage);
    }

    private static Descriptors.FileDescriptor schema() throws Descriptors.DescriptorValidationException {
        var file = DescriptorProtos.FileDescriptorProto.newBuilder()
                .setName("structured_graph_schemas.proto")
                .setPackage(SCHEMA_PACKAGE)
                .setSyntax("proto3")
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("Node")
                        .addField(messageField("child", 1, "Node")))
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("First")
                        .addField(messageField("second", 1, "Second")))
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("Second")
                        .addField(messageField("first", 1, "First")))
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("Child")
                        .addField(DescriptorProtos.FieldDescriptorProto.newBuilder()
                                .setName("value").setNumber(1).setType(Type.TYPE_INT32)))
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("Pair")
                        .addField(messageField("left", 1, "Child"))
                        .addField(messageField("right", 2, "Child")))
                .build();
        return Descriptors.FileDescriptor.buildFrom(file, new Descriptors.FileDescriptor[0]);
    }

    private static DescriptorProtos.FieldDescriptorProto.Builder messageField(
            String name, int number, String type) {
        return DescriptorProtos.FieldDescriptorProto.newBuilder().setName(name).setNumber(number)
                .setType(Type.TYPE_MESSAGE).setTypeName("." + SCHEMA_PACKAGE + "." + type);
    }
}
