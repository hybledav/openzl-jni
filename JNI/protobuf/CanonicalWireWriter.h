#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <google/protobuf/descriptor.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/wire_format_lite.h>

#include "tools/protobuf/Types.h"
#include "tools/protobuf/mem.h"

namespace openzl::protobuf::jni::wire {
namespace {

using Descriptor = google::protobuf::Descriptor;
using Field = google::protobuf::FieldDescriptor;
using Format = google::protobuf::internal::WireFormatLite;

constexpr int kMaxCanonicalDepth = 64;
constexpr size_t kDelimitedPrefix = 5;
constexpr size_t kMaxWireBytes = static_cast<size_t>(std::numeric_limits<int>::max());

class ProvisionalWireOverflow : public std::length_error {
public:
    ProvisionalWireOverflow() : std::length_error("Decoded protobuf exceeds the wire size limit") {}
};

inline void checkSerializedSize(size_t bytes, size_t limit)
{
    if (bytes > limit) {
        throw std::length_error("Decoded protobuf exceeds the wire size limit");
    }
}

inline bool inspectCanonicalEligibility(const Descriptor& descriptor)
{
    constexpr int unsupported = 0;
    // Positive entries hold the maximum message nesting depth of a checked schema.
    std::unordered_map<const Descriptor*, int> eligibility;
    struct Check {
        const Descriptor* descriptor;
        int nextField = 0;
        int depth = 1;
    };
    std::vector<Check> pending{{&descriptor}};
    while (!pending.empty()) {
        auto& current = pending.back();
        const auto* message = current.descriptor;
        if (message->extension_range_count() != 0) {
            eligibility.emplace(message, unsupported);
            pending.pop_back();
            continue;
        }
        if (current.nextField == message->field_count()) {
            eligibility.emplace(message, current.depth);
            pending.pop_back();
            continue;
        }
        const auto* field = message->field(current.nextField);
        if (field->is_required() || field->type() == Field::TYPE_GROUP
            || (field->cpp_type() == Field::CPPTYPE_ENUM && field->legacy_enum_field_treated_as_closed())) {
            eligibility.emplace(message, unsupported);
            pending.pop_back();
            continue;
        }
        if (field->cpp_type() != Field::CPPTYPE_MESSAGE) {
            ++current.nextField;
            continue;
        }

        const auto* child = field->message_type();
        auto checked = eligibility.find(child);
        if (checked == eligibility.end()) {
            if (pending.size() >= kMaxCanonicalDepth) {
                // This root is too deep. Descendants can still be valid as separate roots.
                eligibility.emplace(&descriptor, unsupported);
                return false;
            }
            const auto stillVisiting = std::any_of(pending.begin(), pending.end(), [child](const Check& ancestor) {
                return ancestor.descriptor == child;
            });
            if (stillVisiting) {
                eligibility.emplace(message, unsupported);
                pending.pop_back();
            } else {
                pending.push_back({child});
            }
        } else if (checked->second <= unsupported || checked->second >= kMaxCanonicalDepth) {
            eligibility.emplace(message, unsupported);
            pending.pop_back();
        } else {
            current.depth = std::max(current.depth, checked->second + 1);
            ++current.nextField;
        }
    }
    return eligibility.at(&descriptor) > unsupported;
}

inline bool supportsCanonicalEmission(const Descriptor& descriptor)
{
    struct Decision {
        const Descriptor* descriptor = nullptr;
        bool supported = false;
    };
    // Must stay small per native worker. Registered descriptors live for the process.
    // Include only root decisions here. The inspector memoizes the descendant DAG temporarily.
    constexpr size_t slots = 64;
    thread_local std::array<Decision, slots> eligibility{};
    const auto address = reinterpret_cast<std::uintptr_t>(&descriptor);
    auto& recent = eligibility[((address >> 4) ^ (address >> 12)) & (slots - 1)];
    if (recent.descriptor != &descriptor) {
        recent = { &descriptor, inspectCanonicalEligibility(descriptor) };
    }
    return recent.supported;
}

class WireBuffer {
public:
    WireBuffer(std::string& storage, size_t wireLimit)
            : storage_(storage), size_(storage.size()),
              temporaryLimit_(wireLimit + kDelimitedPrefix * kMaxCanonicalDepth + 16) {}
    ~WireBuffer() { storage_.resize(size_); }

    WireBuffer(const WireBuffer&) = delete;
    WireBuffer& operator=(const WireBuffer&) = delete;

    size_t size() const { return size_; }
    size_t temporaryLimit() const { return temporaryLimit_; }
    char* data() { return storage_.data(); }
    char operator[](size_t index) const { return storage_[index]; }

    void resize(size_t size)
    {
        if (size > storage_.size()) {
            size_t recent = storage_.size();
            size_t growth = std::min(temporaryLimit_, recent + std::max<size_t>(recent / 2, 1024));
            const auto reserved = std::min(temporaryLimit_, storage_.capacity());
            storage_.resize(std::max({size, growth, reserved}));
        }
        size_ = size;
    }

