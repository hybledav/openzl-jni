package io.github.hybledav;

import com.google.protobuf.ByteString;
import com.google.protobuf.CodedOutputStream;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.List;
import java.util.Objects;

/**
 * Reusable field-stream input for the OpenZL Protobuf codec. Control streams preserve protobuf structure while
 * logical value streams are separated by field path rather than protobuf primitive type.
 */
public final class OpenZLStructuredProtoInputs {
    private static final int RETAINED_FIELD_BUFFER_BYTES = 1024 * 1024;
    private static final int MAX_RETAINED_STREAM_BYTES = 256 * 1024;
    private static final int MAX_RETAINED_CONTROL_BYTES = 256 * 1024;
    private static final int SMALL_FIELD_BUFFER_BYTES = 16 * 1024;
    private static final int FNV_OFFSET_BASIS = 0x811c9dc5;
    private static final int FNV_PRIME = 0x01000193;

    /** Returns the path hash for fields in the root message. */
    public static int rootPathHash() {
        return FNV_OFFSET_BASIS;
    }

    /** Extends a message path with the field number of a nested message. */
    public static int extendPathHash(int pathHash, int fieldNumber) {
        for (int shift = 0; shift < Integer.SIZE; shift += Byte.SIZE) {
            pathHash = (pathHash ^ ((fieldNumber >>> shift) & 0xFF)) * FNV_PRIME;
        }
        return pathHash;
    }

    /** Returns the stream tag for a field in the supplied message path. */
    public static int fieldTag(int pathHash, int fieldNumber) {
        int tag = extendPathHash(pathHash, fieldNumber) & Integer.MAX_VALUE;
        return tag == 0 ? 1 : tag;
    }

    private final ByteAccumulator fieldIds = new ByteAccumulator();
    private final ByteAccumulator fieldTypes = new ByteAccumulator();
    private final ByteAccumulator fieldLengths = new ByteAccumulator();
    private FieldStream[] fields = new FieldStream[16];
    private int fieldCount;
    private int cachedFieldCount;

    private FieldStream[] scalarColumns = new FieldStream[0];
    private int scalarColumnCount;

    public OpenZLStructuredProtoInputs reset() {
        fieldIds.resetControl();
        fieldTypes.resetControl();
        fieldLengths.resetControl();
        clearScalarColumns();
        int remaining = RETAINED_FIELD_BUFFER_BYTES;
        for (int i = 0; i < fieldCount; i++) {
            FieldStream stream = fields[i];
            long capacity = stream.capacity();
            if (capacity > remaining || capacity > MAX_RETAINED_STREAM_BYTES || stream.hasUnderusedBuffer()) {
                fields[i] = null;
            } else {
                stream.reset();
                remaining -= capacity;
            }
        }
        if (fieldCount < cachedFieldCount) {
            Arrays.fill(fields, fieldCount, cachedFieldCount, null);
        }
        cachedFieldCount = fieldCount;
        fieldCount = 0;
        return this;
    }

    /** Returns the exact serialized training sample size without allocating the snapshot. */
    public long snapshotSize() {
        long total = (long) Integer.BYTES * 4
                + fieldIds.size()
                + fieldTypes.size()
                + fieldLengths.size();
        for (int i = 0; i < fieldCount; i++) {
            FieldStream field = fields[i];
            total += (long) Integer.BYTES * 4 + field.data.size() + field.lengthsSize();
        }
        return total;
    }

    public byte[] snapshot() {
        ByteBuffer out = ByteBuffer.allocate(Math.toIntExact(snapshotSize())).order(ByteOrder.LITTLE_ENDIAN);
        out.putInt(fieldIds.size());
        out.putInt(fieldTypes.size());
        out.putInt(fieldLengths.size());
        out.putInt(fieldCount);
        fieldIds.copyTo(out);
        fieldTypes.copyTo(out);
        fieldLengths.copyTo(out);
        for (int i = 0; i < fieldCount; i++) {
            FieldStream field = fields[i];
            out.putInt(field.tag);
            out.putInt(field.kind);
            out.putInt(field.data.size());
            out.putInt(field.lengthsSize());
            field.data.copyTo(out);
            if (field.lengths != null) {
                field.lengths.copyTo(out);
            }
        }
        return out.array();
    }

