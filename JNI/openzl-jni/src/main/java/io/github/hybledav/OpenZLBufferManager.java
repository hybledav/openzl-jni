package io.github.hybledav;

import java.lang.ref.WeakReference;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Objects;
import java.util.Set;
import java.util.WeakHashMap;

/**
 * Small helper that hands out reusable direct {@link ByteBuffer}s.
 * <p>
 * Compress/decompress calls are most efficient when users provide direct
 * buffers. This manager keeps a per-thread cache so callers can obtain
 * a buffer of at least the desired capacity without constantly allocating.
 * By default, each thread can cache up to 4 MiB of returned buffer capacity.
 */
public final class OpenZLBufferManager implements AutoCloseable {
    private final ThreadLocal<PoolState> pool;
    private final Set<PoolState> workerPools = Collections.newSetFromMap(new WeakHashMap<>());
    private volatile long generation;

    private OpenZLBufferManager(int minimumCapacity, int alignment, long maxRetainedBytesPerThread) {
        this.pool = ThreadLocal.withInitial(() -> {
            PoolState state = new PoolState(Math.max(1, minimumCapacity), Math.max(1, alignment),
                    maxRetainedBytesPerThread);
            synchronized (workerPools) {
                workerPools.add(state);
            }
            return state;
        });
    }

    public static Builder builder() {
        return new Builder();
    }

    /**
     * Acquire a direct {@link ByteBuffer} with the given minimum capacity.
     * The buffer is cleared before returning.
     */
    public ByteBuffer acquire(int minCapacity) {
        PoolState state = pool.get();
        synchronized (state) {
            state.resetIfStale(generation);
            return state.borrow(minCapacity);
        }
    }

    /**
     * Acquire a buffer large enough for compressing an input of {@code inputSize} bytes.
     */
    public ByteBuffer acquireForCompression(int inputSize) {
        if (inputSize < 0) {
            throw new IllegalArgumentException("inputSize must be non-negative");
        }
        long required = OpenZLCompressor.maxCompressedSize(inputSize);
        return acquire(checkedCapacity(required));
    }

    /**
     * Acquire a buffer large enough to hold a payload with {@code decompressedSize} bytes.
     */
    public ByteBuffer acquireForDecompression(long decompressedSize) {
        if (decompressedSize < 0) {
            throw new IllegalArgumentException("decompressedSize must be non-negative");
        }
        return acquire(checkedCapacity(decompressedSize));
    }

    /**
     * Release the buffer so it can be reused by subsequent {@link #acquire(int)} calls
     * if it fits within the thread's remaining retention budget.
     * Only the exact buffer borrowed on the current thread can be returned.
     * Foreign buffers, views and duplicate releases are ignored without changing their cursors.
     */
    public void release(ByteBuffer buffer) {
        Objects.requireNonNull(buffer, "buffer");
        PoolState state = pool.get();
        synchronized (state) {
            state.resetIfStale(generation);
            state.release(buffer);
        }
    }

    /**
     * Discards cached buffers across all workers. Outstanding buffers remain valid, and
     * returning a pre-close buffer has no effect. Subsequent acquisitions can start a new cache.
     */
    @Override
    public void close() {
        synchronized (workerPools) {
            // Invalidate all old loans at once without blocking new work on every worker.
            long nextGeneration = ++generation;
            for (PoolState state : workerPools) {
                synchronized (state) {
                    state.resetIfStale(nextGeneration);
                }
            }
            pool.remove();
        }
    }

    private static int checkedCapacity(long size) {
        if (size < 0) {
            throw new IllegalArgumentException("Required capacity cannot be negative: " + size);
        }
        if (size > Integer.MAX_VALUE) {
            throw new IllegalArgumentException("Required capacity exceeds ByteBuffer limit: " + size);
        }
        return (int) size;
    }

    private static final class PoolState {
        private final int minimumCapacity;
        private final int alignment;
        private final long maxRetainedBytesPerThread;
        private final List<ArrayDeque<ByteBuffer>> buckets = new ArrayList<>();
        // Identity is essential: ByteBuffer equality/hash codes depend on mutable content.
        // Weak references let abandoned checked-out buffers remain eligible for normal GC.
        private final List<WeakReference<ByteBuffer>> borrowed = new ArrayList<>();
        private long retainedBytes;
        private long generation;

