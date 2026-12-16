package io.github.hybledav;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Objects;

/**
 * One typed input stream, including binary string boundaries.
 * The ordinary factories copy the input and preserve any buffer's position and limit.
 * The {@code direct*} factories capture the remaining range of a direct buffer and
 * borrow its bytes during each synchronous {@link OpenZLCompressor#compressInputs} call.
 * Changes made before a call are visible. Keep the underlying memory alive for each
 * call and leave its contents stable until the call returns. Read-only direct buffers
 * are accepted.
 * Buffer positions and limits can change after the range has been captured.
 * Numeric bytes use native byte order.
 */
public final class TypedInput {
    private static final int[] NO_LENGTHS = new int[0];

    final int type;
    final int width;
    final byte[] data;
    final ByteBuffer directData;
    final int[] lengths;

    private TypedInput(OpenZLType type, int width, byte[] data, ByteBuffer directData, int[] lengths) {
        int size = data != null ? data.length : directData.remaining();
        if (width <= 0 || size % width != 0) {
            throw new IllegalArgumentException("Positive element width must divide the byte length");
        }
        this.type = type.ordinal();
        this.width = width;
        this.lengths = type == OpenZLType.STRING ? stringLengths(lengths, size) : NO_LENGTHS;
        this.data = data == null ? null : data.clone();
        this.directData = directData;
    }

    public static TypedInput serial(byte[] data) {
        return new TypedInput(OpenZLType.SERIAL, 1, Objects.requireNonNull(data, "data"), null, NO_LENGTHS);
    }
    public static TypedInput serial(ByteBuffer data) { return serial(copy(data)); }
    public static TypedInput structs(byte[] data, int width) {
        return new TypedInput(OpenZLType.STRUCT, width, Objects.requireNonNull(data, "data"), null, NO_LENGTHS);
    }
    public static TypedInput structs(ByteBuffer data, int width) { return structs(copy(data), width); }
    public static TypedInput numeric(byte[] data, int width) {
        checkNumericWidth(width);
        return new TypedInput(OpenZLType.NUMERIC, width, Objects.requireNonNull(data, "data"), null, NO_LENGTHS);
    }
    public static TypedInput numeric(ByteBuffer data, int width) {
        checkNativeOrder(data);
        return numeric(copy(data), width);
    }
    public static TypedInput strings(byte[] data, int[] lengths) {
        return new TypedInput(OpenZLType.STRING, 1, Objects.requireNonNull(data, "data"), null, lengths);
    }
    public static TypedInput strings(ByteBuffer data, int[] lengths) { return strings(copy(data), lengths); }

    /** Borrows the remaining bytes from a direct buffer as a serial stream. */
    public static TypedInput directSerial(ByteBuffer data) {
        return new TypedInput(OpenZLType.SERIAL, 1, null, directSlice(data), NO_LENGTHS);
    }

    /** Borrows fixed-width elements from a direct buffer. The width must divide the range size. */
    public static TypedInput directStructs(ByteBuffer data, int width) {
        return new TypedInput(OpenZLType.STRUCT, width, null, directSlice(data), NO_LENGTHS);
    }

    /**
     * Borrows numeric elements of width 1, 2, 4, or 8 bytes from a direct buffer in native byte order.
     * The range size must be divisible by the width and a non-empty range must start at an address aligned to the width.
     */
    public static TypedInput directNumeric(ByteBuffer data, int width) {
        checkNumericWidth(width);
        checkNativeOrder(data);
        ByteBuffer range = directSlice(data);
        if (range.hasRemaining() && range.alignmentOffset(0, width) != 0) {
            throw new IllegalArgumentException("Numeric buffer must be aligned to the element width");
        }
        return new TypedInput(OpenZLType.NUMERIC, width, null, range, NO_LENGTHS);
    }

    /** Borrows string payload bytes from a direct buffer and snapshots the string lengths. */
    public static TypedInput directStrings(ByteBuffer data, int[] lengths) {
        return new TypedInput(OpenZLType.STRING, 1, null, directSlice(data), lengths);
    }

    public static TypedInput ints(int[] values) {
        ByteBuffer data = allocate(values.length, Integer.BYTES);
        data.asIntBuffer().put(values);
        return numeric(data.array(), Integer.BYTES);
    }
    public static TypedInput longs(long[] values) {
        ByteBuffer data = allocate(values.length, Long.BYTES);
        data.asLongBuffer().put(values);
        return numeric(data.array(), Long.BYTES);
    }
    public static TypedInput floats(float[] values) {
        ByteBuffer data = allocate(values.length, Float.BYTES);
        data.asFloatBuffer().put(values);
        return numeric(data.array(), Float.BYTES);
    }
    public static TypedInput doubles(double[] values) {
        ByteBuffer data = allocate(values.length, Double.BYTES);
        data.asDoubleBuffer().put(values);
        return numeric(data.array(), Double.BYTES);
    }
    private static ByteBuffer allocate(int count, int width) {
        return ByteBuffer.allocate(Math.multiplyExact(count, width)).order(ByteOrder.nativeOrder());
    }
    private static void checkNumericWidth(int width) {
        if (width != 1 && width != 2 && width != 4 && width != 8) {
            throw new IllegalArgumentException("Numeric width must be 1, 2, 4 or 8");
        }
    }
    private static void checkNativeOrder(ByteBuffer data) {
        if (Objects.requireNonNull(data, "data").order() != ByteOrder.nativeOrder()) {
            throw new IllegalArgumentException("Numeric buffer must use native byte order");
        }
    }
    private static ByteBuffer directSlice(ByteBuffer data) {
        if (!Objects.requireNonNull(data, "data").isDirect()) {
            throw new IllegalArgumentException("Buffer must be direct");
        }
        return data.slice();
    }
    private static int[] stringLengths(int[] lengths, int size) {
        int[] snapshot = Objects.requireNonNull(lengths, "lengths").clone();
        long total = 0;
        for (int length : snapshot) {
            if (length < 0) throw new IllegalArgumentException("Negative string length");
            total += length;
        }
        if (total != size) throw new IllegalArgumentException("String lengths must sum to byte length");
        return snapshot;
    }
    static byte[] copy(ByteBuffer data) {
        ByteBuffer view = Objects.requireNonNull(data, "data").duplicate();
        byte[] bytes = new byte[view.remaining()];
        view.get(bytes);
        return bytes;
    }
}
