package io.github.hybledav;

import com.google.protobuf.CodedOutputStream;
import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.DescriptorProtos.DescriptorProto;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto.Label;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto.Type;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import com.google.protobuf.ExtensionRegistry;
import com.google.protobuf.UnknownFieldSet;
import org.junit.jupiter.api.BeforeAll;
import org.junit.jupiter.api.Test;

import java.io.ByteArrayOutputStream;
import java.lang.reflect.InvocationTargetException;
import java.nio.ByteBuffer;
import java.util.Arrays;

import static io.github.hybledav.OpenZLProtobuf.Protocol.JSON;
import static io.github.hybledav.OpenZLProtobuf.Protocol.PROTO;
import static io.github.hybledav.OpenZLProtobuf.Protocol.ZL;
import static org.junit.jupiter.api.Assertions.*;

class TestProtobufLosslessConversion {
    private static Descriptors.Descriptor schema;
    private static Descriptors.Descriptor newerSchema;
    private static byte[] trained;

    @BeforeAll
    static void setUp() throws Exception {
        schema = descriptor(false);
        newerSchema = descriptor(true);
        OpenZLProtobuf.registerSchema(schema);
        var root = DynamicMessage.newBuilder(schema);
        byte[] known = root.setField(schema.findFieldByNumber(1), "known payload".repeat(128))
                .build().toByteArray();
        var options = new TrainOptions();
        options.maxNumCandidates = 1;
        options.maxTimeSecs = 1;
        var candidates = OpenZLProtobuf.train(new byte[][] {known, known}, PROTO, options, schema);
        assertTrue(candidates.length > 0);
        trained = candidates[0];
    }

    @Test
    void rejectsUnknownFieldsFromNewerSchemaAcrossArrayAndDirectEntryPoints() throws Exception {
        var known = DynamicMessage.newBuilder(newerSchema)
                .setField(newerSchema.findFieldByNumber(1), "text");
        var rootUnknown = known.clone().setField(newerSchema.findFieldByNumber(99), 17).build();

        var childField = newerSchema.findFieldByNumber(2);
        var childSchema = childField.getMessageType();
        var child = DynamicMessage.newBuilder(childSchema)
                .setField(childSchema.findFieldByNumber(1), 123)
                .setField(childSchema.findFieldByNumber(77), "future value").build();
        var singularUnknown = known.clone().setField(childField, child).build();
        var repeatedField = newerSchema.findFieldByNumber(3);
        var repeatedUnknown = known.clone().addRepeatedField(repeatedField, child).build();

        var mapField = newerSchema.findFieldByNumber(4);
        var entrySchema = mapField.getMessageType();
        var entry = DynamicMessage.newBuilder(entrySchema)
                .setField(entrySchema.findFieldByNumber(1), "key")
                .setField(entrySchema.findFieldByNumber(2), child).build();
        var mapValueUnknown = known.clone().addRepeatedField(mapField, entry).build();
        for (var message : Arrays.asList(rootUnknown, singularUnknown, repeatedUnknown, mapValueUnknown)) {
            byte[] wire = message.toByteArray();
            // Rejection must occur before a candidate can silently discard the future field.
            assertRejected(wire, schema);
            byte[] forwarded = OpenZLProtobuf.convert(wire, PROTO, PROTO, schema);
            assertEquals(message, DynamicMessage.parseFrom(newerSchema, forwarded));
        }

        byte[] good = known.build().toByteArray();
        byte[] compressed = OpenZLProtobuf.convert(good, PROTO, ZL, trained, schema);
        assertArrayEquals(good, OpenZLProtobuf.convert(compressed, ZL, PROTO, schema));
    }

