#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <google/protobuf/descriptor.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/wire_format_lite.h>

#include "openzl/cpp/DCtx.hpp"
#include "openzl/cpp/Exception.hpp"
#include "openzl/cpp/Output.hpp"
#include "tools/protobuf/Types.h"
#include "tools/protobuf/mem.h"
#include "CanonicalWireWriter.h"

namespace openzl::protobuf::jni {
namespace {

using ProtoDescriptor = google::protobuf::Descriptor;
struct UnsupportedWireLayout {};

class WireReader {
public:
    void reset(std::string_view bytes) { remaining_ = bytes; }
    bool empty() const { return remaining_.empty(); }
    size_t size() const { return remaining_.size(); }

    std::string_view take(size_t size)
    {
        if (size > remaining_.size()) {
            throw UnsupportedWireLayout{};
        }
        if (size == 0) {
            return {};
        }
        auto bytes = remaining_.substr(0, size);
        remaining_.remove_prefix(size);
        return bytes;
    }

    template <typename T>
    T number()
    {
        T value;
        std::memcpy(&value, take(sizeof(T)).data(), sizeof(T));
        return value;
    }

private:
    std::string_view remaining_;
};

struct FieldStreams {
    using Cursor = WireReader;

    std::array<WireReader, kNumInputs> readers;

    WireReader& at(InputType type) { return readers.at(static_cast<size_t>(type)); }
    uint32_t readLength() { return at(InputType::FIELD_LENGTH).number<uint32_t>(); }
    bool hasFields() { return !at(InputType::FIELD_ID).empty(); }
    uint32_t readFieldId() { return at(InputType::FIELD_ID).number<uint32_t>(); }
    uint32_t readFieldType() { return at(InputType::FIELD_TYPE).number<uint32_t>(); }

    uint32_t childPath(uint32_t path, uint32_t) const { return path; }
    void expectChild() const {}
    // Older generic frames can end when the field ID stream is exhausted.
    void finishMessage(bool, bool) const {}

    void expectChildren(uint32_t count)
    {
        if (count > at(InputType::FIELD_TYPE).size() / sizeof(uint32_t)) reject(nullptr);
    }

    WireReader& value(const wire::Field& field, uint32_t) { return at(CPPTypeToInputType[field.cpp_type()]); }

    std::string_view readBytes(WireReader& reader, size_t count) { return reader.take(count); }
    std::string_view readString(WireReader& reader, uint32_t count) { return reader.take(count); }

    [[noreturn]] void reject(const char*) const { throw UnsupportedWireLayout{}; }

    bool consumedCanonicalMessage()
    {
        // The source decoder may stop at the last field ID with closing markers unread.
        auto& types = at(InputType::FIELD_TYPE);
        while (!types.empty()) {
            if (types.number<uint32_t>() != kStop) return false;
        }
        return std::all_of(readers.begin(), readers.end(), [](const auto& reader) { return reader.empty(); });
    }
};

bool tryWriteCanonicalProtobuf(std::string_view frame, const ProtoDescriptor& descriptor, std::string& output,
                               size_t maxWireBytes = wire::kMaxWireBytes)
{
    if (!ZL_isLittleEndian() || !wire::supportsCanonicalEmission(descriptor)) {
        return false;
    }
    thread_local std::optional<openzl::DCtx> decoder;
    try {
        if (!decoder) decoder.emplace();
        auto streams = decoder->decompress(frame);
        if (streams.size() != kNumInputs) return false;
        FieldStreams readers;
        constexpr std::array<size_t, kNumInputs> widths{4,4,4,4,8,4,8,4,8,1,4,0};
        for (size_t i = 0; i < streams.size(); ++i) {
            const auto& stream = streams[i];
            const auto type = stream.type();
            if (type != openzl::Type::Serial
                && (type != openzl::Type::Numeric || stream.eltWidth() != widths[i])) {
                return false;
            }
            const auto size = stream.contentSize();
            if (size != 0) {
                readers.readers[i].reset(std::string_view(static_cast<const char*>(stream.ptr()), size));
            }
        }
        if (!wire::writeMessage(descriptor, readers, 0, output, maxWireBytes)) return false;
        return readers.consumedCanonicalMessage();
    } catch (const UnsupportedWireLayout&) {
        return false;
    } catch (const openzl::Exception&) {
        decoder.reset();
        return false;
    }
}

} // namespace
} // namespace openzl::protobuf::jni