    public void writeInt32Field(int fieldNumber, int fieldTag, int value) {
        writeFieldHeader(fieldNumber, CppType.INT32);
        fieldStream(fieldTag, ValueKind.INT32).data.writeIntLE(value);
    }

    public void writeInt64Field(int fieldNumber, int fieldTag, long value) {
        writeFieldHeader(fieldNumber, CppType.INT64);
        fieldStream(fieldTag, ValueKind.INT64).data.writeLongLE(value);
    }

    public void writeUInt32Field(int fieldNumber, int fieldTag, int value) {
        writeFieldHeader(fieldNumber, CppType.UINT32);
        fieldStream(fieldTag, ValueKind.UINT32).data.writeIntLE(value);
    }

    public void writeUInt64Field(int fieldNumber, int fieldTag, long value) {
        writeFieldHeader(fieldNumber, CppType.UINT64);
        fieldStream(fieldTag, ValueKind.UINT64).data.writeLongLE(value);
    }

    public void writeFloatField(int fieldNumber, int fieldTag, float value) {
        writeFieldHeader(fieldNumber, CppType.FLOAT);
        fieldStream(fieldTag, ValueKind.FLOAT).data.writeFloatLE(value);
    }

    public void writeDoubleField(int fieldNumber, int fieldTag, double value) {
        writeFieldHeader(fieldNumber, CppType.DOUBLE);
        fieldStream(fieldTag, ValueKind.DOUBLE).data.writeDoubleLE(value);
    }

    public void writeBoolField(int fieldNumber, int fieldTag, boolean value) {
        writeFieldHeader(fieldNumber, CppType.BOOL);
        fieldStream(fieldTag, ValueKind.BOOL).data.writeBoolean(value);
    }

    public void writeEnumNumberField(int fieldNumber, int fieldTag, int enumNumber) {
        writeFieldHeader(fieldNumber, CppType.ENUM);
        fieldStream(fieldTag, ValueKind.ENUM).data.writeIntLE(enumNumber);
    }

    public void writeStringField(int fieldNumber, int fieldTag, String value) {
        writeFieldHeader(fieldNumber, CppType.STRING);
        FieldStream stream = fieldStream(fieldTag, ValueKind.STRING);
        byte[] bytes = value.getBytes(StandardCharsets.UTF_8);
        fieldLengths.writeIntLE(bytes.length);
        stream.lengths.writeIntLE(bytes.length);
        stream.data.writeBytes(bytes);
    }

    public void writeBytesField(int fieldNumber, int fieldTag, ByteString value) {
        writeFieldHeader(fieldNumber, CppType.STRING);
        FieldStream stream = fieldStream(fieldTag, ValueKind.STRING);
        fieldLengths.writeIntLE(value.size());
        stream.lengths.writeIntLE(value.size());
        stream.data.writeByteString(value);
    }

    public void writeRepeatedInt32Field(int fieldNumber, int fieldTag, List<Integer> values) {
        writeRepeatedHeader(fieldNumber, CppType.INT32, values.size());
        ByteAccumulator data = fieldStream(fieldTag, ValueKind.INT32).data;
        for (Integer value : values) {
            data.writeIntLE(value);
        }
    }

    public void writeRepeatedInt64Field(int fieldNumber, int fieldTag, List<Long> values) {
        writeRepeatedHeader(fieldNumber, CppType.INT64, values.size());
        ByteAccumulator data = fieldStream(fieldTag, ValueKind.INT64).data;
        for (Long value : values) {
            data.writeLongLE(value);
        }
    }

    public void writeRepeatedUInt32Field(int fieldNumber, int fieldTag, List<Integer> values) {
        writeRepeatedHeader(fieldNumber, CppType.UINT32, values.size());
        ByteAccumulator data = fieldStream(fieldTag, ValueKind.UINT32).data;
        for (Integer value : values) {
            data.writeIntLE(value);
        }
    }

