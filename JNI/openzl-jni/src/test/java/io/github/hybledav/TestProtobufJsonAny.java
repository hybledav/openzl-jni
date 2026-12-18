package io.github.hybledav;

import com.google.protobuf.Any;
import com.google.protobuf.AnyProto;
import com.google.protobuf.ByteString;
import com.google.protobuf.DescriptorProtos;
import com.google.protobuf.DescriptorProtos.DescriptorProto;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto.Label;
import com.google.protobuf.DescriptorProtos.FieldDescriptorProto.Type;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import com.google.protobuf.UnknownFieldSet;
import org.junit.jupiter.api.BeforeAll;
import org.junit.jupiter.api.Test;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;

import static io.github.hybledav.OpenZLProtobuf.Protocol.JSON;
import static io.github.hybledav.OpenZLProtobuf.Protocol.PROTO;
import static io.github.hybledav.OpenZLProtobuf.Protocol.ZL;
import static org.junit.jupiter.api.Assertions.*;

class TestProtobufJsonAny {
    private static final String PAYLOAD_TYPE = "type.googleapis.com/audit.jsonany.Payload";
    private static final String ANY_TYPE = "type.googleapis.com/google.protobuf.Any";
    private static Descriptors.Descriptor payloadType;
    private static Descriptors.Descriptor envelopeType;

    @BeforeAll
    static void setUp() throws Exception {
        var entry = DescriptorProto.newBuilder().setName("EntriesEntry")
                .setOptions(DescriptorProtos.MessageOptions.newBuilder().setMapEntry(true))
                .addField(field("key", 1, Type.TYPE_STRING))
                .addField(field("value", 2, Type.TYPE_INT32));
        var payload = DescriptorProto.newBuilder().setName("Payload")
                .addNestedType(entry)
                .addField(field("text", 1, Type.TYPE_STRING))
                .addField(field("entries", 2, Type.TYPE_MESSAGE)
                        .setTypeName(".audit.jsonany.Payload.EntriesEntry")
                        .setLabel(Label.LABEL_REPEATED));
        var envelope = DescriptorProto.newBuilder().setName("Envelope")
                .addField(field("content", 1, Type.TYPE_MESSAGE).setTypeName(".google.protobuf.Any"));
        var file = Descriptors.FileDescriptor.buildFrom(DescriptorProtos.FileDescriptorProto.newBuilder()
                .setName("audit-json-any.proto").setPackage("audit.jsonany").setSyntax("proto3")
                .addDependency(AnyProto.getDescriptor().getName())
                .addMessageType(payload).addMessageType(envelope).build(),
                new Descriptors.FileDescriptor[] {AnyProto.getDescriptor()});
        payloadType = file.findMessageTypeByName("Payload");
        envelopeType = file.findMessageTypeByName("Envelope");
        OpenZLProtobuf.registerSchema(envelopeType);
    }

    @Test
    void knownAnyCanRoundTripThroughJson() throws Exception {
        var map = payloadType.findFieldByNumber(2);
        var entryType = map.getMessageType();
        var entry = DynamicMessage.newBuilder(entryType)
                .setField(entryType.findFieldByNumber(1), "example")
                .setField(entryType.findFieldByNumber(2), 5).build();
        var message = payload().addRepeatedField(map, entry).build();
        var wire = envelope(pack(message.toByteString())).toByteArray();
        byte[] json = OpenZLProtobuf.convert(wire, PROTO, JSON, envelopeType);
        String rendered = new String(json, StandardCharsets.UTF_8);
        assertTrue(rendered.contains(PAYLOAD_TYPE), rendered);
        assertTrue(rendered.contains("known payload"), rendered);

        byte[] restored = OpenZLProtobuf.convert(json, JSON, PROTO, envelopeType);
        assertEquals(message, DynamicMessage.parseFrom(payloadType, embedded(restored).getValue()));

        byte[] empty = envelope(Any.getDefaultInstance()).toByteArray();
        byte[] emptyJson = OpenZLProtobuf.convert(empty, PROTO, JSON, envelopeType);
        assertEquals(Any.getDefaultInstance(), embedded(
                OpenZLProtobuf.convert(emptyJson, JSON, PROTO, envelopeType)));
    }

    @Test
    void unknownFieldInsideAnyIsRejectedForJsonButPreservedByOpenZL() throws Exception {
        var unknown = payload().setUnknownFields(UnknownFieldSet.newBuilder().addField(99,
                UnknownFieldSet.Field.newBuilder().addVarint(123).build()).build()).build();
        var wire = envelope(pack(unknown.toByteString())).toByteArray();
        assertRejected(wire, "Protobuf field 99 in audit.jsonany.Payload");
        assertOpaqueRoundTrip(wire, "Protobuf field 99 in audit.jsonany.Payload");
    }