    @Test
    void rejectsUnknownMapEntryFieldsRatherThanDiscardingThemDuringParse() throws Exception {
        var mapField = schema.findFieldByNumber(4);
        var entrySchema = mapField.getMessageType();
        var entry = DynamicMessage.newBuilder(entrySchema)
                .setField(entrySchema.findFieldByNumber(1), "key")
                .setField(entrySchema.findFieldByNumber(2), DynamicMessage.newBuilder(
                        entrySchema.findFieldByNumber(2).getMessageType()).build())
                .setUnknownFields(UnknownFieldSet.newBuilder().addField(5,
                        UnknownFieldSet.Field.newBuilder().addVarint(13).build()).build())
                .build();
        byte[] wire = DynamicMessage.newBuilder(schema).addRepeatedField(mapField, entry).build().toByteArray();
        assertRejected(wire, schema);
        assertArrayEquals(wire, OpenZLProtobuf.convert(wire, PROTO, PROTO, schema));
        assertArrayEquals(wire, OpenZLProtobuf.convertUntrained(wire, PROTO, PROTO, schema.getFullName()));
        ByteBuffer direct = ByteBuffer.allocateDirect(wire.length).put(wire).flip();
        assertArrayEquals(wire, OpenZLProtobuf.convert(direct, wire.length, PROTO, PROTO, schema));
        ByteBuffer output = ByteBuffer.allocateDirect(wire.length);
        assertEquals(wire.length, OpenZLProtobuf.convertInto(direct, wire.length, PROTO, PROTO, output, schema));
        byte[] forwarded = new byte[wire.length];
        output.get(forwarded);
        assertArrayEquals(wire, forwarded);
    }

    @Test
    void validatesNestedAndDuplicateMapEntriesWithoutRejectingKnownMaps() throws Exception {
        var mapField = schema.findFieldByNumber(4);
        var entrySchema = mapField.getMessageType();
        var childSchema = entrySchema.findFieldByNumber(2).getMessageType();
        var firstChild = DynamicMessage.newBuilder(childSchema)
                .setField(childSchema.findFieldByNumber(1), 1).build();
        var secondChild = DynamicMessage.newBuilder(childSchema)
                .setField(childSchema.findFieldByNumber(1), 2).build();
        var entry = DynamicMessage.newBuilder(entrySchema).setField(entrySchema.findFieldByNumber(1), "duplicate");
        var first = entry.clone().setField(entrySchema.findFieldByNumber(2), firstChild).build();
        var second = entry.clone().setField(entrySchema.findFieldByNumber(2), secondChild).build();
        var duplicate = DynamicMessage.newBuilder(schema).addRepeatedField(mapField, first)
                .addRepeatedField(mapField, second).build().toByteArray();
        byte[] frame = OpenZLProtobuf.convertUntrained(duplicate, PROTO, ZL, schema.getFullName());
        var decoded = DynamicMessage.parseFrom(schema, OpenZLProtobuf.convert(frame, ZL, PROTO, schema));
        // DynamicMessage can expose duplicate map entries as repeated messages.
        // Their wire order must preserve the usual last-value-wins map semantics.
        int entryCount = decoded.getRepeatedFieldCount(mapField);
        assertTrue(entryCount > 0);
        assertEquals(second, decoded.getRepeatedField(mapField, entryCount - 1));
        assertArrayEquals(duplicate, OpenZLProtobuf.convert(duplicate, PROTO, PROTO, schema));

        // Unknown tags in an earlier duplicate map entry must prevent structured
        // compression even if a parser normalizes the map to its final value.
        var overwritten = first.toBuilder().setUnknownFields(UnknownFieldSet.newBuilder().addField(5,
                UnknownFieldSet.Field.newBuilder().addVarint(13).build()).build()).build();
        byte[] overwrittenWire = DynamicMessage.newBuilder(schema).addRepeatedField(mapField, overwritten)
                .addRepeatedField(mapField, second).build().toByteArray();
        assertRejected(overwrittenWire, schema);

        var nestedMap = childSchema.findFieldByNumber(5);
        var nestedEntryType = nestedMap.getMessageType();
        var nestedEntry = DynamicMessage.newBuilder(nestedEntryType)
                .setField(nestedEntryType.findFieldByNumber(1), "nested")
                .setField(nestedEntryType.findFieldByNumber(2), 5)
                .setUnknownFields(UnknownFieldSet.newBuilder().addField(9,
                        UnknownFieldSet.Field.newBuilder().addVarint(1).build()).build()).build();
        var nestedChild = DynamicMessage.newBuilder(childSchema).addRepeatedField(nestedMap, nestedEntry).build();
        byte[] nestedWire = DynamicMessage.newBuilder(schema).setField(schema.findFieldByNumber(2), nestedChild)
                .build().toByteArray();
        assertRejected(nestedWire, schema);

        // A zero-length map entry is legal and inserts the default key/value.
        byte[] emptyEntry = {0x22, 0};
        frame = OpenZLProtobuf.convertUntrained(emptyEntry, PROTO, ZL, schema.getFullName());
        decoded = DynamicMessage.parseFrom(schema, OpenZLProtobuf.convert(frame, ZL, PROTO, schema));
        assertEquals(1, decoded.getRepeatedFieldCount(mapField));
        var defaultEntry = (DynamicMessage) decoded.getRepeatedField(mapField, 0);
        assertEquals("", defaultEntry.getField(entrySchema.findFieldByNumber(1)));
        assertEquals(DynamicMessage.getDefaultInstance(childSchema), defaultEntry.getField(entrySchema.findFieldByNumber(2)));

        // Length validation uses signed protobuf sizes before creating sub-limits.
        byte[] oversizedEntry = {0x22, (byte) 0xff, (byte) 0xff, (byte) 0xff, (byte) 0xff, 0x0f};
        assertThrows(IllegalArgumentException.class,
                () -> OpenZLProtobuf.convert(oversizedEntry, PROTO, ZL, schema));
    }