    public void writeRepeatedUInt64Field(int fieldNumber, int fieldTag, List<Long> values) {
        writeRepeatedHeader(fieldNumber, CppType.UINT64, values.size());
        ByteAccumulator data = fieldStream(fieldTag, ValueKind.UINT64).data;
        for (Long value : values) {
            data.writeLongLE(value);
        }
    }

    public void writeRepeatedFloatField(int fieldNumber, int fieldTag, List<Float> values) {
        writeRepeatedHeader(fieldNumber, CppType.FLOAT, values.size());
        ByteAccumulator data = fieldStream(fieldTag, ValueKind.FLOAT).data;
        for (Float value : values) {
            data.writeFloatLE(value);
        }
    }

    public void writeRepeatedDoubleField(int fieldNumber, int fieldTag, List<Double> values) {
        writeRepeatedHeader(fieldNumber, CppType.DOUBLE, values.size());
        ByteAccumulator data = fieldStream(fieldTag, ValueKind.DOUBLE).data;
        for (Double value : values) {
            data.writeDoubleLE(value);
        }
    }

    public void writeRepeatedBoolField(int fieldNumber, int fieldTag, List<Boolean> values) {
        writeRepeatedHeader(fieldNumber, CppType.BOOL, values.size());
        ByteAccumulator data = fieldStream(fieldTag, ValueKind.BOOL).data;
        for (Boolean value : values) {
            data.writeBoolean(value);
        }
    }

    public void writeRepeatedEnumNumbersField(int fieldNumber, int fieldTag, List<Integer> values) {
        writeRepeatedHeader(fieldNumber, CppType.ENUM, values.size());
        ByteAccumulator data = fieldStream(fieldTag, ValueKind.ENUM).data;
        for (Integer value : values) {
            data.writeIntLE(value);
        }
    }

    public void writeRepeatedStringField(int fieldNumber, int fieldTag, List<String> values) {
        writeRepeatedHeader(fieldNumber, CppType.STRING, values.size());
        FieldStream stream = fieldStream(fieldTag, ValueKind.STRING);
        for (String value : values) {
            byte[] bytes = value.getBytes(StandardCharsets.UTF_8);
            fieldLengths.writeIntLE(bytes.length);
            stream.lengths.writeIntLE(bytes.length);
            stream.data.writeBytes(bytes);
        }
    }

    public void writeRepeatedBytesField(int fieldNumber, int fieldTag, List<ByteString> values) {
        writeRepeatedHeader(fieldNumber, CppType.STRING, values.size());
        FieldStream stream = fieldStream(fieldTag, ValueKind.STRING);
        for (ByteString value : values) {
            fieldLengths.writeIntLE(value.size());
            stream.lengths.writeIntLE(value.size());
            stream.data.writeByteString(value);
        }
    }

    public void writeMessageHeader(int fieldNumber) {
        writeFieldHeader(fieldNumber, CppType.MESSAGE);
    }

    public void writeRepeatedMessageHeader(int fieldNumber, int count) {
        writeRepeatedHeader(fieldNumber, CppType.MESSAGE, count);
    }

    /** Starts a repeated message with scalar fields identified by column index. */
    public void beginRepeatedScalarMessage(int fieldNumber, int rows, int columns) {
        if (columns < 0) {
            throw new IllegalArgumentException("Scalar column count must be nonnegative");
        }
        writeRepeatedMessageHeader(fieldNumber, rows);
        clearScalarColumns();
        if (scalarColumns.length < columns) {
            scalarColumns = new FieldStream[columns];
        }
        scalarColumnCount = columns;
    }

    /**
     * Precomputed row headers for up to eight optional doubles and strings, in field-number
     * order. A set bit in {@code doubleFields} identifies a double column. Other columns
     * contain strings. Presence masks use this same field order.
     */
    public static final class ScalarRowLayout {
        private final byte[][] ids;
        private final byte[][] types;
        private final int[] fixedWireSizes;

