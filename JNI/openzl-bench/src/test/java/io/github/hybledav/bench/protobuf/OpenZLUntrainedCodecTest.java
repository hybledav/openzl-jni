package io.github.hybledav.bench.protobuf;

import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import io.github.hybledav.OpenZLProtobuf;
import org.junit.jupiter.api.Test;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;

import static io.github.hybledav.OpenZLProtobuf.Protocol.PROTO;
import static io.github.hybledav.OpenZLProtobuf.Protocol.ZL;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

class OpenZLUntrainedCodecTest {
    @Test
    void keepsItsFramesWhileOtherConversionsTrainTheSameType() throws Exception {
        var descriptor = schema();
        String type = descriptor.getFullName();
        OpenZLProtobuf.configureTraining(descriptor, 2);
        var codec = new OpenZLUntrainedCodec(type);
        byte[] first = sample(descriptor, 0);
        byte[] second = sample(descriptor, 1);
        assertTrue(first.length >= 1024 && second.length >= 1024);
        String initialGraph = OpenZLProtobuf.graphJson(type);
        byte[] baseline = codec.encode(first);
        for (int iteration = 0; iteration < 4; iteration++) {
            assertArrayEquals(second, codec.decode(codec.encode(second)));
            assertArrayEquals(baseline, codec.encode(first));
        }
        assertEquals(initialGraph, OpenZLProtobuf.graphJson(type));

        var start = new CountDownLatch(1);
        var workers = Executors.newFixedThreadPool(2);
        try {
            var adaptive = workers.submit(() -> {
                start.await();
                OpenZLProtobuf.convert(first, PROTO, ZL, type);
                byte[] adapted = OpenZLProtobuf.convert(second, PROTO, ZL, type);
                assertArrayEquals(second, OpenZLProtobuf.convert(adapted, ZL, PROTO, type));
                return OpenZLProtobuf.graphJson(type);
            });
            var fixed = workers.submit(() -> {
                start.await();
                var workerCodec = codec.copyForThread();
                for (int iteration = 0; iteration < 8; iteration++) {
                    assertArrayEquals(baseline, workerCodec.encode(first));
                    assertArrayEquals(first, workerCodec.decode(baseline));
                }
                return workerCodec;
            });
            start.countDown();
            assertNotEquals(initialGraph, adaptive.get(30, TimeUnit.SECONDS));
            var workerCodec = fixed.get(30, TimeUnit.SECONDS);
            assertArrayEquals(baseline, workerCodec.encode(first));
            assertArrayEquals(first, workerCodec.decode(baseline));
        } finally {
            workers.shutdownNow();
        }
    }

    private static Descriptors.Descriptor schema() throws Descriptors.DescriptorValidationException {
        var message = DescriptorProtos.DescriptorProto.newBuilder().setName("FixedBenchmark")
                .addField(DescriptorProtos.FieldDescriptorProto.newBuilder().setName("numbers").setNumber(1)
                        .setType(DescriptorProtos.FieldDescriptorProto.Type.TYPE_INT32)
                        .setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_REPEATED));
        var file = DescriptorProtos.FileDescriptorProto.newBuilder().setName("openzl_fixed_benchmark.proto")
                .setPackage("bench.untrained").addMessageType(message).build();
        return Descriptors.FileDescriptor.buildFrom(file, new Descriptors.FileDescriptor[0])
                .findMessageTypeByName("FixedBenchmark");
    }

    private static byte[] sample(Descriptors.Descriptor descriptor, int seed) {
        var message = DynamicMessage.newBuilder(descriptor);
        for (int i = 0; i < 4096; i++) {
            message.addRepeatedField(descriptor.findFieldByNumber(1), i % 41 == 0 ? i + seed : 0);
        }
        return message.build().toByteArray();
    }
}
