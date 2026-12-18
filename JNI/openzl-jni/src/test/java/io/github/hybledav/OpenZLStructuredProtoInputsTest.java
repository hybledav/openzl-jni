package io.github.hybledav;

import com.google.protobuf.ByteString;
import java.nio.ByteBuffer;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotSame;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class OpenZLStructuredProtoInputsTest {
    @Test
    void snapshotSizeIncludesAllControlsAndFieldStreams() {
        var inputs = new OpenZLStructuredProtoInputs();
        assertEquals(inputs.snapshot().length, inputs.snapshotSize());
        inputs.writeInt32Field(1, 21, 42);
        inputs.writeStringField(2, 22, "multibyte 🌍");
        inputs.writeBytesField(3, 23, ByteString.copyFrom(new byte[512]));
        inputs.writeStop();
        assertEquals(inputs.snapshot().length, inputs.snapshotSize());
        inputs.reset();
        assertEquals(inputs.snapshot().length, inputs.snapshotSize());
    }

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
    void trimsLargeControlsAndReusesSmallControlsAfterReset() throws ReflectiveOperationException {
        var inputs = new OpenZLStructuredProtoInputs();
        int retentionLimit = 256 * 1024;
        for (int i = 0; i <= retentionLimit / Integer.BYTES; i++) {
            inputs.writeRepeatedMessageHeader(1, 0);
        }
        inputs.writeStop();
        String[] controls = {"fieldIds", "fieldTypes", "fieldLengths"};
        var large = new ByteBuffer[controls.length];
        for (int i = 0; i < controls.length; i++) {
            large[i] = controlBuffer(inputs, controls[i]);
            assertTrue(large[i].capacity() > retentionLimit);
        }

        inputs.reset();
        var small = new ByteBuffer[controls.length];
        for (int i = 0; i < controls.length; i++) {
            small[i] = controlBuffer(inputs, controls[i]);
            assertNotSame(large[i], small[i]);
            assertTrue(small[i].capacity() <= retentionLimit);
        }
        writeNextMessage(inputs);
        var fresh = new OpenZLStructuredProtoInputs();
        writeNextMessage(fresh);
        assertArrayEquals(fresh.snapshot(), inputs.snapshot());

        inputs.reset();
        for (int i = 0; i < controls.length; i++) {
            assertSame(small[i], controlBuffer(inputs, controls[i]));
        }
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

    private static ByteBuffer controlBuffer(OpenZLStructuredProtoInputs inputs, String name)
            throws ReflectiveOperationException {
        var accumulatorField = OpenZLStructuredProtoInputs.class.getDeclaredField(name);
        accumulatorField.setAccessible(true);
        var accumulator = accumulatorField.get(inputs);
        var dataField = accumulator.getClass().getDeclaredField("data");
        dataField.setAccessible(true);
        return (ByteBuffer) dataField.get(accumulator);
    }

    private static void writeNextMessage(OpenZLStructuredProtoInputs inputs) {
        inputs.writeBytesField(2, 22, ByteString.EMPTY);
        inputs.writeStringField(1, 21, "replacement");
        inputs.writeBoolField(3, 23, true);
        inputs.writeStop();
    }
}
