package io.github.hybledav.bench;

import com.google.protobuf.ByteString;
import com.google.protobuf.Descriptors;
import com.google.protobuf.DynamicMessage;
import io.github.hybledav.OpenZLProtobuf;
import io.github.hybledav.OpenZLProtobuf.DirectIntoProfileSnapshot;
import io.github.hybledav.SchemaFixtures;
import io.github.hybledav.TrainOptions;

import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Base64;
import java.util.Locale;

public final class OpenZLTrainedSaoHotPathProfile {

    private OpenZLTrainedSaoHotPathProfile() {}

    public static void main(String[] args) throws Exception {
        String saoPath = System.getProperty("sao.path", "/tmp/sao.raw");
        byte[] sao = Files.readAllBytes(Path.of(saoPath));

        OpenZLProtobuf.registerSchema(SchemaFixtures.descriptorBytes());
        Descriptors.Descriptor descriptor = SchemaFixtures.descriptor();

        byte[][] trainingSamples = buildTrainingSamples(descriptor, sao, 256, 4096);
        byte[] evalProto = buildSample(descriptor, sao, 11_000, 8192);

        TrainOptions opts = new TrainOptions();
        opts.maxTimeSecs = 20;
        opts.threads = 4;
        opts.numSamples = 256;
        opts.paretoFrontier = false;

        long trainStart = System.nanoTime();
        byte[][] trained = OpenZLProtobuf.train(trainingSamples, OpenZLProtobuf.Protocol.PROTO, opts, descriptor);
        long trainNs = System.nanoTime() - trainStart;
        byte[] compressor = trained[0];

        System.out.printf(Locale.ROOT,
                "SAO bytes=%d, train samples=%d x %d B, trained compressors=%d, selected=%d B, train=%.2f ms%n",
                sao.length,
                trainingSamples.length,
                trainingSamples[0].length,
                trained.length,
                compressor.length,
                trainNs / 1_000_000.0);

        int warmup = 2_000;
        int iterations = 20_000;

        ByteBuffer protoInput = ByteBuffer.allocateDirect(evalProto.length);
        protoInput.put(evalProto).flip();
        ByteBuffer zlOutput = ByteBuffer.allocateDirect(evalProto.length * 2);

        for (int i = 0; i < warmup; ++i) {
            encodeOnce(protoInput, evalProto.length, descriptor, compressor, zlOutput);
        }

        DirectIntoProfileSnapshot beforeEncodeCounters = OpenZLProtobuf.directIntoProfile();
        long encodeStart = System.nanoTime();
        int totalEncoded = 0;
        for (int i = 0; i < iterations; ++i) {
            totalEncoded += encodeOnce(protoInput, evalProto.length, descriptor, compressor, zlOutput);
        }
        long encodeNs = System.nanoTime() - encodeStart;
        DirectIntoProfileSnapshot afterEncodeCounters = OpenZLProtobuf.directIntoProfile();

        byte[] zlPayload = new byte[zlOutput.remaining()];
        zlOutput.duplicate().get(zlPayload);
        DynamicMessage expected = DynamicMessage.parseFrom(descriptor, evalProto);
        if (!expected.equals(DynamicMessage.parseFrom(descriptor, OpenZLProtobuf.convert(zlPayload,
                OpenZLProtobuf.Protocol.ZL, OpenZLProtobuf.Protocol.PROTO, compressor, descriptor)))) {
            throw new IllegalStateException("Profiled direct encode did not round-trip the input");
        }

        for (int i = 0; i < warmup; ++i) {
            decodeOnce(zlPayload, descriptor, compressor);
        }

        long decodeStart = System.nanoTime();
        int totalDecoded = 0;
        for (int i = 0; i < iterations; ++i) {
            totalDecoded += decodeOnce(zlPayload, descriptor, compressor);
        }
        long decodeNs = System.nanoTime() - decodeStart;
        reportWall("PROTO->ZL (direct input and output)", encodeNs, iterations, evalProto.length, totalEncoded / iterations);
        System.out.println(formatStageProfile(beforeEncodeCounters, afterEncodeCounters));
        reportWall("ZL->PROTO (array API)", decodeNs, iterations, zlPayload.length, totalDecoded / iterations);
        System.out.println("  native stage timings unavailable for the array decode API; calls sampled=0");
    }

    private static void reportWall(String label, long elapsedNs, int iterations, int avgInBytes, int avgOutBytes) {
        double wallUs = (elapsedNs / 1_000.0) / iterations;
        double kops = (iterations * 1_000_000.0) / elapsedNs;
        System.out.printf(Locale.ROOT, "%n%s%n  wall: %.3f us/op, %.2f Kops/s%n  payload: in=%d B, out=%d B%n",
                label, wallUs, kops, avgInBytes, avgOutBytes);
    }

