package io.github.hybledav;

import org.junit.jupiter.api.Test;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Base64;

import static org.junit.jupiter.api.Assertions.*;

public class TestProtobufSupport {
    private static final String MESSAGE_TYPE = SchemaFixtures.MESSAGE_TYPE;

    static {
        OpenZLProtobuf.registerSchema(SchemaFixtures.descriptorBytes());
    }

    private static String sampleJson(int seed) {
        int base = 10 + seed;
        String repeatedInts = String.format("[%d,%d,%d]", base, base + 1, base + 2);
        String nested = String.format("{\"optional_int32\":%d}", base * 2);
        String repeatedNested = String.format("[%s,{\"optional_int32\":%d}]", nested, base * 3);

        StringBuilder sb = new StringBuilder();
        sb.append('{');
        sb.append("\"optional_int32\":").append(100 + seed).append(',');
        sb.append("\"optional_int64\":\"").append(200L + seed).append("\",");
        sb.append("\"optional_uint32\":").append(300 + seed).append(',');
        sb.append("\"optional_uint64\":\"").append(400L + seed).append("\",");
        sb.append("\"optional_sint32\":").append(-500 - seed).append(',');
        sb.append("\"optional_sint64\":\"").append(-600L - seed).append("\",");
        sb.append("\"optional_fixed32\":").append(700 + seed).append(',');
        sb.append("\"optional_fixed64\":\"").append(800L + seed).append("\",");
        sb.append("\"optional_sfixed32\":").append(-900 - seed).append(',');
        sb.append("\"optional_sfixed64\":\"").append(-1000L - seed).append("\",");
        sb.append("\"optional_float\":").append(1.5f + seed).append(',');
        sb.append("\"optional_double\":").append(2.5 + seed).append(',');
        sb.append("\"optional_bool\":").append(seed % 2 == 0).append(',');
        sb.append("\"optional_string\":\"seed-").append(seed).append("\",");
        sb.append("\"optional_bytes\":\"").append(base64ForSeed(seed)).append("\",");
        sb.append("\"optional_nested\":").append(nested).append(',');
        sb.append("\"optional_enum\":\"").append(seed % 2 == 0 ? "ONE" : "ZERO").append("\",");
        sb.append("\"repeated_int32\":").append(repeatedInts).append(',');
        sb.append("\"repeated_nested\":").append(repeatedNested).append(',');
        sb.append("\"repeated_enum\":[\"ZERO\",\"ONE\"]");
        sb.append('}');
        return sb.toString();
    }

    private static String base64ForSeed(int seed) {
        byte[] data = ("seed-" + seed).getBytes(StandardCharsets.UTF_8);
        return Base64.getEncoder().encodeToString(data);
    }

    private static String canonicalJson(String rawJson) {
        return convertJson(rawJson,
                OpenZLProtobuf.Protocol.JSON,
                OpenZLProtobuf.Protocol.JSON);
    }

    private static byte[] toProtoBytes(String rawJson) {
        String canonical = canonicalJson(rawJson);
        return convert(canonical.getBytes(StandardCharsets.UTF_8),
                OpenZLProtobuf.Protocol.JSON,
                OpenZLProtobuf.Protocol.PROTO);
    }

    private static byte[] randomBytes() {
        return "not-a-valid-proto".getBytes(StandardCharsets.UTF_8);
    }

    private static byte[] convert(byte[] payload,
            OpenZLProtobuf.Protocol input,
            OpenZLProtobuf.Protocol output) {
        return OpenZLProtobuf.convert(payload, input, output, MESSAGE_TYPE);
    }

    private static byte[] convert(byte[] payload,
            OpenZLProtobuf.Protocol input,
            OpenZLProtobuf.Protocol output,
            byte[] compressor) {
        return OpenZLProtobuf.convert(payload, input, output, compressor, MESSAGE_TYPE);
    }

    private static String convertJson(String payload,
            OpenZLProtobuf.Protocol input,
            OpenZLProtobuf.Protocol output) {
        return OpenZLProtobuf.convertJson(payload, input, output, MESSAGE_TYPE);
    }

    private static byte[][] train(byte[][] samples,
            OpenZLProtobuf.Protocol protocol,
            TrainOptions options) {
        return OpenZLProtobuf.train(samples, protocol, options, MESSAGE_TYPE);
    }

