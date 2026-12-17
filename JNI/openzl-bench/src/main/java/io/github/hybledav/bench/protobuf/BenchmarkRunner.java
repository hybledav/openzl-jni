package io.github.hybledav.bench.protobuf;

import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import com.google.protobuf.InvalidProtocolBufferException;

import java.util.Arrays;
import java.util.List;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorCompletionService;
import java.util.concurrent.Executors;
import java.util.concurrent.Phaser;

final class BenchmarkRunner {
    private final int warmupIterations;
    private final int measureIterations;
    private final int workers;

    BenchmarkRunner(int warmupIterations, int measureIterations, int threads) {
        if (warmupIterations < 0 || measureIterations <= 0) {
            throw new IllegalArgumentException("Benchmark requires nonnegative warmup and positive measurement iterations");
        }
        this.warmupIterations = warmupIterations;
        this.measureIterations = measureIterations;
        this.workers = Math.min(Math.max(1, threads), measureIterations);
    }

    int workers() {
        return workers;
    }

    BenchResult run(Codec codec, List<byte[]> payloads, Descriptors.Descriptor schema) throws Exception {
        if (payloads.isEmpty()) {
            throw new IllegalArgumentException("Benchmark requires at least one payload");
        }
        return new Trial(codec, payloads).run(schema);
    }

    private final class Trial {
        private final Codec codec;
        private final List<byte[]> payloads;
        private final byte[][] encoded = new byte[measureIterations][];
        private final byte[][] decoded = new byte[measureIterations][];
        private long encodeStarted;
        private long decodeStarted;

        private final Phaser phases = new Phaser(workers) {
            @Override
            protected boolean onAdvance(int phase, int registeredParties) {
                if (phase == 0) {
                    encodeStarted = System.nanoTime();
                } else {
                    decodeStarted = System.nanoTime();
                }
                return false;
            }
        };

        private Trial(Codec codec, List<byte[]> payloads) {
            this.codec = codec;
            this.payloads = payloads;
        }

        private BenchResult run(Descriptors.Descriptor schema) throws Exception {
            var timing = new Timings();
            if (workers == 1) {
                timing.include(measureWorker(0));
            } else {
                measureParallel(timing);
            }

            long totalInput = 0;
            long totalEncoded = 0;
            for (int i = 0; i < measureIterations; i++) {
                byte[] original = payload(i);
                verifyDecoded(schema, original, decoded[i], i);
                totalInput += original.length;
                totalEncoded += encoded[i].length;
            }

            return new BenchResult(codec.name(),
                    microsPerOperation(timing.encodeNanos),
                    microsPerOperation(timing.decodeNanos),
                    kiloOpsPerSecond(timing.encodeFinished - encodeStarted),
                    kiloOpsPerSecond(timing.decodeFinished - decodeStarted),
                    (int) (totalInput / measureIterations),
                    (int) (totalEncoded / measureIterations),
                    totalEncoded == 0 ? 0.0 : (double) totalInput / totalEncoded);
        }

        private void measureParallel(Timings timing) throws Exception {
            var pool = Executors.newFixedThreadPool(workers);
            try {
                var completion = new ExecutorCompletionService<Timings>(pool);
                for (int i = 0; i < workers; i++) {
                    int worker = i;
                    completion.submit(() -> measureWorker(worker));
                }
                for (int i = 0; i < workers; i++) {
                    try {
                        Timings result = completion.take().get();
                        // Other workers leave the phase barriers when a worker fails.
                        if (result != null) {
                            timing.include(result);
                        }
                    } catch (ExecutionException ex) {
                        Throwable cause = ex.getCause();
                        if (cause instanceof Exception) {
                            throw (Exception) cause;
                        }
                        throw (Error) cause;
                    }
                }
            } finally {
                phases.forceTermination();
                pool.shutdownNow();
            }
        }

        private Timings measureWorker(int worker) throws Exception {
            try {
                Codec local = workers == 1 ? codec : codec.copyForThread();
                int warmupEnd = boundary(warmupIterations, worker + 1);
                for (int i = boundary(warmupIterations, worker); i < warmupEnd; i++) {
                    if (cancelled()) {
                        return null;
                    }
                    byte[] compressed = local.encode(payload(i));
                    if (cancelled()) {
                        return null;
                    }
                    local.decode(compressed);
                }
                if (phases.arriveAndAwaitAdvance() < 0) {
                    return null;
                }

                int start = boundary(measureIterations, worker);
                int end = boundary(measureIterations, worker + 1);
                var timing = new Timings();
                for (int i = start; i < end; i++) {
                    if (cancelled()) {
                        return null;
                    }
                    byte[] proto = payload(i);
                    long started = System.nanoTime();
                    byte[] compressed = local.encode(proto);
                    timing.encodeNanos += System.nanoTime() - started;
                    if (compressed == null) {
                        throw new IllegalStateException("Codec " + codec.name() + " returned null while encoding payload " + i);
                    }
                    encoded[i] = compressed;
                }
                timing.encodeFinished = System.nanoTime();
                if (phases.arriveAndAwaitAdvance() < 0) {
                    return null;
                }

                for (int i = start; i < end; i++) {
                    if (cancelled()) {
                        return null;
                    }
                    byte[] compressed = encoded[i];
                    long started = System.nanoTime();
                    byte[] plain = local.decode(compressed);
                    timing.decodeNanos += System.nanoTime() - started;
                    decoded[i] = plain;
                }
                timing.decodeFinished = System.nanoTime();
                return timing;
            } catch (Exception | Error failure) {
                phases.forceTermination();
                throw failure;
            }
        }

        private boolean cancelled() throws InterruptedException {
            if (Thread.currentThread().isInterrupted()) {
                throw new InterruptedException("Benchmark worker interrupted");
            }
            return phases.isTerminated();
        }

        private int boundary(int iterations, int worker) {
            return (int) ((long) iterations * worker / workers);
        }

        private byte[] payload(int iteration) {
            return payloads.get(iteration % payloads.size());
        }

        private void verifyDecoded(Descriptors.Descriptor schema, byte[] original, byte[] output, int iteration) {
            if (Arrays.equals(original, output)) {
                return;
            }
            String message = "Decoded payload " + iteration + " differs for codec " + codec.name();
            if (output != null) {
                try {
                    if (DynamicMessage.parseFrom(schema, original).equals(DynamicMessage.parseFrom(schema, output))) {
                        return;
                    }
                } catch (InvalidProtocolBufferException ex) {
                    throw new IllegalStateException(message, ex);
                }
            }
            throw new IllegalStateException(message);
        }
    }

    private double microsPerOperation(long nanos) {
        return nanos / 1_000.0 / measureIterations;
    }

    private double kiloOpsPerSecond(long wallNanos) {
        return measureIterations * 1_000_000.0 / Math.max(1L, wallNanos);
    }

    private static final class Timings {
        long encodeNanos;
        long decodeNanos;
        long encodeFinished = Long.MIN_VALUE;
        long decodeFinished = Long.MIN_VALUE;

        private void include(Timings worker) {
            encodeNanos += worker.encodeNanos;
            decodeNanos += worker.decodeNanos;
            encodeFinished = Math.max(encodeFinished, worker.encodeFinished);
            decodeFinished = Math.max(decodeFinished, worker.decodeFinished);
        }
    }
}