        private PoolState(int minimumCapacity, int alignment, long maxRetainedBytesPerThread) {
            this.minimumCapacity = minimumCapacity;
            this.alignment = alignment;
            this.maxRetainedBytesPerThread = maxRetainedBytesPerThread;
            // Pre-create a few buckets for common sizes. We use powers of two starting from
            // the rounded minimum capacity, capped at 16 buckets (~order of gigabytes).
            int bucketCapacity = roundedCapacity(minimumCapacity);
            for (int i = 0; i < 16 && bucketCapacity > 0; ++i) {
                buckets.add(new ArrayDeque<>());
                if (bucketCapacity >= Integer.MAX_VALUE / 2) {
                    break;
                }
                bucketCapacity = Math.min(Integer.MAX_VALUE, bucketCapacity << 1);
            }
        }

        ByteBuffer borrow(int minCapacity) {
            int required = Math.max(minCapacity, minimumCapacity);
            int capacity = roundedCapacity(required);
            int bucketIndex = bucketIndex(capacity);
            ByteBuffer buffer = pollFromBucket(bucketIndex, capacity);
            if (buffer == null) {
                buffer = ByteBuffer.allocateDirect(capacity);
            } else {
                retainedBytes -= buffer.capacity();
            }
            borrowed.removeIf(reference -> reference.get() == null);
            borrowed.add(new WeakReference<>(buffer));
            buffer.clear();
            return buffer;
        }

        void release(ByteBuffer buffer) {
            if (buffer == null || !buffer.isDirect()) {
                return;
            }
            boolean owned = false;
            for (java.util.Iterator<WeakReference<ByteBuffer>> it = borrowed.iterator(); it.hasNext();) {
                ByteBuffer candidate = it.next().get();
                if (candidate == null || candidate == buffer) {
                    it.remove();
                }
                if (candidate == buffer) {
                    owned = true;
                }
            }
            if (!owned) {
                return;
            }
            buffer.clear();
            int capacity = buffer.capacity();
            if (capacity <= maxRetainedBytesPerThread - retainedBytes) {
                buckets.get(bucketIndex(capacity)).addLast(buffer);
                retainedBytes += capacity;
            }
        }

        void resetIfStale(long currentGeneration) {
            if (generation == currentGeneration) {
                return;
            }
            generation = currentGeneration;
            borrowed.clear();
            retainedBytes = 0;
            for (ArrayDeque<ByteBuffer> bucket : buckets) {
                bucket.clear();
            }
        }

        private int roundedCapacity(int requested) {
            long rounded = ((long) requested + alignment - 1) / alignment * alignment;
            if (rounded > Integer.MAX_VALUE) {
                throw new IllegalArgumentException("Requested capacity too large: " + requested);
            }
            return (int) rounded;
        }

        private ByteBuffer pollFromBucket(int bucketIndex, int capacity) {
            ArrayDeque<ByteBuffer> bucket = buckets.get(bucketIndex);
            for (java.util.Iterator<ByteBuffer> it = bucket.iterator(); it.hasNext();) {
                ByteBuffer candidate = it.next();
                if (candidate.capacity() >= capacity) {
                    it.remove();
                    return candidate;
                }
            }
            for (int i = bucketIndex + 1; i < buckets.size(); ++i) {
                ArrayDeque<ByteBuffer> largerBucket = buckets.get(i);
                if (!largerBucket.isEmpty()) {
                    return largerBucket.pollFirst();
                }
            }
            return null;
        }

        private int bucketIndex(int capacity) {
            int rounded = roundedCapacity(capacity);
            int base = roundedCapacity(minimumCapacity);
            int index = 0;
            while (base < rounded && index + 1 < buckets.size()) {
                base = Math.min(Integer.MAX_VALUE, base << 1);
                index++;
            }
            return index;
        }
    }

    public static final class Builder {
        private int minimumCapacity = 64 * 1024;
        private int alignment = 64;
        private long maxRetainedBytesPerThread = 4L * 1024 * 1024;

        private Builder() {}

        public Builder minimumCapacity(int value) {
            this.minimumCapacity = value;
            return this;
        }

        public Builder alignment(int value) {
            this.alignment = value;
            return this;
        }

        /**
         * Limits the total capacity of returned buffers cached by this manager on each thread.
         * The default is 4 MiB. Zero disables reuse. Calls to {@link OpenZLBufferManager#acquire(int)}
         * can still allocate larger buffers, which are discarded when returned.
         *
         * @throws IllegalArgumentException if the limit is negative
         */
        public Builder maxRetainedBytesPerThread(long bytes) {
            if (bytes < 0) {
                throw new IllegalArgumentException("maxRetainedBytesPerThread must be non-negative");
            }
            this.maxRetainedBytesPerThread = bytes;
            return this;
        }

        public OpenZLBufferManager build() {
            return new OpenZLBufferManager(minimumCapacity, alignment, maxRetainedBytesPerThread);
        }
    }
}
