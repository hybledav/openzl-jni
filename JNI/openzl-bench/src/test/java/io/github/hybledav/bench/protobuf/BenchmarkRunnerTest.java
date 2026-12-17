package io.github.hybledav.bench.protobuf;

import org.junit.jupiter.api.Test;

import java.time.Duration;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.CyclicBarrier;
import java.util.concurrent.atomic.AtomicInteger;

import static java.util.concurrent.TimeUnit.SECONDS;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTimeoutPreemptively;
import static org.junit.jupiter.api.Assertions.assertTrue;

class BenchmarkRunnerTest {
    @Test
    void measuresOnlyRequestedOperationsAndUsesTotalByteRatio() throws Exception {
        byte[] small = {8, 1};
        byte[] large = {8, (byte) 0x80, 1};
        for (int threads : new int[] {1, 8}) {
            var encodes = new AtomicInteger();
            var decodes = new AtomicInteger();
            var copies = new AtomicInteger();
            Codec codec = new PassThroughCodec() {
                @Override
                public Codec copyForThread() {
                    copies.incrementAndGet();
                    return this;
                }

                @Override
                public byte[] encode(byte[] proto) {
                    encodes.incrementAndGet();
                    return proto.length == 2 ? new byte[] {1} : new byte[] {2, 0};
                }

                @Override
                public byte[] decode(byte[] compressed) {
                    decodes.incrementAndGet();
                    return compressed[0] == 1 ? small : large;
                }
            };

            var runner = new BenchmarkRunner(1, 2, threads);
            var result = runner.run(codec, List.of(small, large), BenchSchema.descriptor());

            assertEquals(3, encodes.get());
            assertEquals(3, decodes.get());
            assertEquals(Math.min(threads, 2), runner.workers());
            assertEquals(threads == 1 ? 0 : 2, copies.get());
            assertEquals(2, result.avgInputBytes);
            assertEquals(1, result.avgEncodedBytes);
            assertEquals(5.0 / 3.0, result.ratio);
        }
    }

    @Test
    void workersRunBothPhasesInParallelAndReuseTheirEncodedBatch() throws Exception {
        var encodeBarrier = new CyclicBarrier(2);
        var decodeBarrier = new CyclicBarrier(2);
        var encodes = new AtomicInteger();
        Codec codec = new PassThroughCodec() {
            @Override
            public Codec copyForThread() {
                return new PassThroughCodec() {
                    private Thread worker;

                    @Override
                    public byte[] encode(byte[] proto) throws Exception {
                        worker = Thread.currentThread();
                        encodes.incrementAndGet();
                        encodeBarrier.await(5, SECONDS);
                        return proto;
                    }

                    @Override
                    public byte[] decode(byte[] compressed) throws Exception {
                        assertEquals(2, encodes.get());
                        assertSame(worker, Thread.currentThread());
                        decodeBarrier.await(5, SECONDS);
                        return compressed;
                    }
                };
            }
        };
        new BenchmarkRunner(0, 2, 2).run(codec, List.of(new byte[] {8, 1}), BenchSchema.descriptor());
    }

    @Test
    void verifiesProtobufContentInsteadOfRequiringIdenticalWireOrder() throws Exception {
        var payloads = List.of(new byte[] {8, 3, 16, 9});
        for (int threads : new int[] {1, 2}) {
            var runner = new BenchmarkRunner(0, 2, threads);
            Codec reorder = new PassThroughCodec() {
                @Override
                public byte[] decode(byte[] encoded) {
                    return new byte[] {16, 9, 8, 3};
                }
            };
            runner.run(reorder, payloads, BenchSchema.descriptor());

            Codec corrupt = new PassThroughCodec() {
                @Override
                public byte[] decode(byte[] encoded) {
                    return new byte[] {8, 4, 16, 9};
                }
            };
            assertThrows(IllegalStateException.class, () -> runner.run(corrupt, payloads, BenchSchema.descriptor()));
        }
    }

    @Test
    void aFailedWorkerDoesNotStrandItsPeersAtAStartBarrier() {
        var failure = new IllegalStateException("encode failed");
        Codec codec = new PassThroughCodec() {
            @Override
            public byte[] encode(byte[] proto) {
                if (proto[1] == 1) {
                    throw failure;
                }
                return proto;
            }
        };
        var payloads = List.of(new byte[] {8, 1}, new byte[] {8, 2});
        var runner = new BenchmarkRunner(0, 2, 2);
        assertTimeoutPreemptively(Duration.ofSeconds(5), () ->
                assertSame(failure, assertThrows(IllegalStateException.class,
                        () -> runner.run(codec, payloads, BenchSchema.descriptor()))));
    }

    @Test
    void laterDecodeFailureInterruptsAnEarlierBlockedWorker() {
        var firstWorkerBlocked = new CountDownLatch(1);
        var releaseFirstWorker = new CountDownLatch(1);
        var firstWorkerInterrupted = new CountDownLatch(1);
        var failure = new IllegalStateException("decode failed");
        Codec codec = new PassThroughCodec() {
            @Override
            public byte[] decode(byte[] compressed) throws Exception {
                if (compressed[1] == 2) {
                    assertTrue(firstWorkerBlocked.await(5, SECONDS));
                    throw failure;
                }
                firstWorkerBlocked.countDown();
                try {
                    releaseFirstWorker.await();
                    return compressed;
                } catch (InterruptedException interrupted) {
                    firstWorkerInterrupted.countDown();
                    throw interrupted;
                }
            }
        };
        var payloads = List.of(new byte[] {8, 1}, new byte[] {8, 2});
        var runner = new BenchmarkRunner(0, 2, 2);
        try {
            assertTimeoutPreemptively(Duration.ofSeconds(10), () -> {
                assertSame(failure, assertThrows(IllegalStateException.class,
                        () -> runner.run(codec, payloads, BenchSchema.descriptor())));
                assertTrue(firstWorkerInterrupted.await(5, SECONDS));
            });
        } finally {
            releaseFirstWorker.countDown();
        }
    }

    private static class PassThroughCodec implements Codec {
        @Override
        public String name() {
            return "test";
        }

        @Override
        public byte[] encode(byte[] proto) throws Exception {
            return proto;
        }

        @Override
        public byte[] decode(byte[] encoded) throws Exception {
            return encoded;
        }
    }
}