    void append(std::string_view bytes)
    {
        const auto start = size_;
        resize(start + bytes.size());
        std::memcpy(data() + start, bytes.data(), bytes.size());
    }

    void push_back(char byte)
    {
        const auto start = size_;
        resize(start + 1);
        data()[start] = byte;
    }

private:
    std::string& storage_;
    size_t size_;
    const size_t temporaryLimit_;
};

inline void checkWireGrowth(const WireBuffer& output, size_t additionalBytes)
{
    // An in-progress message can temporarily hold one untrimmed prefix per level.
    const size_t limit = output.temporaryLimit();
    if (output.size() > limit || additionalBytes > limit - output.size()) {
        throw ProvisionalWireOverflow();
    }
}

inline void appendWireBytes(WireBuffer& output, std::string_view bytes)
{
    checkWireGrowth(output, bytes.size());
    if (!bytes.empty()) {
        output.append(bytes);
    }
}

inline void appendVarint(WireBuffer& output, uint64_t value)
{
    if (value < 128) {
        checkWireGrowth(output, 1);
        output.push_back(static_cast<char>(value));
        return;
    }
    uint8_t bytes[10];
    auto* end = google::protobuf::io::CodedOutputStream::WriteVarint64ToArray(value, bytes);
    appendWireBytes(output, {reinterpret_cast<const char*>(bytes), static_cast<size_t>(end - bytes)});
}

template <typename Reader, typename Write>
bool appendDelimited(Reader& reader, WireBuffer& output, Write&& payload)
{
    const size_t start = output.size();
    checkWireGrowth(output, kDelimitedPrefix);
    const size_t body = start + kDelimitedPrefix;
    output.resize(body);
    if (!payload()) {
        return false;
    }
    const size_t bytes = output.size() - body;
    if (bytes > kMaxWireBytes) {
        reader.reject("Structured protobuf field exceeds the wire size limit");
    }
    uint8_t prefix[kDelimitedPrefix];
    auto* end = google::protobuf::io::CodedOutputStream::WriteVarint32ToArray(static_cast<uint32_t>(bytes), prefix);
    const auto length = static_cast<size_t>(end - prefix);
    std::memmove(output.data() + start + length, output.data() + body, bytes);
    std::memcpy(output.data() + start, prefix, length);
    output.resize(start + length + bytes);
    return true;
}

inline size_t fixedWidth(Field::Type type)
{
    switch (type) {
        case Field::TYPE_DOUBLE:
        case Field::TYPE_FIXED64:
        case Field::TYPE_SFIXED64:
            return 8;
        case Field::TYPE_FLOAT:
        case Field::TYPE_FIXED32:
        case Field::TYPE_SFIXED32:
            return 4;
        default:
            return 0;
    }
}

template <typename Number, typename Reader, typename Cursor>
Number readNumber(Reader& reader, Cursor& cursor)
{
    Number value;
    std::memcpy(&value, reader.readBytes(cursor, sizeof(value)).data(), sizeof(value));
    return utils::toLE(value);
}

template <typename Reader, typename Cursor>
void appendValue(Reader& reader, const Field& field, Cursor& cursor, WireBuffer& output)
{
    switch (field.type()) {
        case Field::TYPE_INT32:
        case Field::TYPE_ENUM:
            appendVarint(output, static_cast<int64_t>(readNumber<int32_t>(reader, cursor)));
            return;
        case Field::TYPE_INT64:
        case Field::TYPE_UINT64:
            appendVarint(output, readNumber<uint64_t>(reader, cursor));
            return;
        case Field::TYPE_UINT32:
            appendVarint(output, readNumber<uint32_t>(reader, cursor));
            return;
        case Field::TYPE_SINT32:
            appendVarint(output, Format::ZigZagEncode32(readNumber<int32_t>(reader, cursor)));
            return;
        case Field::TYPE_SINT64:
            appendVarint(output, Format::ZigZagEncode64(readNumber<int64_t>(reader, cursor)));
            return;
        case Field::TYPE_BOOL:
            checkWireGrowth(output, 1);
            output.push_back(reader.readBytes(cursor, 1)[0] != 0 ? 1 : 0);
            return;
        case Field::TYPE_BYTES:
        case Field::TYPE_STRING: {
            const auto body = reader.readString(cursor, reader.readLength());
            if (field.type() == Field::TYPE_STRING && field.requires_utf8_validation() && !body.empty()) {
                if (body.size() > kMaxWireBytes) {
                    reader.reject("Structured protobuf string exceeds the wire size limit");
                }
                Format::VerifyUtf8String(body.data(), static_cast<int>(body.size()), Format::SERIALIZE, field.full_name());
            }
            appendVarint(output, body.size());
            appendWireBytes(output, body);
            return;
        }
        default:
            reader.reject("Unsupported structured protobuf scalar field");
    }
}

template <typename Reader>
struct FieldLookup {
    const Field* descriptor = nullptr;
    typename Reader::Cursor* cursor = nullptr;
};

template <typename Reader>
using FieldLookups = std::array<FieldLookup<Reader>, 16>;

template <typename Reader>
bool writeMessage(const Descriptor& descriptor, Reader& reader, uint32_t path, WireBuffer& output,
                  bool root, FieldLookups<Reader>* siblings = nullptr)
{
    uint32_t prior = 0;
    uint64_t oneofs = 0;
    bool terminated = false;
    const bool mapEntry = descriptor.options().map_entry();
    while (reader.hasFields()) {
        const auto cppType = reader.readFieldType();
        if (cppType == kStop) {
            terminated = true;
            break;
        }
        const auto id = reader.readFieldId();
        FieldLookup<Reader> uncached;
        auto& lookup = siblings != nullptr && id > 0 && id <= siblings->size() ? (*siblings)[id - 1] : uncached;
        if (lookup.descriptor == nullptr) {
            lookup.descriptor = descriptor.FindFieldByNumber(static_cast<int>(id));
        }
        const auto* field = lookup.descriptor;
        if (field == nullptr) {
            reader.reject("Unknown field id in structured protobuf payload");
        }
        if (cppType != static_cast<uint32_t>(field->cpp_type())) {
            reader.reject("Structured protobuf field type mismatch");
        }
        if (id <= prior || (mapEntry && id != prior + 1)) {
            return false;
        }
        prior = id;
        if (const auto* oneof = field->real_containing_oneof()) {
            const int index = oneof->index();
            if (index >= 64 || (oneofs & (uint64_t{1} << index)) != 0) {
                return false;
            }
            oneofs |= uint64_t{1} << index;
        }

        if (cppType == Field::CPPTYPE_MESSAGE) {
            const uint32_t count = field->is_repeated() ? reader.readLength() : 1;
            reader.expectChildren(count);
            const auto nestedPath = reader.childPath(path, id);
            const auto tag = (id << 3) | Format::WIRETYPE_LENGTH_DELIMITED;
            std::optional<FieldLookups<Reader>> childLookups;
            if (count > 1) childLookups.emplace();
            for (uint32_t i = 0; i < count; ++i) {
                reader.expectChild();
                appendVarint(output, tag);
                if (!appendDelimited(reader, output, [&] {
                        return writeMessage(*field->message_type(), reader, nestedPath, output, false,
                                            childLookups ? &*childLookups : nullptr);
                    })) {
                    return false;
                }
            }
            continue;
        }

        if (lookup.cursor == nullptr) lookup.cursor = &reader.value(*field, path);
        auto& cursor = *lookup.cursor;
        const uint32_t count = field->is_repeated() ? reader.readLength() : 1;
        const auto width = fixedWidth(field->type());
        if (field->is_packed()) {
            if (count == 0) {
                continue;
            }
            appendVarint(output, (id << 3) | Format::WIRETYPE_LENGTH_DELIMITED);
            if (width != 0) {
                if (count > kMaxWireBytes / width) {
                    reader.reject("Structured protobuf packed field exceeds the wire size limit");
                }
                const auto block = reader.readBytes(cursor, count * width);
                appendVarint(output, block.size());
                appendWireBytes(output, block);
            } else {
                appendDelimited(reader, output, [&] {
                    for (uint32_t i = 0; i < count; ++i) {
                        appendValue(reader, *field, cursor, output);
                    }
                    return true;
                });
            }
            continue;
        }

        const auto tag = (id << 3) | Format::WireTypeForFieldType(static_cast<Format::FieldType>(field->type()));
        for (uint32_t i = 0; i < count; ++i) {
            const auto fieldStart = output.size();
            appendVarint(output, tag);
            const auto valueStart = output.size();
            if (width != 0) {
                const auto bytes = reader.readBytes(cursor, width);
                appendWireBytes(output, bytes);
            } else {
                appendValue(reader, *field, cursor, output);
            }
            if (!mapEntry && !field->is_repeated() && !field->has_presence()) {
                const auto valueSize = output.size() - valueStart;
                constexpr char zero[8] = {};
                if ((valueSize == 1 || width != 0) && std::memcmp(output.data() + valueStart, zero, valueSize) == 0) {
                    output.resize(fieldStart);
                }
            }
        }
    }
    reader.finishMessage(terminated, root);
    return !mapEntry || prior == 2;
}

template <typename Reader>
bool writeMessage(const Descriptor& descriptor, Reader& reader, uint32_t path, std::string& output,
                  size_t maxWireBytes = kMaxWireBytes)
{
    WireBuffer pending(output, maxWireBytes);
    const bool success = writeMessage(descriptor, reader, path, pending, true);
    if (success) checkSerializedSize(pending.size(), maxWireBytes);
    return success;
}

} // namespace
} // namespace openzl::protobuf::jni::wire