    @Test
    void mapValidationRespectsProtobufRecursionLimit() throws Exception {
        var recursiveMap = DescriptorProto.newBuilder().setName("EntriesEntry")
                .setOptions(DescriptorProtos.MessageOptions.newBuilder().setMapEntry(true))
                .addField(field("key", 1, Type.TYPE_STRING))
                .addField(field("value", 2, Type.TYPE_INT32));
        var recursive = DescriptorProto.newBuilder().setName("Node").addNestedType(recursiveMap)
                .addField(field("child", 1, Type.TYPE_MESSAGE).setTypeName(".audit.recursion.Node"))
                .addField(field("entries", 2, Type.TYPE_MESSAGE).setTypeName(".audit.recursion.Node.EntriesEntry")
                        .setLabel(Label.LABEL_REPEATED));
        var type = Descriptors.FileDescriptor.buildFrom(DescriptorProtos.FileDescriptorProto.newBuilder()
                        .setName("audit-protobuf-recursion.proto").setPackage("audit.recursion").setSyntax("proto3")
                        .addMessageType(recursive).build(), new Descriptors.FileDescriptor[0])
                .findMessageTypeByName("Node");
        byte[] wire = {0x12, 0}; // Empty map entry at the innermost node.
        for (int depth = 0; depth < 110; depth++) {
            var bytes = new ByteArrayOutputStream();
            var output = CodedOutputStream.newInstance(bytes);
            output.writeByteArray(1, wire);
            output.flush();
            wire = bytes.toByteArray();
            if (depth == 19) {
                // The mapped leaf is within the normal parse/validation limit.
                byte[] frame = OpenZLProtobuf.convert(wire, PROTO, ZL, type);
                assertEquals(DynamicMessage.parseFrom(type, wire),
                        DynamicMessage.parseFrom(type, OpenZLProtobuf.convert(frame, ZL, PROTO, type)));
            }
        }
        byte[] tooDeep = wire;
        assertThrows(IllegalArgumentException.class, () -> OpenZLProtobuf.convert(tooDeep, PROTO, ZL, type));
    }