    private static ByteBuffer positionedReadOnlyInput(byte[] proto) {
        ByteBuffer input = ByteBuffer.allocateDirect(proto.length + 12);
        input.putInt(0).put(proto);
        int limit = input.position();
        input.put((byte) 8).put((byte) 42); // A valid optional_int32 field after the requested message.
        return input.limit(limit).position(Integer.BYTES).asReadOnlyBuffer();
    }

    @Test
    public void convertRoundTripJsonZlProto() {
        String canonical = canonicalJson(sampleJson(0));
        byte[] zl = convert(canonical.getBytes(StandardCharsets.UTF_8),
                OpenZLProtobuf.Protocol.JSON,
                OpenZLProtobuf.Protocol.ZL);
        String fromZl = new String(convert(zl,
                OpenZLProtobuf.Protocol.ZL,
                OpenZLProtobuf.Protocol.JSON), StandardCharsets.UTF_8);
        assertEquals(canonical, fromZl);

        byte[] proto = convert(zl,
                OpenZLProtobuf.Protocol.ZL,
                OpenZLProtobuf.Protocol.PROTO);
        String fromProto = new String(convert(proto,
                OpenZLProtobuf.Protocol.PROTO,
                OpenZLProtobuf.Protocol.JSON), StandardCharsets.UTF_8);
        assertEquals(canonical, fromProto);
    }

    @Test
    void directConversionsReadFromTheCurrentPositionAndRespectTheLimit() {
        var descriptor = SchemaFixtures.descriptor();
        var protoProtocol = OpenZLProtobuf.Protocol.PROTO;
        byte[] proto = toProtoBytes(sampleJson(0));
        ByteBuffer input = positionedReadOnlyInput(proto);
        int inputPosition = input.position();
        int inputLimit = input.limit();

        assertArrayEquals(proto, OpenZLProtobuf.convert(input, proto.length, protoProtocol,
                protoProtocol, descriptor));
        ByteBuffer longerView = input.duplicate().limit(inputLimit + 2);
        assertArrayEquals(proto, OpenZLProtobuf.convert(longerView, proto.length, protoProtocol,
                protoProtocol, descriptor));
        assertThrows(IllegalArgumentException.class, () -> OpenZLProtobuf.convert(input, proto.length + 2,
                protoProtocol, protoProtocol, descriptor));

        int outputPosition = 3;
        ByteBuffer output = ByteBuffer.allocateDirect(proto.length + 16).position(outputPosition);
        assertEquals(proto.length, OpenZLProtobuf.convertInto(input, proto.length, protoProtocol,
                protoProtocol, output, descriptor));
        assertEquals(outputPosition, output.position());
        assertEquals(outputPosition + proto.length, output.limit());
        byte[] actual = new byte[proto.length];
        output.duplicate().get(actual);
        assertArrayEquals(proto, actual);

        output.limit(outputPosition + 1);
        assertThrows(IllegalArgumentException.class, () -> OpenZLProtobuf.convertInto(input, proto.length + 2,
                protoProtocol, protoProtocol, output, descriptor));
        assertEquals(-proto.length - 1, OpenZLProtobuf.convertInto(input, proto.length, protoProtocol,
                protoProtocol, output, descriptor));
        assertEquals(outputPosition, output.position());
        assertEquals(outputPosition + 1, output.limit());
        assertEquals(inputPosition, input.position());
        assertEquals(inputLimit, input.limit());
    }