    static String formatStageProfile(DirectIntoProfileSnapshot before, DirectIntoProfileSnapshot after) {
        if (!before.enabled() || !after.enabled()) {
            return "  native stage timings unavailable (set OPENZL_JNI_DIRECT_INTO_PROFILE=1); calls sampled=0";
        }
        long calls = after.calls() - before.calls();
        long parse = after.parseNanos() - before.parseNanos();
        long serialize = after.serializeNanos() - before.serializeNanos();
        long write = after.writeNanos() - before.writeNanos();
        if (calls < 0 || parse < 0 || serialize < 0 || write < 0) {
            throw new IllegalStateException("Direct-into profile counters moved backwards");
        }
        if (calls == 0) {
            return "  native stage timings unavailable (no direct-output calls sampled); calls sampled=0";
        }
        long staged = parse + serialize + write;
        double parseUs = parse / (double) calls / 1_000.0;
        double serializeUs = serialize / (double) calls / 1_000.0;
        double writeUs = write / (double) calls / 1_000.0;
        double stageTotalUs = staged / (double) calls / 1_000.0;
        return String.format(Locale.ROOT,
                "  native stage avg (us/sampled call): parse=%.3f, serialize=%.3f, write=%.3f, sum=%.3f%n"
                        + "  calls sampled=%d", parseUs, serializeUs, writeUs, stageTotalUs, calls);
    }

    private static int encodeOnce(ByteBuffer input,
                                  int inputLength,
                                  Descriptors.Descriptor descriptor,
                                  byte[] compressor,
                                  ByteBuffer output) {
        input.position(0);
        output.clear();
        int written = OpenZLProtobuf.convertInto(
                input,
                inputLength,
                OpenZLProtobuf.Protocol.PROTO,
                OpenZLProtobuf.Protocol.ZL,
                compressor,
                descriptor,
                output);
        if (written < 0) {
            throw new IllegalStateException("Output buffer too small for encode: " + written);
        }
        return written;
    }

    private static int decodeOnce(byte[] input,
                                  Descriptors.Descriptor descriptor,
                                  byte[] compressor) {
        byte[] decoded = OpenZLProtobuf.convert(
                input,
                OpenZLProtobuf.Protocol.ZL,
                OpenZLProtobuf.Protocol.PROTO,
                compressor,
                descriptor);
        return decoded.length;
    }

    private static byte[][] buildTrainingSamples(Descriptors.Descriptor descriptor,
                                                 byte[] sao,
                                                 int sampleCount,
                                                 int bytesPerSample) {
        byte[][] out = new byte[sampleCount][];
        for (int i = 0; i < sampleCount; ++i) {
            out[i] = buildSample(descriptor, sao, i * 997, bytesPerSample);
        }
        return out;
    }

    private static byte[] buildSample(Descriptors.Descriptor descriptor,
                                      byte[] source,
                                      int offsetSeed,
                                      int chunkBytes) {
        int length = Math.min(chunkBytes, source.length);
        int maxOffset = Math.max(1, source.length - length);
        int offset = Math.floorMod(offsetSeed, maxOffset);
        byte[] chunk = new byte[length];
        System.arraycopy(source, offset, chunk, 0, length);

        Descriptors.FieldDescriptor intField = descriptor.findFieldByName("optional_int32");
        Descriptors.FieldDescriptor stringField = descriptor.findFieldByName("optional_string");
        Descriptors.FieldDescriptor bytesField = descriptor.findFieldByName("optional_bytes");
        Descriptors.FieldDescriptor repIntField = descriptor.findFieldByName("repeated_int32");

        String token = Base64.getEncoder().encodeToString(slice(chunk, 96));

        DynamicMessage.Builder b = DynamicMessage.newBuilder(descriptor);
        b.setField(intField, offsetSeed);
        b.setField(stringField, "sao-" + offsetSeed + "-" + token);
        b.setField(bytesField, ByteString.copyFrom(chunk));
        for (int i = 0; i < 8; ++i) {
            b.addRepeatedField(repIntField, (offsetSeed + i * 31) & 0x7fffffff);
        }
        return b.build().toByteArray();
    }

    private static byte[] slice(byte[] data, int n) {
        int len = Math.min(n, data.length);
        byte[] out = new byte[len];
        System.arraycopy(data, 0, out, 0, len);
        return out;
    }
}
