package io.github.hybledav;

import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import org.junit.jupiter.api.Test;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

import static io.github.hybledav.OpenZLProtobuf.Protocol.PROTO;
import static io.github.hybledav.OpenZLProtobuf.Protocol.ZL;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

class TestExplicitProtobufCache {
    @Test
    void explicitGraphsStayUsableAcrossWorkerCacheTurnover() throws Exception {
        var schemas = new ArrayList<>(schemas());
        var first = schemas.get(0);
        schemas.add(first);
        var input = new OpenZLStructuredProtoInputs();
        int tag = OpenZLStructuredProtoInputs.fieldTag(OpenZLStructuredProtoInputs.rootPathHash(), 1);
        var numbers = new ArrayList<Integer>();
        for (int i = 0; i < 128; i++) {
            numbers.add(i % 11);
        }
        input.writeRepeatedInt32Field(1, tag, numbers);
        input.writeStop();
        byte[] wire = DynamicMessage.newBuilder(first).setField(first.findFieldByNumber(1), numbers)
                .build().toByteArray();
        byte[] sample = input.snapshot();
        var options = new TrainOptions();
        options.maxNumCandidates = 1;
        options.formatVersion = 24;
        byte[] genericGraph = OpenZLProtobuf.train(new byte[][] {wire, wire}, PROTO, options, first.getFullName())[0];
        byte[] structuredGraph = OpenZLStructuredProtobuf.train(new byte[][] {sample, sample}, options, first)[0];

        var directInput = ByteBuffer.allocateDirect(wire.length).put(wire).flip();
        var output = ByteBuffer.allocateDirect(4096);
        try (var inspector = new OpenZLCompressor()) {
            for (var schema : schemas) {
                byte[] genericFrame = OpenZLProtobuf.convert(wire, PROTO, ZL, genericGraph, schema);
                assertEquals(24, inspector.inspect(genericFrame).formatVersion());
                assertArrayEquals(wire, OpenZLProtobuf.convert(genericFrame, ZL, PROTO, schema));
                assertArrayEquals(genericFrame, OpenZLProtobuf.convert(directInput, wire.length, PROTO, ZL,
                        genericGraph, schema));
                output.clear();
                int written = OpenZLProtobuf.convertInto(directInput, wire.length, PROTO, ZL,
                        genericGraph, schema, output);
                assertTrue(written > 0);
                byte[] fromDirect = new byte[written];
                output.get(fromDirect);
                assertArrayEquals(genericFrame, fromDirect);

                byte[] structuredFrame = OpenZLStructuredProtobuf.compress(input, structuredGraph, schema);
                assertEquals(24, inspector.inspect(structuredFrame).formatVersion());
                assertArrayEquals(wire, OpenZLStructuredProtobuf.decompress(structuredFrame, schema));
                assertArrayEquals(structuredFrame, OpenZLStructuredProtobuf.compressSample(sample, structuredGraph, schema));
                output.clear();
                written = OpenZLStructuredProtobuf.compressInto(input, structuredGraph, schema, output);
                assertTrue(written > 0);
                fromDirect = new byte[written];
                output.get(fromDirect);
                assertArrayEquals(structuredFrame, fromDirect);
            }
        }
    }

    private static List<Descriptors.Descriptor> schemas() throws Descriptors.DescriptorValidationException {
        var file = DescriptorProtos.FileDescriptorProto.newBuilder().setName("explicit-cache-fixture.proto")
                .setPackage("jni.cache");
        for (int index = 0; index < 6; index++) {
            file.addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("CacheCase" + index)
                    .addField(DescriptorProtos.FieldDescriptorProto.newBuilder().setName("numbers").setNumber(1)
                            .setType(DescriptorProtos.FieldDescriptorProto.Type.TYPE_INT32)
                            .setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_REPEATED)));
        }
        var descriptor = Descriptors.FileDescriptor.buildFrom(file.build(), new Descriptors.FileDescriptor[0]);
        OpenZLProtobuf.registerSchema(descriptor);
        return descriptor.getMessageTypes();
    }
}