    @Test
    void rejectsKnownExtensionsAndNestedExtensions() throws Exception {
        var type = DescriptorProto.newBuilder().setName("Extendable")
                .addField(field("text", 1, Type.TYPE_STRING))
                .addExtensionRange(DescriptorProto.ExtensionRange.newBuilder().setStart(100).setEnd(200));
        var container = DescriptorProto.newBuilder().setName("Container")
                .addField(field("nested", 1, Type.TYPE_MESSAGE).setTypeName(".audit.extensions.Extendable"));
        var file = Descriptors.FileDescriptor.buildFrom(DescriptorProtos.FileDescriptorProto.newBuilder()
                .setName("audit-protobuf-extensions.proto").setPackage("audit.extensions").setSyntax("proto2")
                .addMessageType(type).addMessageType(container)
                .addExtension(field("extra", 100, Type.TYPE_INT32).setExtendee(".audit.extensions.Extendable"))
                .build(), new Descriptors.FileDescriptor[0]);
        var extendable = file.findMessageTypeByName("Extendable");
        var extension = file.findExtensionByName("extra");
        var parsedExtensions = ExtensionRegistry.newInstance();
        parsedExtensions.add(extension);
        var value = DynamicMessage.newBuilder(extendable).setField(extension, 123).build();
        byte[] wire = value.toByteArray();
        var failure = assertThrows(IllegalArgumentException.class,
                () -> OpenZLProtobuf.convert(wire, PROTO, ZL, extendable));
        assertTrue(failure.getMessage().contains("extension"), failure::getMessage);
        var raw = OpenZLProtobuf.convert(wire, PROTO, PROTO, extendable);
        assertEquals(value, DynamicMessage.parseFrom(extendable, raw, parsedExtensions));

        var envelope = file.findMessageTypeByName("Container");
        var nestedValue = DynamicMessage.newBuilder(envelope)
                .setField(envelope.findFieldByNumber(1), value).build();
        byte[] nestedWire = nestedValue.toByteArray();
        assertThrows(IllegalArgumentException.class,
                () -> OpenZLProtobuf.convert(nestedWire, PROTO, ZL, envelope));
        assertThrows(IllegalArgumentException.class,
                () -> OpenZLProtobuf.train(new byte[][] {nestedWire}, PROTO, null, envelope));
        assertEquals(nestedValue, DynamicMessage.parseFrom(envelope,
                OpenZLProtobuf.convert(nestedWire, PROTO, PROTO, envelope), parsedExtensions));
    }

    @Test
    void sliceValidationRejectsOverflowAtBothBoundaries() throws Exception {
        byte[] wire = DynamicMessage.newBuilder(schema)
                .setField(schema.findFieldByNumber(1), "sample").build().toByteArray();
        var slice = OpenZLProtobuf.class.getDeclaredMethod("convertSliceNative", byte[].class,
                int.class, int.class, int.class, int.class, byte[].class, String.class);
        slice.setAccessible(true);
        int[][] invalidRanges = {{1, Integer.MAX_VALUE}, {wire.length, Integer.MAX_VALUE},
                {Integer.MAX_VALUE, Integer.MAX_VALUE}, {-1, 1}, {1, -1}, {wire.length + 1, 0}};
        for (var range : invalidRanges) {
            assertThrows(IndexOutOfBoundsException.class,
                    () -> OpenZLProtobuf.convert(wire, range[0], range[1], PROTO, PROTO, schema));
            var failure = assertThrows(InvocationTargetException.class,
                    () -> slice.invoke(null, wire, range[0], range[1], 0, 0, null, schema.getFullName()));
            assertInstanceOf(IllegalArgumentException.class, failure.getCause());
        }
        assertArrayEquals(new byte[0], OpenZLProtobuf.convert(wire, wire.length, 0, PROTO, PROTO, schema));
        byte[] padded = new byte[wire.length + 4];
        System.arraycopy(wire, 0, padded, 2, wire.length);
        assertArrayEquals(wire, OpenZLProtobuf.convert(padded, 2, wire.length, PROTO, PROTO, schema));
        var directNative = OpenZLProtobuf.class.getDeclaredMethod("convertDirectNative", ByteBuffer.class,
                int.class, int.class, int.class, byte[].class, String.class);
        directNative.setAccessible(true);
        ByteBuffer direct = ByteBuffer.allocateDirect(wire.length).put(wire).flip();
        var failure = assertThrows(InvocationTargetException.class,
                () -> directNative.invoke(null, direct, Integer.MAX_VALUE, 0, 0, null, schema.getFullName()));
        assertInstanceOf(IllegalArgumentException.class, failure.getCause());
    }