    @Test
    public void convertWithTrainedCompressorProducesComparableSize() {
        byte[][] protoSamples = new byte[4][];
        for (int i = 0; i < protoSamples.length; ++i) {
            protoSamples[i] = toProtoBytes(sampleJson(i));
        }

        TrainOptions opts = new TrainOptions();
        opts.maxTimeSecs = 1;
        opts.threads = 1;
        opts.numSamples = 0;
        opts.paretoFrontier = false;

        byte[][] trained = train(protoSamples, OpenZLProtobuf.Protocol.PROTO, opts);
        assertNotNull(trained);
        assertTrue(trained.length > 0, "expected at least one trained compressor");

        byte[] baseline = convert(protoSamples[0],
                OpenZLProtobuf.Protocol.PROTO,
                OpenZLProtobuf.Protocol.ZL);
        byte[] improved = convert(protoSamples[0],
                OpenZLProtobuf.Protocol.PROTO,
                OpenZLProtobuf.Protocol.ZL,
                trained[0]);
        assertNotNull(baseline);
        assertNotNull(improved);
        assertTrue(improved.length <= baseline.length,
                () -> "trained output should not be larger than baseline: "
                        + improved.length + " vs " + baseline.length);

        var descriptor = SchemaFixtures.descriptor();
        var proto = OpenZLProtobuf.Protocol.PROTO;
        var zl = OpenZLProtobuf.Protocol.ZL;
        ByteBuffer input = positionedReadOnlyInput(protoSamples[0]);
        int inputPosition = input.position();
        int inputLimit = input.limit();
        byte[] direct = OpenZLProtobuf.convert(input, input.remaining(), proto, zl, trained[0], descriptor);
        assertArrayEquals(protoSamples[0], convert(direct, zl, proto));

        int outputPosition = 3;
        ByteBuffer output = ByteBuffer.allocateDirect(direct.length + 16).position(outputPosition);
        int written = OpenZLProtobuf.convertInto(input, input.remaining(), proto, zl, trained[0], descriptor, output);
        assertTrue(written > 0);
        assertEquals(outputPosition, output.position());
        assertEquals(outputPosition + written, output.limit());
        byte[] frame = new byte[written];
        output.get(frame);
        assertArrayEquals(protoSamples[0], convert(frame, zl, proto));
        assertEquals(inputPosition, input.position());
        assertEquals(inputLimit, input.limit());
    }

    @Test
    public void trainedFrameIsNoLargerThanBaselineOnItsTrainingSample() {
        String repetitiveJson = "{" +
                "\"optional_string\":\"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\"," +
                "\"optional_int32\":123," +
                "\"optional_bytes\":\"" + base64ForSeed(999) + "\"," +
                "\"repeated_int32\":[1,1,1,1,1]," +
                "\"repeated_enum\":[\"ZERO\",\"ZERO\",\"ZERO\"]" +
                "}";
        byte[] protoMessage = toProtoBytes(repetitiveJson);

        byte[][] trainingSamples = new byte[12][];
        for (int i = 0; i < trainingSamples.length; ++i) {
            trainingSamples[i] = protoMessage;
        }

        TrainOptions opts = new TrainOptions();
        opts.maxTimeSecs = 1;
        opts.threads = 1;
        opts.numSamples = 0;
        opts.paretoFrontier = false;

        byte[][] trained = train(trainingSamples, OpenZLProtobuf.Protocol.PROTO, opts);
        assertNotNull(trained);
        assertTrue(trained.length > 0, "expected trained compressors to be returned");

        byte[] baseline = convert(protoMessage,
                OpenZLProtobuf.Protocol.PROTO,
                OpenZLProtobuf.Protocol.ZL);
        byte[] trainedFrame = convert(protoMessage,
                OpenZLProtobuf.Protocol.PROTO,
                OpenZLProtobuf.Protocol.ZL,
                trained[0]);
        assertTrue(trainedFrame.length <= baseline.length,
                () -> "trained frame should be at least as compact as the baseline for this training sample (trained="
                        + trainedFrame.length + ", baseline=" + baseline.length + ")");
    }

    @Test
    public void convertRejectsInvalidPayload() {
        assertThrows(IllegalArgumentException.class, () -> convert(randomBytes(),
                OpenZLProtobuf.Protocol.PROTO,
                OpenZLProtobuf.Protocol.JSON));
    }

    @Test
    public void convertersHandleEmptyPayload() {
        String emptyJson = "{}";
        byte[] emptyProto = convert(emptyJson.getBytes(StandardCharsets.UTF_8),
                OpenZLProtobuf.Protocol.JSON,
                OpenZLProtobuf.Protocol.PROTO);
        assertNotNull(emptyProto);

        byte[] emptyZl = convert(emptyJson.getBytes(StandardCharsets.UTF_8),
                OpenZLProtobuf.Protocol.JSON,
                OpenZLProtobuf.Protocol.ZL);
        assertNotNull(emptyZl);
    }
}