        public ScalarRowLayout(int[] fieldNumbers, int doubleFields) {
            int fields = fieldNumbers.length;
            if (fields == 0 || fields > 8 || doubleFields < 0 || doubleFields >= (1 << fields)) {
                throw new IllegalArgumentException("Invalid scalar row layout");
            }
            int previous = 0;
            for (int field : fieldNumbers) {
                if (field <= previous || field >= (1 << 29)) {
                    throw new IllegalArgumentException("Expected increasing protobuf field numbers");
                }
                previous = field;
            }
            int masks = 1 << fields;
            ids = new byte[masks][];
            types = new byte[masks][];
            fixedWireSizes = new int[masks];
            for (int mask = 0; mask < masks; mask++) {
                int present = Integer.bitCount(mask);
                ByteBuffer rowIds = ByteBuffer.allocate(Integer.BYTES * present).order(ByteOrder.LITTLE_ENDIAN);
                ByteBuffer rowTypes = ByteBuffer.allocate(Integer.BYTES * (present + 1)).order(ByteOrder.LITTLE_ENDIAN);
                int fixedWireSize = 0;
                for (int column = 0; column < fields; column++) {
                    if ((mask & (1 << column)) == 0) continue;
                    boolean numeric = (doubleFields & (1 << column)) != 0;
                    rowIds.putInt(fieldNumbers[column]);
                    rowTypes.putInt(numeric ? CppType.DOUBLE.code : CppType.STRING.code);
                    fixedWireSize += CodedOutputStream.computeTagSize(fieldNumbers[column])
                            + (numeric ? Double.BYTES : 0);
                }
                rowTypes.putInt(0);
                ids[mask] = rowIds.array();
                types[mask] = rowTypes.array();
                fixedWireSizes[mask] = fixedWireSize;
            }
        }
    }

    /** Writes a row header and returns the wire bytes for its tags and doubles. */
    public int writeScalarControlRow(ScalarRowLayout layout, int present) {
        fieldIds.writeBytes(layout.ids[present]);
        fieldTypes.writeBytes(layout.types[present]);
        return layout.fixedWireSizes[present];
    }

    public void writeScalarCellDouble(int column, int fieldTag, double value) {
        scalarColumn(column, fieldTag, ValueKind.DOUBLE).data.writeDoubleLE(value);
    }

    public int writeScalarCellStringAndGetLength(int column, int fieldTag, String value) {
        FieldStream stream = scalarColumn(column, fieldTag, ValueKind.STRING);
        byte[] bytes = value.getBytes(StandardCharsets.UTF_8);
        fieldLengths.writeIntLE(bytes.length);
        stream.lengths.writeIntLE(bytes.length);
        stream.data.writeBytes(bytes);
        return bytes.length;
    }

    private FieldStream scalarColumn(int column, int fieldTag, ValueKind kind) {
        Objects.checkIndex(column, scalarColumnCount);
        FieldStream stream = scalarColumns[column];
        if (stream == null || stream.tag != fieldTag || stream.kind != kind.code) {
            stream = fieldStream(fieldTag, kind);
            scalarColumns[column] = stream;
        }
        return stream;
    }

    private void clearScalarColumns() {
        if (scalarColumnCount > 0) {
            Arrays.fill(scalarColumns, 0, scalarColumnCount, null);
            scalarColumnCount = 0;
        }
    }

    public void writeStop() {
        fieldTypes.writeIntLE(CppType.STOP.code());
    }

    private void writeFieldHeader(int fieldNumber, CppType cppType) {
        fieldIds.writeIntLE(fieldNumber);
        fieldTypes.writeIntLE(cppType.code());
    }

    private void writeRepeatedHeader(int fieldNumber, CppType cppType, int count) {
        writeFieldHeader(fieldNumber, cppType);
        fieldLengths.writeIntLE(count);
    }

    private FieldStream fieldStream(int fieldTag, ValueKind kind) {
        for (int i = 0; i < fieldCount; i++) {
            FieldStream stream = fields[i];
            if (stream.tag == fieldTag) {
                if (stream.kind != kind.code) {
                    throw new IllegalArgumentException("Structured protobuf field tag " + fieldTag
                            + " has conflicting value types");
                }
                return stream;
            }
        }
        if (fieldCount == fields.length) {
            FieldStream[] grown = new FieldStream[fields.length << 1];
            System.arraycopy(fields, 0, grown, 0, fields.length);
            fields = grown;
        }
        FieldStream stream = fields[fieldCount];
        if (stream == null || stream.kind != kind.code) {
            stream = new FieldStream(fieldTag, kind);
        } else {
            stream.tag = fieldTag;
        }
        fields[fieldCount++] = stream;
        return stream;
    }

