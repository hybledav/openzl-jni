// Linux training-failure preload. Build with the same OpenZL headers and ABI as
// JNI, as for NativeExceptionFaults.cpp. Run NativeTrainingFaults.java against
// the matching JNI and protobuf-java JARs with this library in LD_PRELOAD.
#include "tools/training/train.h"

#include <atomic>
#include <stdexcept>

namespace openzl::training {
std::vector<TrainedCandidate> train(const std::vector<MultiInput>&, Compressor&, const TrainParams&)
{
    static std::atomic<int> attempts{0};
    switch (++attempts) {
        case 1:
            throw std::runtime_error("injected automatic training failure");
        case 2:
            return {}; // No candidate produced.
        default: {
            TrainedCandidate candidate;
            candidate.serializedCompressor = "invalid trained graph";
            return {std::move(candidate)}; // Graph publication succeeds, application fails.
        }
    }
}
} // namespace openzl::training
