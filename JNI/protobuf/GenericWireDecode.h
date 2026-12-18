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
#include "ReconstructionBudget.h"
#include "ProtobufLayoutMismatch.h"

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
        return utils::toLE(value);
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

bool openFieldStreams(const std::vector<openzl::Output>& streams, FieldStreams& readers)
{
    if (streams.size() != kNumInputs) return false;
    constexpr std::array<size_t, kNumInputs> widths{4,4,4,4,8,4,8,4,8,1,4,0};
    for (size_t i = 0; i < streams.size(); ++i) {
        const auto& stream = streams[i];
        const auto type = stream.type();
        if (type != openzl::Type::Serial && (type != openzl::Type::Numeric || stream.eltWidth() != widths[i])) {
            return false;
        }
        if (const auto size = stream.contentSize()) {
            readers.readers[i].reset(std::string_view(static_cast<const char*>(stream.ptr()), size));
        }
    }
    return true;
}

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
        FieldStreams readers;
        if (!openFieldStreams(streams, readers)) return false;
        if (!wire::writeMessage(descriptor, readers, 0, output, maxWireBytes)) return false;
        return readers.consumedCanonicalMessage();
    } catch (const UnsupportedWireLayout&) {
        return false;
    } catch (const openzl::Exception&) {
        decoder.reset();
        return false;
    }
}

struct ReadBoundedLegacyField {
    template <InputType Type>
    void operator()(Message& message, const FieldDescriptor* field, FieldStreams& readers,
            ReconstructionBudget& budget)
    {
        using T = typename InputTraits<Type>::type;
        auto& cursor = readers.value(*field, 0);
        auto read = [&]() -> T {
            if constexpr (std::is_same_v<T, std::string>) {
                const auto bytes = readers.readString(cursor, readers.readLength());
                budget.chargeString(bytes.size());
                return std::string(bytes);
            } else if constexpr (std::is_same_v<T, bool>) {
                return wire::readNumber<uint8_t>(readers, cursor) != 0;
            } else {
                return wire::readNumber<T>(readers, cursor);
            }
        };
        const auto* reflection = message.GetReflection();
        if (field->is_repeated()) {
            const auto count = readers.readLength();
            auto repeated = reflection->GetMutableRepeatedFieldRef<T>(&message, field);
            for (uint32_t i = 0; i < count; ++i) repeated.Add(read());
        } else {
            (reflection->*InputTraits<Type>::Set)(&message, field, read());
        }
    }
};

void readBoundedLegacyMessage(Message& message, FieldStreams& readers, ReconstructionBudget& budget,
        int depth = 0)
{
    if (depth > ReconstructionBudget::maxDepth) {
        throw std::length_error("Decoded protobuf exceeds the reconstruction depth limit");
    }
    const auto* descriptor = message.GetDescriptor();
    const auto* reflection = message.GetReflection();
    while (readers.hasFields()) {
        const auto type = readers.readFieldType();
        if (type == kStop) return;
        const auto* field = descriptor->FindFieldByNumber(readers.readFieldId());
        if (field == nullptr || type != static_cast<uint32_t>(field->cpp_type())) {
            throw std::runtime_error("Legacy protobuf field id or type mismatch");
        }
        if (type != FieldDescriptor::CPPTYPE_MESSAGE) {
            call(CPPTypeToInputType[type], ReadBoundedLegacyField{}, message, field, readers, budget);
        } else if (field->is_repeated()) {
            const auto count = readers.readLength();
            readers.expectChildren(count);
            for (uint32_t i = 0; i < count; ++i) {
                readers.expectChild();
                readBoundedLegacyMessage(*reflection->AddMessage(&message, field), readers, budget, depth + 1);
            }
        } else {
            readBoundedLegacyMessage(*reflection->MutableMessage(&message, field), readers, budget, depth + 1);
        }
    }
}

std::string decompressBoundedLegacyProtobuf(std::string_view frame, const Message& prototype,
        size_t maxWireBytes, size_t maxReconstructionBytes)
{
    openzl::DCtx decoder;
    const auto outputs = decoder.decompress(frame);
    FieldStreams readers;
    if (!openFieldStreams(outputs, readers)) throw ProtobufLayoutMismatch("Unexpected output type");

    std::string result;
    const auto* descriptor = prototype.GetDescriptor();
    if (ZL_isLittleEndian() && wire::supportsCanonicalEmission(*descriptor)) {
        auto canonical = readers;
        try {
            if (wire::writeMessage(*descriptor, canonical, 0, result, maxWireBytes)
                    && canonical.consumedCanonicalMessage()) return result;
        } catch (const wire::ProvisionalWireOverflow&) {
            // Reflection can discard superseded values, so enforce its own budget during normalization.
        } catch (const UnsupportedWireLayout&) {
        }
    }
    result.clear();
    ReconstructionBudget budget(maxReconstructionBytes);
    google::protobuf::Arena arena(budget.arenaOptions());
    auto* message = prototype.New(&arena);
    try {
        readBoundedLegacyMessage(*message, readers, budget);
    } catch (const UnsupportedWireLayout&) {
        throw std::runtime_error("Incomplete legacy protobuf field streams");
    }
    wire::checkSerializedSize(message->ByteSizeLong(), maxWireBytes);
    if (!message->SerializeToString(&result)) throw std::runtime_error("Failed to serialize legacy protobuf message");
    return result;
}

} // namespace
} // namespace openzl::protobuf::jni
