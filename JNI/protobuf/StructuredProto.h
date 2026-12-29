#pragma once

#include "NativeValidationBatch.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include <google/protobuf/message.h>

#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/Compressor.hpp"
#include "openzl/cpp/Output.hpp"

namespace openzl::protobuf {

// Reject schema-wide tag collisions, recursion and excessive field paths before selecting structured layout.
void validateStructuredProtoSchema(const google::protobuf::Descriptor& descriptor);

struct StructuredProtoBuffer {
    const unsigned char* address = nullptr;
    size_t size = 0;
};

struct StructuredProtoField {
    int tag = 0;
    int kind = 0;
    StructuredProtoBuffer data;
    StructuredProtoBuffer lengths;
};

struct StructuredProtoBuffers {
    StructuredProtoBuffer fieldIds;
    StructuredProtoBuffer fieldTypes;
    StructuredProtoBuffer fieldLengths;
    std::vector<StructuredProtoField> valueStreams;
    std::array<std::vector<uint32_t>, 3> temporaryControls;
};

// Builds OpenZL inputs from borrowed, native-endian field streams. The inputs
// must be consumed while buffers is alive and before the next call on this thread.
std::vector<Input> makeStructuredProtoInputs(StructuredProtoBuffers& buffers);

// Owns the compression context for either a descriptor's default graph or a
// previously serialized graph. Use a separate instance per calling thread.
class StructuredProtoCompressor {
   public:
    explicit StructuredProtoCompressor(const google::protobuf::Descriptor& descriptor);
    explicit StructuredProtoCompressor(const std::string& serializedGraph);
    StructuredProtoCompressor(const StructuredProtoCompressor&) = delete;
    StructuredProtoCompressor& operator=(const StructuredProtoCompressor&) = delete;

    std::string compress(const std::vector<Input>& inputs);
    std::string compressSample(const std::string& sample);

   private:
    void configure();
    Compressor compressor_;
    CCtx cctx_;
};

// Reconstructs and serializes the message described by the supplied prototype.
// Clears its existing fields before restoring the decoded data.
std::string decompressStructuredProto(
        const std::string& compressed,
        google::protobuf::Message& message,
        size_t maxWireBytes = static_cast<size_t>(std::numeric_limits<int>::max()),
        std::optional<size_t> maxReconstructionBytes = std::nullopt);

void decompressStructuredProtoTo(
        const std::string& compressed,
        google::protobuf::Message& message,
        std::string& proto,
        size_t maxWireBytes = static_cast<size_t>(std::numeric_limits<int>::max()),
        std::optional<size_t> maxReconstructionBytes = std::nullopt);

void reconstructStructuredProtoTo(
        const std::vector<openzl::Output>& outputs,
        google::protobuf::Message& message,
        std::string& proto,
        size_t maxWireBytes = static_cast<size_t>(std::numeric_limits<int>::max()),
        std::optional<size_t> maxReconstructionBytes = std::nullopt);

struct StructuredProtoTrainingOptions {
    int maxTimeSecs = 0;
    int threads = 0;
    int numSamples = 0;
    bool pareto = false;
    int maxNumCandidates = 0;
    int formatVersion = 0;
};

// Reads each serialized field-stream sample in order. Returns serialized graphs.
std::vector<std::string> trainStructuredProto(
        const google::protobuf::Descriptor& descriptor,
        size_t sampleCount,
        const std::function<std::string(size_t)>& readSample,
        const StructuredProtoTrainingOptions& options);

// All buffers and graph bytes are native-owned for the duration of the batch.
std::vector<int64_t> evaluateStructuredNativeValidation(
        google::protobuf::Message& prototype,
        std::vector<std::string> snapshots,
        const std::vector<size_t>& wireSizes,
        const std::vector<std::optional<std::string>>& graphs,
        const validation::Plan& plan,
        size_t maxWire,
        size_t maxWorking,
        size_t maxPacked);

} // namespace openzl::protobuf
