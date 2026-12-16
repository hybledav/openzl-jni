package io.github.hybledav;

import com.google.protobuf.ByteString;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;

class OpenZLStructuredProtoInputsTest {
    @Test
    void reusedStreamsPreserveOnlyTheCurrentMessageInFirstSeenOrder() {
        var reused = new OpenZLStructuredProtoInputs();
        reused.writeStringField(1, 21, "first");
        reused.writeBytesField(2, 22, ByteString.copyFromUtf8("second"));
        reused.writeStringField(1, 21, "third");
        reused.writeInt32Field(3, 23, 400);
        reused.writeStop();

        var fresh = new OpenZLStructuredProtoInputs();
        writeNextMessage(reused.reset());
        writeNextMessage(fresh);
        byte[] expected = fresh.snapshot();
        assertArrayEquals(expected, reused.snapshot());

        reused.reset().writeStop();
        fresh.reset().writeStop();
        assertArrayEquals(fresh.snapshot(), reused.snapshot());

        writeNextMessage(reused.reset());
        assertArrayEquals(expected, reused.snapshot());
    }

    @Test
    void dropsOversizedAndUnderusedStreamsAfterPacking() throws ReflectiveOperationException {
        var inputs = new OpenZLStructuredProtoInputs();
        inputs.writeBytesField(1, 21, ByteString.copyFrom(new byte[128 * 1024]));
        var retained = fieldsOf(inputs)[0];
        inputs.reset();
        assertSame(retained, fieldsOf(inputs)[0]);

        inputs.writeBytesField(1, 21, ByteString.copyFromUtf8("x"));
        inputs.writeBytesField(2, 22, ByteString.copyFrom(new byte[512 * 1024]));
        assertSame(retained, fieldsOf(inputs)[0]);
        inputs.reset();
        assertNull(fieldsOf(inputs)[0]);
        assertNull(fieldsOf(inputs)[1]);
    }

    @Test
    void discardsCachedTailWhenTheNextMessageHasFewerFields() throws ReflectiveOperationException {
        var inputs = new OpenZLStructuredProtoInputs();
        for (int field = 1; field <= 64; field++) {
            inputs.writeInt32Field(field, field, field);
        }
        var first = fieldsOf(inputs)[0];
        inputs.reset().writeInt32Field(1, 1, 7);
        inputs.reset();
        assertSame(first, fieldsOf(inputs)[0]);
        for (int slot = 1; slot < fieldsOf(inputs).length; slot++) {
            assertNull(fieldsOf(inputs)[slot]);
        }
    }

    @Test
    void rejectsScalarColumnOutsideTheActiveLayoutAfterReuse() {
        var reused = new OpenZLStructuredProtoInputs();
        reused.beginRepeatedScalarMessage(1, 1, 2);
        reused.reset().beginRepeatedScalarMessage(1, 1, 1);
        assertThrows(IndexOutOfBoundsException.class, () -> reused.writeScalarCellDouble(1, 22, 3.25));
        reused.reset().beginRepeatedScalarMessage(1, 1, 2);
        reused.writeScalarCellDouble(1, 22, 5.25);

        var fresh = new OpenZLStructuredProtoInputs();
        fresh.beginRepeatedScalarMessage(1, 1, 2);
        fresh.writeScalarCellDouble(1, 22, 5.25);
        assertArrayEquals(fresh.snapshot(), reused.snapshot());
    }

    @Test
    void rejectsNegativeScalarColumnCountBeforeWritingControlStreams() {
        var inputs = new OpenZLStructuredProtoInputs();
        byte[] empty = inputs.snapshot();
        assertThrows(IllegalArgumentException.class, () -> inputs.beginRepeatedScalarMessage(1, 1, -1));
        assertArrayEquals(empty, inputs.snapshot());
    }

    private static OpenZLStructuredProtoInputs.FieldStream[] fieldsOf(OpenZLStructuredProtoInputs inputs)
            throws ReflectiveOperationException {
        var fields = OpenZLStructuredProtoInputs.class.getDeclaredField("fields");
        fields.setAccessible(true);
        return (OpenZLStructuredProtoInputs.FieldStream[]) fields.get(inputs);
    }

    private static void writeNextMessage(OpenZLStructuredProtoInputs inputs) {
        inputs.writeBytesField(2, 22, ByteString.EMPTY);
        inputs.writeStringField(1, 21, "replacement");
        inputs.writeBoolField(3, 23, true);
        inputs.writeStop();
    }
}