    @Test
    void malformedEmbeddedBytesAreRejectedForJsonButPreservedByOpenZL() throws Exception {
        // Field 1 claims a four-byte string but only supplies one byte.
        var wire = envelope(pack(ByteString.copyFrom(new byte[] {0x0a, 4, 'x'}))).toByteArray();
        assertRejected(wire, "Invalid embedded protobuf payload");
        assertOpaqueRoundTrip(wire, "Invalid embedded protobuf payload");
    }

    @Test
    void unknownMapEntryFieldInsideAnyIsRejected() throws Exception {
        var map = payloadType.findFieldByNumber(2);
        var entryType = map.getMessageType();
        var entry = DynamicMessage.newBuilder(entryType)
                .setField(entryType.findFieldByNumber(1), "example")
                .setField(entryType.findFieldByNumber(2), 5)
                .setUnknownFields(UnknownFieldSet.newBuilder().addField(7,
                        UnknownFieldSet.Field.newBuilder().addVarint(99).build()).build()).build();
        var value = payload().addRepeatedField(map, entry).build();
        var wire = envelope(pack(value.toByteString())).toByteArray();
        assertRejected(wire, "Protobuf field 7 in audit.jsonany.Payload.EntriesEntry");
        assertOpaqueRoundTrip(wire, "Protobuf field 7 in audit.jsonany.Payload.EntriesEntry");
    }

    @Test
    void nestedAnyValidationUsesOneDepthLimitAcrossEmbeddedMessages() throws Exception {
        Any content = pack(payload().build().toByteString());
        for (int i = 0; i < 8; i++) {
            content = wrapAny(content);
        }
        byte[] valid = envelope(content).toByteArray();
        assertTrue(OpenZLProtobuf.convert(valid, PROTO, JSON, envelopeType).length > 0);

        for (int i = 0; i < 100; i++) {
            content = wrapAny(content);
        }
        byte[] deep = envelope(content).toByteArray();
        assertRejected(deep, "nesting exceeds the validation limit");
        assertOpaqueRoundTrip(deep, "nesting exceeds the validation limit");
    }

    private static void assertRejected(byte[] wire, String expected) {
        var failure = assertThrows(IllegalArgumentException.class,
                () -> OpenZLProtobuf.convert(wire, PROTO, JSON, envelopeType));
        assertTrue(failure.getMessage().contains(expected), failure::getMessage);

        var direct = ByteBuffer.allocateDirect(wire.length).put(wire).flip();
        failure = assertThrows(IllegalArgumentException.class,
                () -> OpenZLProtobuf.convert(direct, wire.length, PROTO, JSON, envelopeType));
        assertTrue(failure.getMessage().contains(expected), failure::getMessage);

        var output = ByteBuffer.allocateDirect(4096);
        failure = assertThrows(IllegalArgumentException.class,
                () -> OpenZLProtobuf.convertInto(direct, wire.length, PROTO, JSON, output, envelopeType));
        assertTrue(failure.getMessage().contains(expected), failure::getMessage);
        assertEquals(0, direct.position());
        assertEquals(0, output.position());
        assertEquals(output.capacity(), output.limit());
    }

    private static void assertOpaqueRoundTrip(byte[] wire, String expected) throws Exception {
        byte[] frame = OpenZLProtobuf.convertUntrained(wire, PROTO, ZL, envelopeType.getFullName());
        byte[] restored = OpenZLProtobuf.convert(frame, ZL, PROTO, envelopeType);
        assertEquals(embedded(wire), embedded(restored));
        var failure = assertThrows(IllegalArgumentException.class,
                () -> OpenZLProtobuf.convert(frame, ZL, JSON, envelopeType));
        assertTrue(failure.getMessage().contains(expected), failure::getMessage);
    }

    private static Any embedded(byte[] wire) throws Exception {
        var message = DynamicMessage.parseFrom(envelopeType, wire);
        var any = (com.google.protobuf.Message) message.getField(envelopeType.findFieldByNumber(1));
        return Any.parseFrom(any.toByteArray());
    }

    private static DynamicMessage.Builder payload() {
        return DynamicMessage.newBuilder(payloadType)
                .setField(payloadType.findFieldByNumber(1), "known payload");
    }

    private static DynamicMessage envelope(Any any) {
        return DynamicMessage.newBuilder(envelopeType)
                .setField(envelopeType.findFieldByNumber(1), any).build();
    }

    private static Any pack(ByteString value) {
        return Any.newBuilder().setTypeUrl(PAYLOAD_TYPE).setValue(value).build();
    }

    private static Any wrapAny(Any value) {
        return Any.newBuilder().setTypeUrl(ANY_TYPE).setValue(value.toByteString()).build();
    }

    private static FieldDescriptorProto.Builder field(String name, int number, Type type) {
        return FieldDescriptorProto.newBuilder().setName(name).setNumber(number).setType(type)
                .setLabel(Label.LABEL_OPTIONAL);
    }
}
