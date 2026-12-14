#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <google/protobuf/message.h>

#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/Compressor.hpp"

namespace openzl::protobuf {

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
};

// Builds OpenZL inputs from borrowed, native-endian field streams. Control
// inputs borrow scratch storage valid until the next call on the same thread.
std::vector<Input> makeStructuredProtoInputs(const StructuredProtoBuffers& buffers);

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
    size_t compressInto(poly::span<char> output, const std::vector<Input>& inputs);

   private:
    void configure();
    Compressor compressor_;
    CCtx cctx_;
};

struct StructuredProtoEvaluation {
    int64_t bytes = 0;
    int64_t nanos = 0;
};

std::vector<StructuredProtoEvaluation> evaluateStructuredProto(
        size_t sampleCount,
        const std::function<std::string(size_t)>& readSample,
        size_t compressorCount,
        const std::function<StructuredProtoCompressor&(size_t)>& compressorAt);

// Reconstructs and serializes the message described by the supplied prototype.
// Clears its existing fields before restoring the decoded data.
std::string decompressStructuredProto(
        const std::string& compressed,
        google::protobuf::Message& message);

void decompressStructuredProtoTo(
        const std::string& compressed,
        google::protobuf::Message& message,
        std::string& proto);

struct StructuredProtoTrainingOptions {
    int maxTimeSecs = 0;
    int threads = 0;
    int numSamples = 0;
    bool pareto = false;
};

// Reads each serialized field-stream sample in order. Returns serialized graphs.
std::vector<std::string> trainStructuredProto(
        const google::protobuf::Descriptor& descriptor,
        size_t sampleCount,
        const std::function<std::string(size_t)>& readSample,
        const StructuredProtoTrainingOptions& options);

} // namespace openzl::protobuf