    static final class FieldStream {
        int tag;
        final int kind;
        final ByteAccumulator data = new ByteAccumulator();
        final ByteAccumulator lengths;

        FieldStream(int tag, ValueKind kind) {
            this.tag = tag;
            this.kind = kind.code;
            this.lengths = kind == ValueKind.STRING ? new ByteAccumulator() : null;
        }

        int lengthsSize() {
            return lengths == null ? 0 : lengths.size();
        }

        long capacity() {
            return (long) data.capacity() + (lengths == null ? 0 : lengths.capacity());
        }

        boolean hasUnderusedBuffer() {
            return data.isUnderused() || (lengths != null && lengths.isUnderused());
        }

        void reset() {
            data.reset();
            if (lengths != null) {
                lengths.reset();
            }
        }
    }

    enum ValueKind {
        INT32(1),
        INT64(2),
        UINT32(3),
        UINT64(4),
        DOUBLE(5),
        FLOAT(6),
        BOOL(7),
        ENUM(8),
        STRING(9);

        final int code;

        ValueKind(int code) {
            this.code = code;
        }
    }

    enum CppType {
        STOP(0),
        INT32(1),
        INT64(2),
        UINT32(3),
        UINT64(4),
        DOUBLE(5),
        FLOAT(6),
        BOOL(7),
        ENUM(8),
        STRING(9),
        MESSAGE(10);

        private final int code;

        CppType(int code) {
            this.code = code;
        }

        int code() {
            return code;
        }
    }

    private static final class ByteAccumulator {
        private static final int INITIAL_CAPACITY = 256;
        private ByteBuffer data = allocate(INITIAL_CAPACITY);
        private int size;

        int size() {
            return size;
        }

        int capacity() {
            return data.capacity();
        }

        boolean isUnderused() {
            int capacity = data.capacity();
            return capacity > SMALL_FIELD_BUFFER_BYTES && size < capacity / 4;
        }

        void reset() {
            size = 0;
        }

        void resetControl() {
            if (data.capacity() > MAX_RETAINED_CONTROL_BYTES) {
                data = allocate(INITIAL_CAPACITY);
            }
            reset();
        }

        void copyTo(ByteBuffer target) {
            if (size == 0) {
                return;
            }
            ByteBuffer source = data.duplicate();
            source.clear();
            source.limit(size);
            target.put(source);
        }

        void writeBoolean(boolean value) {
            ensure(1);
            data.put(size++, (byte) (value ? 1 : 0));
        }

        void writeIntLE(int value) {
            ensure(4);
            data.putInt(size, value);
            size += 4;
        }

        void writeLongLE(long value) {
            ensure(8);
            data.putLong(size, value);
            size += 8;
        }

        void writeFloatLE(float value) {
            ensure(4);
            data.putFloat(size, value);
            size += 4;
        }

        void writeDoubleLE(double value) {
            ensure(8);
            data.putDouble(size, value);
            size += 8;
        }

        // Relative appends reuse this buffer's position. JNI reads from its base address using size.
        void writeBytes(byte[] value) {
            if (value.length == 0) {
                return;
            }
            ensure(value.length);
            data.position(size);
            data.put(value);
            size += value.length;
        }

        void writeByteString(ByteString value) {
            if (value.isEmpty()) {
                return;
            }
            ensure(value.size());
            data.position(size);
            value.copyTo(data);
            size += value.size();
        }

        private void ensure(int additional) {
            int required = Math.addExact(size, additional);
            if (required <= data.capacity()) {
                return;
            }
            int newCapacity = (int) Math.max(required, Math.min(Integer.MAX_VALUE, 2L * data.capacity()));
            ByteBuffer next = allocate(newCapacity);
            data.position(0).limit(size);
            next.put(data);
            data = next;
        }

        private static ByteBuffer allocate(int capacity) {
            return ByteBuffer.allocateDirect(capacity).order(ByteOrder.LITTLE_ENDIAN);
        }
    }
}
