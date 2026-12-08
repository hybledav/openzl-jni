package io.github.hybledav;

import com.google.protobuf.ByteString;
import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto.Type;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import org.junit.jupiter.api.Test;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

class TestStructuredProtoDecode {
    private static final int ROOT_HASH = 0x811c9dc5;
    private static final String LABEL = "líneas 🌍";
    private static final byte[] PAYLOAD = {0, (byte) 0xff, (byte) 0x80};
    private static final double NAN = Double.longBitsToDouble(0x7ff8000000000034L);

    @Test
    void preservesNestedFieldsAndCanonicalizesReorderedRecords() throws Exception {
        var file = DescriptorProtos.FileDescriptorProto.newBuilder()
                .setName("structured_decode_test.proto").setPackage("structured_decode_test").setSyntax("proto2")
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("Item")
                        .addField(field("label", 1, Type.TYPE_STRING))
                        .addField(field("value", 2, Type.TYPE_DOUBLE)))
                .addMessageType(DescriptorProtos.DescriptorProto.newBuilder().setName("Batch")
                        .addField(field("items", 1, Type.TYPE_MESSAGE).setTypeName(".structured_decode_test.Item")
                                .setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_REPEATED))
                        .addField(field("payload", 2, Type.TYPE_BYTES)))
                .build();
        var descriptor = Descriptors.FileDescriptor.buildFrom(file, new Descriptors.FileDescriptor[0]);
        var batch = descriptor.findMessageTypeByName("Batch");
        var item = descriptor.findMessageTypeByName("Item");
        var items = batch.findFieldByNumber(1);
        byte[] expected = DynamicMessage.newBuilder(batch)
                .addRepeatedField(items, item(item, LABEL, NAN))
                .addRepeatedField(items, item(item, "", -0.0))
                .setField(batch.findFieldByNumber(2), ByteString.copyFrom(PAYLOAD)).build().toByteArray();

        OpenZLProtobuf.registerSchema(DescriptorProtos.FileDescriptorSet.newBuilder().addFile(file)
                .build().toByteArray());
        for (boolean reordered : new boolean[] {false, true}) {
            byte[] frame = OpenZLStructuredProtoBridge.compressStructuredSampleNative(
                    sample(reordered), null, batch.getFullName());
            assertArrayEquals(expected, OpenZLStructuredProtoBridge.decompressStructuredNative(frame, batch.getFullName()));
            byte[] truncated = Arrays.copyOf(frame, frame.length - 1);
            assertThrows(IllegalStateException.class, () ->
                    OpenZLStructuredProtoBridge.decompressStructuredNative(truncated, batch.getFullName()));
            assertArrayEquals(expected, OpenZLStructuredProtoBridge.decompressStructuredNative(frame, batch.getFullName()));
        }
    }

    private static DescriptorProtos.FieldDescriptorProto.Builder field(String name, int number, Type type) {
        return DescriptorProtos.FieldDescriptorProto.newBuilder().setName(name).setNumber(number).setType(type)
                .setLabel(DescriptorProtos.FieldDescriptorProto.Label.LABEL_OPTIONAL);
    }

    private static DynamicMessage item(Descriptors.Descriptor type, String label, double value) {
        return DynamicMessage.newBuilder(type).setField(type.findFieldByNumber(1), label)
                .setField(type.findFieldByNumber(2), value).build();
    }

    private static byte[] sample(boolean reordered) {
        // The managed encoder's snapshot stores control streams followed by tagged value streams.
        int stop = 0, number = 5, text = 9, nested = 10;
        int[] ids = reordered ? new int[] {1, 2, 1, 1, 2, 2} : new int[] {1, 1, 2, 1, 2, 2};
        int[] types = reordered ? new int[] {nested, number, text, stop, text, number, stop, text, stop}
                : new int[] {nested, text, number, stop, text, number, stop, text, stop};
        byte[] labelBytes = LABEL.getBytes(StandardCharsets.UTF_8);
        int[] lengths = {2, labelBytes.length, 0, PAYLOAD.length};
        byte[] numbers = ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN).putDouble(NAN).putDouble(-0.0).array();
        int headerInts = 4 + ids.length + types.length + lengths.length + 4 * 3;
        var out = ByteBuffer.allocate(headerInts * Integer.BYTES + labelBytes.length + numbers.length
                + PAYLOAD.length + 3 * Integer.BYTES).order(ByteOrder.LITTLE_ENDIAN);
        out.putInt(ids.length * Integer.BYTES).putInt(types.length * Integer.BYTES)
                .putInt(lengths.length * Integer.BYTES).putInt(3);
        for (int id : ids) out.putInt(id);
        for (int type : types) out.putInt(type);
        for (int length : lengths) out.putInt(length);
        int path = extend(ROOT_HASH, 1);
        if (reordered) pack(out, extend(path, 2), number, numbers);
        pack(out, extend(path, 1), text, labelBytes, labelBytes.length, 0);
        if (!reordered) pack(out, extend(path, 2), number, numbers);
        pack(out, extend(ROOT_HASH, 2), text, PAYLOAD, PAYLOAD.length);
        return out.array();
    }

    private static void pack(ByteBuffer out, int hash, int kind, byte[] values, int... lengths) {
        int tag = hash & Integer.MAX_VALUE;
        out.putInt(tag == 0 ? 1 : tag).putInt(kind).putInt(values.length)
                .putInt(lengths.length * Integer.BYTES).put(values);
        for (int length : lengths) out.putInt(length);
    }

    private static int extend(int path, int field) {
        for (int shift = 0; shift < Integer.SIZE; shift += Byte.SIZE) {
            path = (path ^ ((field >>> shift) & 0xff)) * 0x01000193;
        }
        return path;
    }
}

// Test-only declarations for JNI entry points used by managed compression.
final class OpenZLStructuredProtoBridge {
    static native byte[] compressStructuredSampleNative(byte[] sample, byte[] compressor, String type);
    static native byte[] decompressStructuredNative(byte[] frame, String type);
}