    private static void assertRejected(byte[] wire, Descriptors.Descriptor descriptor) {
        var candidate = new TrainedCompressor("protobuf", trained, new byte[0]);
        assertUnknown(() -> OpenZLProtobuf.convert(wire, PROTO, ZL, descriptor));
        assertUnknown(() -> OpenZLProtobuf.convert(wire, PROTO, ZL, trained, descriptor));
        assertUnknown(() -> OpenZLProtobuf.convert(wire, PROTO, JSON, descriptor));
        assertUnknown(() -> OpenZLProtobuf.convert(wire, 0, wire.length, PROTO, ZL, descriptor));
        assertUnknown(() -> OpenZLProtobuf.convertUntrained(wire, PROTO, ZL, descriptor.getFullName()));
        assertUnknown(() -> OpenZLProtobuf.convertWithCandidate(wire, PROTO, ZL, candidate, descriptor));
        ByteBuffer direct = ByteBuffer.allocateDirect(wire.length + 5).position(3).put(wire).flip().position(3);
        assertUnknown(() -> OpenZLProtobuf.convert(direct, wire.length, PROTO, ZL, descriptor));
        assertUnknown(() -> OpenZLProtobuf.convert(direct, wire.length, PROTO, ZL, trained, descriptor));
        ByteBuffer output = ByteBuffer.allocateDirect(4096);
        assertUnknown(() -> OpenZLProtobuf.convertInto(direct, wire.length, PROTO, ZL, output, descriptor));
        assertUnknown(() -> OpenZLProtobuf.convertInto(direct, wire.length, PROTO, ZL, trained, descriptor, output));
        assertUnknown(() -> OpenZLProtobuf.convertWithCandidate(direct, wire.length, PROTO, ZL, candidate, descriptor));
        assertUnknown(() -> OpenZLProtobuf.train(new byte[][] {wire}, PROTO, null, descriptor));
        assertUnknown(() -> OpenZLProtobuf.trainCandidates(new byte[][] {wire}, PROTO, null, descriptor));
        assertEquals(3, direct.position());
        assertEquals(0, output.position());
        assertEquals(output.capacity(), output.limit());
    }

    private static void assertUnknown(org.junit.jupiter.api.function.Executable action) {
        var failure = assertThrows(IllegalArgumentException.class, action);
        assertTrue(failure.getMessage().contains("unknown"), failure::getMessage);
    }

    private static Descriptors.Descriptor descriptor(boolean newer) throws Exception {
        var childMap = DescriptorProto.newBuilder().setName("ValuesEntry")
                .setOptions(DescriptorProtos.MessageOptions.newBuilder().setMapEntry(true))
                .addField(field("key", 1, Type.TYPE_STRING))
                .addField(field("value", 2, Type.TYPE_INT32));
        var child = DescriptorProto.newBuilder().setName("Child").addNestedType(childMap)
                .addField(field("value", 1, Type.TYPE_INT32))
                .addField(field("values", 5, Type.TYPE_MESSAGE).setTypeName(".audit.unknown.Child.ValuesEntry")
                        .setLabel(Label.LABEL_REPEATED));
        var entry = DescriptorProto.newBuilder().setName("ChildByKeyEntry")
                .setOptions(DescriptorProtos.MessageOptions.newBuilder().setMapEntry(true))
                .addField(field("key", 1, Type.TYPE_STRING))
                .addField(field("value", 2, Type.TYPE_MESSAGE).setTypeName(".audit.unknown.Child"));
        var root = DescriptorProto.newBuilder().setName("Envelope").addNestedType(entry)
                .addField(field("text", 1, Type.TYPE_STRING))
                .addField(field("child", 2, Type.TYPE_MESSAGE).setTypeName(".audit.unknown.Child"))
                .addField(field("children", 3, Type.TYPE_MESSAGE).setTypeName(".audit.unknown.Child")
                        .setLabel(Label.LABEL_REPEATED))
                .addField(field("child_by_key", 4, Type.TYPE_MESSAGE).setTypeName(".audit.unknown.Envelope.ChildByKeyEntry")
                        .setLabel(Label.LABEL_REPEATED));
        if (newer) {
            root.addField(field("new_root", 99, Type.TYPE_INT32));
            child.addField(field("new_child", 77, Type.TYPE_STRING));
        }
        var proto = DescriptorProtos.FileDescriptorProto.newBuilder().setName("audit-protobuf-unknown.proto")
                .setPackage("audit.unknown").setSyntax("proto3").addMessageType(child).addMessageType(root).build();
        return Descriptors.FileDescriptor.buildFrom(proto, new Descriptors.FileDescriptor[0])
                .findMessageTypeByName("Envelope");
    }

    private static FieldDescriptorProto.Builder field(String name, int number, Type type) {
        return FieldDescriptorProto.newBuilder().setName(name).setNumber(number).setType(type)
                .setLabel(Label.LABEL_OPTIONAL);
    }
}
