#pragma once

#include <array>
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "openzl/codecs/zl_clustering.h"
#include "openzl/cpp/Output.hpp"

namespace openzl::protobuf::jni {

// The decoded stream layout does not match the requested protobuf codec.
// This category is distinct from a malformed frame or reconstruction failure.
class ProtobufLayoutMismatch : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

inline constexpr int kStructuredFieldIdTag = -1;
inline constexpr int kStructuredFieldTypeTag = -2;
inline constexpr int kStructuredFieldLengthTag = -3;
inline constexpr uint32_t kStructuredControlMagic = 0x5A4C5053u;
inline constexpr uint32_t kStructuredControlFieldIds = 1u;
inline constexpr uint32_t kStructuredControlFieldTypes = 2u;
inline constexpr uint32_t kStructuredControlFieldLengths = 3u;

// The header is little-endian. Probe it without modifying a value's cursor:
// an arbitrary protobuf value may happen to start with the magic bytes.
inline uint32_t structuredControlKind(std::string_view bytes)
{
    if (bytes.size() < 2 * sizeof(uint32_t) || bytes.size() % sizeof(uint32_t) != 0) return 0;
    auto word = [&](size_t offset) {
        return static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset]))
                | static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset + 1])) << 8
                | static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset + 2])) << 16
                | static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset + 3])) << 24;
    };
    if (word(0) != kStructuredControlMagic) return 0;
    const uint32_t kind = word(sizeof(uint32_t));
    return kind >= kStructuredControlFieldIds && kind <= kStructuredControlFieldLengths ? kind : 0;
}

inline uint32_t structuredControlKind(const openzl::Output& output)
{
    const auto size = output.contentSize();
    if (size == 0) return 0;
    return structuredControlKind(std::string_view(static_cast<const char*>(output.ptr()), size));
}

inline uint32_t expectedStructuredControlKind(int tag)
{
    switch (tag) {
        case kStructuredFieldIdTag: return kStructuredControlFieldIds;
        case kStructuredFieldTypeTag: return kStructuredControlFieldTypes;
        case kStructuredFieldLengthTag: return kStructuredControlFieldLengths;
        default: return 0;
    }
}

inline bool hasTaggedStructuredControls(const std::vector<openzl::Output>& outputs)
{
    std::array<bool, 3> seen{};
    bool tagged = false;
    for (const auto& output : outputs) {
        const auto metadata = output.getIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID);
        const auto kind = metadata ? expectedStructuredControlKind(*metadata) : 0;
        if (kind == 0) continue;
        if (structuredControlKind(output) != kind || seen[kind - 1]) {
            throw std::runtime_error("Structured protobuf frame contains an invalid or duplicate tagged control stream");
        }
        seen[kind - 1] = true;
        tagged = true;
    }
    return tagged;
}

// OpenZL restores inputs in their original order. Structured encoders always
// emit the three controls first, even when a graph discards their metadata.
inline bool hasOrderedStructuredControlHeaders(const std::vector<openzl::Output>& outputs)
{
    return outputs.size() >= 3
            && structuredControlKind(outputs[0]) == kStructuredControlFieldIds
            && structuredControlKind(outputs[1]) == kStructuredControlFieldTypes
            && structuredControlKind(outputs[2]) == kStructuredControlFieldLengths;
}

inline constexpr std::array<size_t, 12> kLegacyStreamWidths{4, 4, 4, 4, 8, 4, 8, 4, 8, 1, 4, 0};

inline bool hasLegacyStreamLayout(const std::vector<openzl::Output>& outputs)
{
    if (outputs.size() != kLegacyStreamWidths.size()) return false;
    for (size_t i = 0; i < outputs.size(); ++i) {
        const auto& output = outputs[i];
        const auto type = output.type();
        if (type != openzl::Type::Serial && (type != openzl::Type::Numeric || output.eltWidth() != kLegacyStreamWidths[i])) {
            return false;
        }
    }
    return true;
}

} // namespace openzl::protobuf::jni
