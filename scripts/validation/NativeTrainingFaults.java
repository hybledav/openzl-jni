import com.google.protobuf.BytesValue;
import com.google.protobuf.ByteString;
import io.github.hybledav.OpenZLProtobuf;

import java.util.Arrays;

/** Deterministic automatic training failure and recovery under NativeTrainingFaults.cpp. */
public class NativeTrainingFaults {
    private static void require(boolean condition, String reason) {
        if (!condition) throw new AssertionError(reason);
    }

    public static void main(String[] args) {
        var descriptor = BytesValue.getDescriptor();
        String type = descriptor.getFullName();
        byte[] source = BytesValue.of(ByteString.copyFrom(new byte[4096])).toByteArray();
        OpenZLProtobuf.registerSchema(descriptor);
        OpenZLProtobuf.configureTraining(type, 1);
        var proto = OpenZLProtobuf.Protocol.PROTO;
        var zl = OpenZLProtobuf.Protocol.ZL;
        var expectedFailures = new OpenZLProtobuf.AutomaticTrainingStatus.Failure[] {
                OpenZLProtobuf.AutomaticTrainingStatus.Failure.TRAINING_EXCEPTION,
                OpenZLProtobuf.AutomaticTrainingStatus.Failure.NO_GRAPH,
                OpenZLProtobuf.AutomaticTrainingStatus.Failure.APPLICATION_EXCEPTION
        };
        byte[] untrained = OpenZLProtobuf.convertUntrained(source, proto, zl, type);
        for (int attempt = 1; attempt <= expectedFailures.length; attempt++) {
            byte[] frame = OpenZLProtobuf.convert(source, proto, zl, descriptor);
            require(Arrays.equals(source, OpenZLProtobuf.convert(frame, zl, proto, descriptor)), "Fallback frame corrupt");
            require(Arrays.equals(untrained, frame), "Conversion did not fall back to the default graph");
            var status = OpenZLProtobuf.automaticTrainingStatus(type);
            require(status.trainingAttempts() == attempt, "Missing training attempt");
            require(status.trainingFailures() == Math.min(attempt, 2), "Missing training failure");
            require(status.lastFailure() == expectedFailures[attempt - 1], "Wrong failure category");
            require(status.trainingComplete() == (attempt == 3), "Unexpected publication status");
            require(status.applicationFailures() == (attempt == 3 ? 1 : 0), "Wrong application failure count");
            require(status.queuedBytes() + status.inFlightBytes() == 0, "Raw training corpus was retained");
        }
        OpenZLProtobuf.configureTraining(type, 0);
        byte[] frame = OpenZLProtobuf.convert(source, proto, zl, descriptor);
        require(Arrays.equals(untrained, frame), "Disabled conversion used a failed graph");
        require(OpenZLProtobuf.automaticTrainingStatus(type).trainingAttempts() == 3, "Disabled conversion trained");
        System.out.println("VALIDATION_OK automatic training failure recovery");
    }
}
