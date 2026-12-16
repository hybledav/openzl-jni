package io.github.hybledav;

import java.util.Objects;
import java.util.concurrent.atomic.AtomicBoolean;

/** Scoped access to an OpenZL frame's typed output streams. */
public final class OpenZLDecodedStreams {
    private OpenZLDecodedStreams() {}

    /** Checks the declared storage for all typed outputs before decompression. */
    public static void checkOutputLimit(byte[] compressed, long maxOutputBytes) {
        Objects.requireNonNull(compressed, "compressed");
        if (maxOutputBytes < 0) {
            throw new IllegalArgumentException("maxOutputBytes must be non-negative");
        }
        OpenZLNative.load();
        checkOutputLimitNative(compressed, maxOutputBytes);
    }

    /** Caller-owned storage reused by one visitor at a time. */
    public static final class Workspace {
        private final byte[] bytes;
        private final long[] handle = new long[1];
        private final AtomicBoolean visiting = new AtomicBoolean();

        public Workspace(int capacity) {
            bytes = new byte[capacity];
        }
    }

    @FunctionalInterface
    public interface Visitor<T, E extends Exception> {
        T read(Frame frame) throws E;
    }

    /** Byte views and native state remain valid only on the visitor's thread and within its scope. */
    public static final class Frame {
        private final Workspace workspace;
        private final Thread owner = Thread.currentThread();
        private final int used;
        private long handle;

        private Frame(Workspace workspace, long handle, int used) {
            this.workspace = workspace;
            this.handle = handle;
            this.used = used;
        }

        /**
         * A little-endian stream count, then one entry per stream. Each entry starts with
         * seven little-endian 32-bit words. They contain the type (0 serial, 1 struct,
         * 2 numeric, 3 string), element width, element count, metadata-present flag,
         * metadata value, payload byte length and string-length byte length.
         * The payload and native-order 32-bit string lengths follow the words.
         * The array belongs to the workspace. Its contents can change after the visit.
         */
        public byte[] packedBytes() {
            requireOpen();
            return workspace.bytes;
        }

        /** Returns the valid byte count, or -1 when packed output is unavailable. */
        public int packedSize() {
            requireOpen();
            return used;
        }

        long requireOpen() {
            if (owner != Thread.currentThread() || handle == 0) {
                throw new IllegalStateException("Typed frame is outside its visitor scope");
            }
            return handle;
        }
    }

    /**
     * Inflates a frame once and visits its scoped outputs. A null result without a visitor call
     * means the header declined the workspace before inflate. The packed directory may be
     * unavailable for a scoped frame. An applicable decoder can still consume the native outputs.
     */
    public static <T, E extends Exception> T visit(byte[] compressed, Workspace workspace, int metadataKey,
                                                   Visitor<T, E> visitor) throws E {
        return visit(compressed, Objects.requireNonNull(compressed, "compressed").length,
                workspace, metadataKey, visitor);
    }

    /** Visits an exact frame stored at the start of caller-owned compressed scratch. */
    public static <T, E extends Exception> T visit(byte[] compressed, int length, Workspace workspace, int metadataKey,
                                                  Visitor<T, E> visitor) throws E {
        Objects.requireNonNull(compressed, "compressed");
        Objects.checkFromIndexSize(0, length, compressed.length);
        Objects.requireNonNull(workspace, "workspace");
        Objects.requireNonNull(visitor, "visitor");
        if (compressed == workspace.bytes || !workspace.visiting.compareAndSet(false, true)) {
            throw new IllegalArgumentException("Typed input and active workspace must be independent");
        }
        Frame frame = null;
        try {
            OpenZLNative.load();
            int used = openIntoNative(compressed, length, workspace.bytes, metadataKey, workspace.handle);
            long handle = workspace.handle[0];
            if (handle == 0) return null;
            frame = new Frame(workspace, handle, used);
            return visitor.read(frame);
        } finally {
            if (frame != null) frame.handle = 0;
            long handle = workspace.handle[0];
            workspace.handle[0] = 0;
            try {
                if (handle != 0) closeNative(handle);
            } finally {
                workspace.visiting.set(false);
            }
        }
    }

    private static native int openIntoNative(byte[] compressed, int length, byte[] workspace, int metadataKey, long[] handle);
    private static native void checkOutputLimitNative(byte[] compressed, long maxOutputBytes);
    private static native void closeNative(long handle);
}
