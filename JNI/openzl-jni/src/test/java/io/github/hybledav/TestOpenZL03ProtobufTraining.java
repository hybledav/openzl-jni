package io.github.hybledav;

import static org.junit.jupiter.api.Assertions.*;

import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import org.junit.jupiter.api.Test;

class TestOpenZL03ProtobufTraining {
    private static Descriptors.Descriptor schema(String name) throws Exception {
        var message = DescriptorProtos.DescriptorProto.newBuilder().setName(name)
                .addField(DescriptorProtos.FieldDescriptorProto.newBuilder().setName("numbers").setNumber(1)
                        .setType(DescriptorProtos.FieldDescriptorProto.Type.TYPE_INT32)
                        .setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_REPEATED));
        var file = DescriptorProtos.FileDescriptorProto.newBuilder().setName(name + ".proto")
                .setPackage("jni.release03").addMessageType(message).build();
        var descriptor = Descriptors.FileDescriptor.buildFrom(file, new Descriptors.FileDescriptor[0])
                .findMessageTypeByName(name);
        OpenZLProtobuf.registerSchema(DescriptorProtos.FileDescriptorSet.newBuilder().addFile(file).build().toByteArray());
        return descriptor;
    }

    private static byte[] sample(Descriptors.Descriptor descriptor, int seed) {
        return sample(descriptor, seed, 4096);
    }

    private static byte[] sample(Descriptors.Descriptor descriptor, int seed, int count) {
        var message = DynamicMessage.newBuilder(descriptor);
        for (int i = 0; i < count; i++) {
            message.addRepeatedField(descriptor.findFieldByNumber(1), i % 41 == 0 ? i + seed : 0);
        }
        return message.build().toByteArray();
    }

    @Test
    void automaticTrainingActuallyReplacesTheInitialGraphAndKeepsFramesReadable() throws Exception {
        var descriptor = schema("AutomaticTraining");
        String name = descriptor.getFullName();
        OpenZLProtobuf.configureTraining(name, 2);
        String initialGraph = OpenZLProtobuf.graphJson(name);
        byte[] first = sample(descriptor, 0);
        byte[] second = sample(descriptor, 1);
        byte[] before = OpenZLProtobuf.convert(first, OpenZLProtobuf.Protocol.PROTO, OpenZLProtobuf.Protocol.ZL, name);
        assertEquals(initialGraph, OpenZLProtobuf.graphJson(name), "One sample cannot satisfy the configured minimum");
        OpenZLProtobuf.convert(second, OpenZLProtobuf.Protocol.PROTO, OpenZLProtobuf.Protocol.ZL, name);
        assertNotEquals(initialGraph, OpenZLProtobuf.graphJson(name), "Training must not silently fail and keep the initial graph");
        byte[] after = OpenZLProtobuf.convert(first, OpenZLProtobuf.Protocol.PROTO, OpenZLProtobuf.Protocol.ZL, name);
        assertArrayEquals(first, OpenZLProtobuf.convert(before, OpenZLProtobuf.Protocol.ZL, OpenZLProtobuf.Protocol.PROTO, name));
        assertArrayEquals(first, OpenZLProtobuf.convert(after, OpenZLProtobuf.Protocol.ZL, OpenZLProtobuf.Protocol.PROTO, name));
    }

    @Test
    void defaultMinimumRetainsLargeSamplesUntilItCanTrain() throws Exception {
        var descriptor = schema("AutomaticTrainingDefaultMinimum");
        String initialGraph = OpenZLProtobuf.graphJson(descriptor);

        for (int i = 0; i < 4; i++) {
            byte[] payload = sample(descriptor, i, 40_960);
            assertTrue(payload.length > 64 * 1024);
            OpenZLProtobuf.convert(payload, OpenZLProtobuf.Protocol.PROTO, OpenZLProtobuf.Protocol.ZL, descriptor);
            if (i < 3) {
                assertEquals(initialGraph, OpenZLProtobuf.graphJson(descriptor));
            }
        }
        assertNotEquals(initialGraph, OpenZLProtobuf.graphJson(descriptor));
    }

    @Test
    void smallSamplesUseTheFullQueueAndImpossibleMinimumIsRejected() throws Exception {
        var descriptor = schema("AutomaticTrainingQueue");
        String name = descriptor.getFullName();
        var failure = assertThrows(IllegalArgumentException.class, () -> OpenZLProtobuf.configureTraining(name, 25));
        assertTrue(failure.getMessage().contains("24"));
        assertThrows(IllegalArgumentException.class, () -> OpenZLProtobuf.configureTraining(descriptor, 25));
        OpenZLProtobuf.configureTraining(name, 24);
        OpenZLProtobuf.configureTraining(name, 0);
        String initialGraph = OpenZLProtobuf.graphJson(name);

        int corpusSize = 0;
        for (int i = 0; i < 24; i++) {
            byte[] payload = sample(descriptor, i, 640);
            assertTrue(payload.length >= 1024);
            corpusSize += payload.length;
            OpenZLProtobuf.convert(payload, OpenZLProtobuf.Protocol.PROTO, OpenZLProtobuf.Protocol.ZL, name);
            if (i < 23) {
                assertEquals(initialGraph, OpenZLProtobuf.graphJson(name));
            }
        }
        assertTrue(corpusSize < 64 * 1024);
        assertNotEquals(initialGraph, OpenZLProtobuf.graphJson(name), "The bounded queue must still produce a fit");
    }

    @Test
    void explicitTrainingRetainsItsTargetFormatDuringConversion() throws Exception {
        var descriptor = schema("ExplicitTraining");
        String name = descriptor.getFullName();
        byte[][] samples = {sample(descriptor, 0), sample(descriptor, 1), sample(descriptor, 2)};
        TrainOptions options = new TrainOptions();
        options.formatVersion = 24;
        options.maxNumCandidates = 1;
        options.paretoFrontier = true;
        byte[][] trained = OpenZLProtobuf.train(samples, OpenZLProtobuf.Protocol.PROTO, options, name);
        assertEquals(1, trained.length);
        byte[] frame = OpenZLProtobuf.convert(samples[0], OpenZLProtobuf.Protocol.PROTO,
                OpenZLProtobuf.Protocol.ZL, trained[0], name);
        try (OpenZLCompressor inspector = new OpenZLCompressor()) {
            assertEquals(24, inspector.inspect(frame).formatVersion(), "The serializer context must not override the trained format");
        }
        assertArrayEquals(samples[0], OpenZLProtobuf.convert(frame,
                OpenZLProtobuf.Protocol.ZL, OpenZLProtobuf.Protocol.PROTO, name));
        options.dictionaryTraining = true;
        assertThrows(IllegalArgumentException.class,
                () -> OpenZLProtobuf.train(samples, OpenZLProtobuf.Protocol.PROTO, options, name));
    }
}
