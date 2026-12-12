#include "StructuredProto.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include "google/protobuf/io/coded_stream.h"
#include "google/protobuf/wire_format_lite.h"
#include "openzl/codecs/zl_ace.h"
#include "openzl/codecs/zl_clustering.h"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/zl_version.h"
#include "tools/protobuf/StringReader.h"
#include "tools/protobuf/Types.h"
#include "tools/training/train.h"
#include "tools/training/train_params.h"
#include "tools/training/utils/utils.h"

namespace openzl::protobuf {
namespace {

constexpr int kStructuredFieldIdTag = -1;
constexpr int kStructuredFieldTypeTag = -2;
constexpr int kStructuredFieldLengthTag = -3;
constexpr uint32_t kStructuredControlMagic = 0x5A4C5053u;
constexpr uint32_t kStructuredControlFieldIds = 1u;
constexpr uint32_t kStructuredControlFieldTypes = 2u;
constexpr uint32_t kStructuredControlFieldLengths = 3u;
constexpr uint32_t kStructuredRootPathHash = 0x811c9dc5u;
constexpr uint32_t kStructuredFnvPrime = 0x01000193u;

uint32_t structuredFNV(uint32_t hash, uint32_t value)
{
    return (hash ^ value) * kStructuredFnvPrime;
}

uint32_t structuredExtendPathHash(uint32_t pathHash, uint32_t fieldNumber)
{
    uint32_t hash = pathHash;
    hash = structuredFNV(hash, fieldNumber & 0xFFu);
    hash = structuredFNV(hash, (fieldNumber >> 8) & 0xFFu);
    hash = structuredFNV(hash, (fieldNumber >> 16) & 0xFFu);
    hash = structuredFNV(hash, (fieldNumber >> 24) & 0xFFu);
    return hash;
}

int structuredFieldTag(uint32_t pathHash, uint32_t fieldNumber)
{
    uint32_t tag = structuredExtendPathHash(pathHash, fieldNumber) & 0x7fffffffu;
    return tag == 0 ? 1 : static_cast<int>(tag);
}

constexpr size_t kStructuredSerialCodecIdx = 0;
constexpr size_t kStructuredStructCodecIdx = 1;
constexpr size_t kStructuredNumericCodecIdx = 2;
constexpr size_t kStructuredStringCodecIdx = 3;

ZL_ClusteringConfig_TypeSuccessor makeStructuredTypeSuccessor(ZL_Type type, size_t eltWidth, size_t codecIdx)
{
    ZL_ClusteringConfig_TypeSuccessor successor{};
    successor.type = type;
    successor.eltWidth = eltWidth;
    successor.successorIdx = 0;
    successor.clusteringCodecIdx = codecIdx;
    return successor;
}

ZL_ClusteringConfig_TypeSuccessor makeStructuredFieldSuccessor(const google::protobuf::FieldDescriptor* field)
{
    switch (field->cpp_type()) {
        case google::protobuf::FieldDescriptor::CPPTYPE_INT32:
        case google::protobuf::FieldDescriptor::CPPTYPE_UINT32:
        case google::protobuf::FieldDescriptor::CPPTYPE_FLOAT:
        case google::protobuf::FieldDescriptor::CPPTYPE_ENUM:
            return makeStructuredTypeSuccessor(ZL_Type_numeric, 4, kStructuredNumericCodecIdx);
        case google::protobuf::FieldDescriptor::CPPTYPE_INT64:
        case google::protobuf::FieldDescriptor::CPPTYPE_UINT64:
        case google::protobuf::FieldDescriptor::CPPTYPE_DOUBLE:
            return makeStructuredTypeSuccessor(ZL_Type_numeric, 8, kStructuredNumericCodecIdx);
        case google::protobuf::FieldDescriptor::CPPTYPE_BOOL:
            return makeStructuredTypeSuccessor(ZL_Type_numeric, 1, kStructuredNumericCodecIdx);
        case google::protobuf::FieldDescriptor::CPPTYPE_STRING:
            return makeStructuredTypeSuccessor(ZL_Type_string, 0, kStructuredStringCodecIdx);
        case google::protobuf::FieldDescriptor::CPPTYPE_MESSAGE:
            break;
    }
    throw std::runtime_error("Unsupported structured protobuf field type for clustering");
}

void collectStructuredFieldClusters(
        const google::protobuf::Descriptor* descriptor,
        uint32_t pathHash,
        std::vector<std::pair<int, ZL_ClusteringConfig_TypeSuccessor>>& taggedClusters)
{
    for (int i = 0; i < descriptor->field_count(); ++i) {
        const auto* field = descriptor->field(i);
        if (field->cpp_type() == google::protobuf::FieldDescriptor::CPPTYPE_MESSAGE) {
            collectStructuredFieldClusters(
                    field->message_type(),
                    structuredExtendPathHash(pathHash, static_cast<uint32_t>(field->number())),
                    taggedClusters);
            continue;
        }
        taggedClusters.emplace_back(
                structuredFieldTag(pathHash, static_cast<uint32_t>(field->number())),
                makeStructuredFieldSuccessor(field));
    }
}

openzl::Compressor createStructuredCompressor(
        const google::protobuf::Descriptor* descriptor)
{
    openzl::Compressor compressor;
    auto ace = ZL_Compressor_buildACEGraph(compressor.get());
    const ZL_GraphID successors[1] = { ace };

    std::vector<std::pair<int, ZL_ClusteringConfig_TypeSuccessor>> taggedClusters;
    taggedClusters.reserve(static_cast<size_t>(descriptor->field_count()) + 3u);

    auto controlSuccessor = makeStructuredTypeSuccessor(ZL_Type_numeric, 4, kStructuredNumericCodecIdx);
    taggedClusters.emplace_back(kStructuredFieldIdTag, controlSuccessor);
    taggedClusters.emplace_back(kStructuredFieldTypeTag, controlSuccessor);
    taggedClusters.emplace_back(kStructuredFieldLengthTag, controlSuccessor);
    collectStructuredFieldClusters(descriptor, kStructuredRootPathHash, taggedClusters);

    std::vector<int> memberTags(taggedClusters.size());
    std::vector<ZL_ClusteringConfig_Cluster> clusters(taggedClusters.size());
    for (size_t i = 0; i < taggedClusters.size(); ++i) {
        memberTags[i] = taggedClusters[i].first;
        clusters[i].typeSuccessor = taggedClusters[i].second;
        clusters[i].memberTags = &memberTags[i];
        clusters[i].nbMemberTags = 1;
    }

    ZL_ClusteringConfig config{};
    config.clusters = clusters.data();
    config.nbClusters = clusters.size();
    config.typeDefaults = nullptr;
    config.nbTypeDefaults = 0;

    auto graphId = ZL_Clustering_registerGraph(compressor.get(), &config, successors, 1);
    compressor.selectStartingGraph(graphId);
    compressor.setParameter(openzl::CParam::CompressionLevel, 1);
    compressor.setParameter(openzl::CParam::MinStreamSize, 0);
    return compressor;
}

struct StructuredSampleFieldStorage {
    int tag = 0;
    int kind = 0;
    std::vector<uint32_t> values32;
    std::vector<uint64_t> values64;
    std::string bytes;
    std::vector<uint32_t> lengths;
};

struct StructuredSampleStorage {
    std::vector<uint32_t> fieldIds{kStructuredControlMagic, kStructuredControlFieldIds};
    std::vector<uint32_t> fieldTypes{kStructuredControlMagic, kStructuredControlFieldTypes};
    std::vector<uint32_t> fieldLengths{kStructuredControlMagic, kStructuredControlFieldLengths};
    std::vector<StructuredSampleFieldStorage> valueStreams;
};

uint32_t readStructuredSampleUInt32(const unsigned char*& cursor, const unsigned char* end)
{
    if (static_cast<size_t>(end - cursor) < sizeof(uint32_t)) {
        throw std::runtime_error("Structured protobuf sample is truncated");
    }
    uint32_t value = static_cast<uint32_t>(cursor[0])
            | (static_cast<uint32_t>(cursor[1]) << 8)
            | (static_cast<uint32_t>(cursor[2]) << 16)
            | (static_cast<uint32_t>(cursor[3]) << 24);
    cursor += sizeof(uint32_t);
    return value;
}

uint64_t readStructuredSampleUInt64(const unsigned char*& cursor, const unsigned char* end)
{
    uint64_t lo = readStructuredSampleUInt32(cursor, end);
    uint64_t hi = readStructuredSampleUInt32(cursor, end);
    return lo | (hi << 32);
}

void requireStructuredSampleBytes(const unsigned char*& cursor, const unsigned char* end, size_t size)
{
    if (size > static_cast<size_t>(end - cursor)) {
        throw std::runtime_error("Structured protobuf sample is truncated");
    }
}

void appendStructuredSampleUInt32Vector(
        const unsigned char*& cursor,
        const unsigned char* end,
        size_t byteSize,
        std::vector<uint32_t>& out)
{
    if (byteSize % sizeof(uint32_t) != 0) {
        throw std::runtime_error("Structured protobuf control stream is misaligned");
    }
    requireStructuredSampleBytes(cursor, end, byteSize);
    out.reserve(out.size() + byteSize / sizeof(uint32_t));
    for (size_t i = 0; i < byteSize; i += sizeof(uint32_t)) {
        out.push_back(readStructuredSampleUInt32(cursor, end));
    }
}

StructuredSampleStorage parseStructuredSample(const std::string& sample)
{
    const auto* cursor = reinterpret_cast<const unsigned char*>(sample.data());
    const auto* end = cursor + sample.size();
    StructuredSampleStorage storage;

    uint32_t fieldIdsSize = readStructuredSampleUInt32(cursor, end);
    uint32_t fieldTypesSize = readStructuredSampleUInt32(cursor, end);
    uint32_t fieldLengthsSize = readStructuredSampleUInt32(cursor, end);
    uint32_t fieldCount = readStructuredSampleUInt32(cursor, end);

    appendStructuredSampleUInt32Vector(cursor, end, fieldIdsSize, storage.fieldIds);
    appendStructuredSampleUInt32Vector(cursor, end, fieldTypesSize, storage.fieldTypes);
    appendStructuredSampleUInt32Vector(cursor, end, fieldLengthsSize, storage.fieldLengths);
    storage.valueStreams.reserve(fieldCount);

    for (uint32_t i = 0; i < fieldCount; ++i) {
        StructuredSampleFieldStorage field;
        field.tag = static_cast<int>(readStructuredSampleUInt32(cursor, end));
        field.kind = static_cast<int>(readStructuredSampleUInt32(cursor, end));
        uint32_t dataSize = readStructuredSampleUInt32(cursor, end);
        uint32_t lengthsSize = readStructuredSampleUInt32(cursor, end);
        requireStructuredSampleBytes(cursor, end, dataSize + lengthsSize);

        switch (field.kind) {
            case 1:
            case 3:
            case 6:
            case 8:
                appendStructuredSampleUInt32Vector(cursor, end, dataSize, field.values32);
                break;
            case 2:
            case 4:
            case 5: {
                if (dataSize % sizeof(uint64_t) != 0) {
                    throw std::runtime_error("Structured protobuf 64-bit stream is misaligned");
                }
                field.values64.reserve(dataSize / sizeof(uint64_t));
                for (size_t consumed = 0; consumed < dataSize; consumed += sizeof(uint64_t)) {
                    field.values64.push_back(readStructuredSampleUInt64(cursor, end));
                }
                break;
            }
            case 7:
                field.bytes.assign(reinterpret_cast<const char*>(cursor), dataSize);
                cursor += dataSize;
                break;
            case 9:
                field.bytes.assign(reinterpret_cast<const char*>(cursor), dataSize);
                cursor += dataSize;
                appendStructuredSampleUInt32Vector(cursor, end, lengthsSize, field.lengths);
                break;
            default:
                throw std::runtime_error("Unsupported structured protobuf logical field kind");
        }
        if (field.kind != 9 && lengthsSize != 0) {
            throw std::runtime_error("Structured protobuf non-string field has lengths payload");
        }
        storage.valueStreams.emplace_back(std::move(field));
    }

    if (cursor != end) {
        throw std::runtime_error("Structured protobuf sample contains trailing bytes");
    }
    return storage;
}

std::vector<openzl::Input> buildStructuredInputs(const StructuredSampleStorage& storage)
{
    std::vector<openzl::Input> inputs;
    inputs.reserve(3 + storage.valueStreams.size());

    // A prepared training sample borrows its control streams from its own storage.
    auto addControl = [&inputs](const std::vector<uint32_t>& values, int tag) {
        auto input = openzl::Input::refNumeric(values.data(), sizeof(uint32_t), values.size());
        input.setIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID, tag);
        inputs.emplace_back(std::move(input));
    };
    addControl(storage.fieldIds, kStructuredFieldIdTag);
    addControl(storage.fieldTypes, kStructuredFieldTypeTag);
    addControl(storage.fieldLengths, kStructuredFieldLengthTag);

    for (const auto& field : storage.valueStreams) {
        openzl::Input input = [&field]() {
            switch (field.kind) {
                case 1:
                case 3:
                case 6:
                case 8:
                    return openzl::Input::refNumeric(field.values32.data(), 4, field.values32.size());
                case 2:
                case 4:
                case 5:
                    return openzl::Input::refNumeric(field.values64.data(), 8, field.values64.size());
                case 7:
                    return openzl::Input::refNumeric(field.bytes.data(), 1, field.bytes.size());
                case 9:
                    return openzl::Input::refString(field.bytes.data(), field.bytes.size(), field.lengths.data(), field.lengths.size());
                default:
                    throw std::runtime_error("Unsupported structured protobuf logical field kind");
            }
        }();
        input.setIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID, field.tag);
        inputs.emplace_back(std::move(input));
    }
    return inputs;
}

struct StructuredValueCursor {
    std::string_view bytes;
    openzl::protobuf::StringReader data;
    const uint32_t* stringLengths = nullptr;
    size_t numStrings = 0;
    size_t stringIndex = 0;
    size_t stringOffset = 0;
    bool isString = false;

    StructuredValueCursor(const openzl::Output& output, size_t size)
            : bytes(size == 0 ? "" : static_cast<const char*>(output.ptr()), size)
            , data(bytes)
    {
        isString = output.type() == openzl::Type::String;
        if (isString) {
            numStrings = output.numElts();
            if (numStrings != 0) {
                stringLengths = output.stringLens();
            }
        }
    }
};

struct StructuredDecodedFrame {
    std::unique_ptr<StructuredValueCursor> fieldIds;
    std::unique_ptr<StructuredValueCursor> fieldTypes;
    std::unique_ptr<StructuredValueCursor> fieldLengths;
    std::unordered_map<int, std::unique_ptr<StructuredValueCursor>> values;
    std::deque<std::unique_ptr<StructuredValueCursor>> orderedValues;
    size_t remainingTypeWords = 0;
};

uint32_t stripStructuredControlHeader(StructuredValueCursor& cursor)
{
    uint32_t magic = 0;
    uint32_t kind = 0;
    cursor.data.readLE(magic);
    cursor.data.readLE(kind);
    if (magic != kStructuredControlMagic) {
        throw std::runtime_error("Structured control stream missing magic header");
    }
    return kind;
}

bool tryAssignStructuredControl(StructuredDecodedFrame& frame, std::unique_ptr<StructuredValueCursor>& cursor)
{
    if (cursor->bytes.size() < 2 * sizeof(uint32_t)) {
        return false;
    }
    uint32_t magic = 0;
    openzl::protobuf::StringReader(cursor->bytes).readLE(magic);
    if (magic != kStructuredControlMagic) {
        return false;
    }
    switch (stripStructuredControlHeader(*cursor)) {
        case kStructuredControlFieldIds:
            frame.fieldIds = std::move(cursor);
            return true;
        case kStructuredControlFieldTypes:
            frame.fieldTypes = std::move(cursor);
            return true;
        case kStructuredControlFieldLengths:
            frame.fieldLengths = std::move(cursor);
            return true;
        default:
            throw std::runtime_error("Unknown structured control stream kind");
    }
}

template <typename T>
void readLE(openzl::protobuf::StringReader& reader, T& value)
{
    reader.readLE(value);
}

uint32_t readLengthControl(StructuredDecodedFrame& frame)
{
    uint32_t value = 0;
    readLE(frame.fieldLengths->data, value);
    return value;
}

uint32_t readStructuredFieldType(StructuredDecodedFrame& frame)
{
    if (frame.remainingTypeWords == 0) {
        throw std::runtime_error("Structured protobuf message missing STOP");
    }
    uint32_t type = 0;
    readLE(frame.fieldTypes->data, type);
    --frame.remainingTypeWords;
    return type;
}

uint32_t readRepeatedMessageCount(StructuredDecodedFrame& frame)
{
    const auto count = readLengthControl(frame);
    // Each child needs a STOP and the parent still needs its own STOP.
    if (count >= frame.remainingTypeWords) {
        throw std::runtime_error("Structured protobuf message count exceeds remaining records");
    }
    return count;
}

std::string readStringValue(StructuredValueCursor& cursor, uint32_t expectedLength)
{
    if (!cursor.isString) {
        throw std::runtime_error("Structured field stream is not string-typed");
    }
    if (cursor.stringIndex >= cursor.numStrings) {
        throw std::runtime_error("Structured field stream missing string length");
    }
    uint32_t actualLength = cursor.stringLengths[cursor.stringIndex++];
    if (actualLength != expectedLength) {
        throw std::runtime_error("Structured field stream length mismatch");
    }
    std::string value;
    cursor.data.read(value, actualLength);
    return value;
}

template <openzl::protobuf::InputType Type>
size_t readStructuredValue(
        typename openzl::protobuf::InputTraits<Type>::type& value,
        StructuredValueCursor& cursor,
        StructuredDecodedFrame& frame)
{
    using T = typename openzl::protobuf::InputTraits<Type>::type;
    if constexpr (std::is_same_v<T, std::string>) {
        uint32_t len = readLengthControl(frame);
        value = readStringValue(cursor, len);
        return static_cast<size_t>(len) + sizeof(uint32_t);
    } else {
        cursor.data.readLE(value);
        return sizeof(T);
    }
}

struct ReadStructuredField {
    template <openzl::protobuf::InputType Type>
    size_t operator()(
            const openzl::protobuf::Reflection* ref,
            openzl::protobuf::Message& message,
            const openzl::protobuf::FieldDescriptor* field,
            StructuredValueCursor& cursor,
            StructuredDecodedFrame& frame)
    {
        using T = typename openzl::protobuf::InputTraits<Type>::type;
        size_t total = 0;
        if (!field->is_repeated()) {
            T value{};
            total += readStructuredValue<Type>(value, cursor, frame);
            (ref->*openzl::protobuf::InputTraits<Type>::Set)(&message, field, std::move(value));
        } else {
            uint32_t count = readLengthControl(frame);
            total += sizeof(uint32_t);
            auto repeated = ref->GetMutableRepeatedFieldRef<T>(&message, field);
            for (uint32_t i = 0; i < count; ++i) {
                T value{};
                total += readStructuredValue<Type>(value, cursor, frame);
                repeated.Add(std::move(value));
            }
        }
        return total;
    }
};

StructuredValueCursor& requireStructuredCursor(StructuredDecodedFrame& frame, int tag)
{
    auto it = frame.values.find(tag);
    if (it != frame.values.end()) {
        return *it->second;
    }
    if (frame.orderedValues.empty()) {
        throw std::runtime_error("Missing structured field stream for tag " + std::to_string(tag));
    }
    auto cursor = std::move(frame.orderedValues.front());
    frame.orderedValues.pop_front();
    auto inserted = frame.values.emplace(tag, std::move(cursor));
    return *inserted.first->second;
}

size_t readStructuredMessage(
        openzl::protobuf::Message& message,
        StructuredDecodedFrame& frame,
        uint32_t pathHash)
{
    const auto ref = message.GetReflection();
    const auto desc = message.GetDescriptor();
    size_t total = 0;
    for (;;) {
        const auto fieldType = readStructuredFieldType(frame);
        total += sizeof(uint32_t);
        if (fieldType == openzl::protobuf::kStop) {
            return total;
        }

        uint32_t fieldId = 0;
        readLE(frame.fieldIds->data, fieldId);
        total += sizeof(uint32_t);

        auto* field = desc->FindFieldByNumber(static_cast<int>(fieldId));
        if (field == nullptr) {
            throw std::runtime_error("Unknown field id in structured protobuf payload");
        }
        if (fieldType != static_cast<uint32_t>(field->cpp_type())) {
            throw std::runtime_error("Structured protobuf field type mismatch");
        }

        if (fieldType == google::protobuf::FieldDescriptor::CPPTYPE_MESSAGE) {
            uint32_t childHash = structuredExtendPathHash(pathHash, fieldId);
            if (!field->is_repeated()) {
                auto* nested = ref->MutableMessage(&message, field);
                total += readStructuredMessage(*nested, frame, childHash);
            } else {
                const auto count = readRepeatedMessageCount(frame);
                total += sizeof(uint32_t);
                for (uint32_t i = 0; i < count; ++i) {
                    auto* nested = ref->AddMessage(&message, field);
                    total += readStructuredMessage(*nested, frame, childHash);
                }
            }
            continue;
        }

        int tag = structuredFieldTag(pathHash, fieldId);
        auto& cursor = requireStructuredCursor(frame, tag);
        total += openzl::protobuf::call(
                openzl::protobuf::CPPTypeToInputType[fieldType],
                ReadStructuredField{},
                ref,
                message,
                field,
                cursor,
                frame);
    }
}

StructuredDecodedFrame indexStructuredOutputs(const std::vector<openzl::Output>& outputs)
{
    StructuredDecodedFrame frame;
    for (const auto& output : outputs) {
        auto cursor = std::make_unique<StructuredValueCursor>(output, output.contentSize());
        const auto metadata = output.getIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID);
        if (!metadata.has_value()) {
            if (tryAssignStructuredControl(frame, cursor)) {
                continue;
            }
            frame.orderedValues.emplace_back(std::move(cursor));
            continue;
        }
        int tag = *metadata;
        if (tag == kStructuredFieldIdTag) {
            stripStructuredControlHeader(*cursor);
            frame.fieldIds = std::move(cursor);
        } else if (tag == kStructuredFieldTypeTag) {
            stripStructuredControlHeader(*cursor);
            frame.fieldTypes = std::move(cursor);
        } else if (tag == kStructuredFieldLengthTag) {
            stripStructuredControlHeader(*cursor);
            frame.fieldLengths = std::move(cursor);
        } else {
            frame.values.emplace(tag, std::move(cursor));
        }
    }
    if (!frame.fieldIds || !frame.fieldTypes || !frame.fieldLengths) {
        std::string details = "Structured frame missing control streams outputs=" + std::to_string(outputs.size())
                + " ordered=" + std::to_string(frame.orderedValues.size())
                + " ids=" + std::to_string(frame.fieldIds ? 1 : 0)
                + " types=" + std::to_string(frame.fieldTypes ? 1 : 0)
                + " lengths=" + std::to_string(frame.fieldLengths ? 1 : 0);
        size_t limit = std::min<size_t>(outputs.size(), 8);
        for (size_t i = 0; i < limit; ++i) {
            const auto& output = outputs[i];
            const auto type = output.type();
            const auto width = type == openzl::Type::String ? 0 : output.eltWidth();
            const auto elements = type == openzl::Type::String ? 0 : output.numElts();
            const auto metadata = output.getIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID);
            details += " | out[" + std::to_string(i)
                    + "] type=" + std::to_string(static_cast<int>(type))
                    + " width=" + std::to_string(width)
                    + " elts=" + std::to_string(elements)
                    + " size=" + std::to_string(output.contentSize())
                    + " tag=" + std::to_string(metadata.has_value() ? *metadata : 0)
                    + " present=" + std::to_string(metadata.has_value() ? 1 : 0);
            if (type == openzl::Type::Numeric && width == 4 && elements >= 2) {
                uint32_t word0 = 0;
                uint32_t word1 = 0;
                StructuredValueCursor cursor(output, output.contentSize());
                cursor.data.readLE(word0);
                cursor.data.readLE(word1);
                char wordsBuf[64];
                std::snprintf(wordsBuf, sizeof(wordsBuf), " first=[0x%08x,0x%08x]", word0, word1);
                details += wordsBuf;
            }
        }
        throw std::runtime_error(details);
    }
    constexpr size_t controlHeaderWords = 2;
    frame.remainingTypeWords = frame.fieldTypes->bytes.size() / sizeof(uint32_t) - controlHeaderWords;
    return frame;
}

// Repeated submessages with optional fixed-width and text fields can be written
// directly in canonical field order. Other schemas still use protobuf reflection.
unsigned directStructuredWireDepth(const google::protobuf::Descriptor& descriptor,
        unsigned remainingDepth, std::unordered_map<const google::protobuf::Descriptor*, unsigned>& depths)
{
    using Field = google::protobuf::FieldDescriptor;
    if (remainingDepth == 0 || descriptor.extension_range_count() != 0 || descriptor.real_oneof_decl_count() != 0) {
        return 0;
    }
    // Zero is also the in-progress marker, so recursive descriptors use reflection.
    auto [entry, inserted] = depths.try_emplace(&descriptor, 0);
    if (!inserted) {
        return entry->second <= remainingDepth ? entry->second : 0;
    }
    unsigned depth = 1;
    for (int i = 0; i < descriptor.field_count(); ++i) {
        const auto* field = descriptor.field(i);
        if (field->is_required() || field->is_map()) {
            return 0;
        }
        if (field->type() == Field::TYPE_MESSAGE) {
            unsigned childDepth = directStructuredWireDepth(*field->message_type(), remainingDepth - 1, depths);
            if (childDepth == 0) {
                return 0;
            }
            depth = std::max(depth, childDepth + 1);
        } else if (!field->has_presence()) {
            return 0;
        } else {
            switch (field->type()) {
                case Field::TYPE_DOUBLE:
                case Field::TYPE_FLOAT:
                case Field::TYPE_FIXED64:
                case Field::TYPE_FIXED32:
                case Field::TYPE_SFIXED64:
                case Field::TYPE_SFIXED32:
                case Field::TYPE_STRING:
                case Field::TYPE_BYTES:
                    break;
                default:
                    return 0;
            }
        }
    }
    depths.at(&descriptor) = depth;
    return depth;
}

void appendStructuredVarint(std::string& wire, uint32_t value)
{
    uint8_t bytes[5];
    auto* end = google::protobuf::io::CodedOutputStream::WriteVarint32ToArray(value, bytes);
    wire.append(reinterpret_cast<const char*>(bytes), static_cast<size_t>(end - bytes));
}

template <typename T>
void appendStructuredFixed(
        std::string& wire, uint32_t field, unsigned wireType, StructuredValueCursor& cursor)
{
    T value = 0;
    cursor.data.readLE(value);
    const T littleEndian = openzl::protobuf::utils::toLE(value);
    appendStructuredVarint(wire, (field << 3) | wireType);
    wire.append(reinterpret_cast<const char*>(&littleEndian), sizeof(T));
}

void appendStructuredDelimited(std::string& wire, uint32_t field, std::string_view value)
{
    appendStructuredVarint(wire, (field << 3) | 2);
    appendStructuredVarint(wire, static_cast<uint32_t>(value.size()));
    wire.append(value);
}

struct DirectFieldCacheEntry {
    const google::protobuf::FieldDescriptor* descriptor = nullptr;
    StructuredValueCursor* cursor = nullptr;
};

// One cache belongs to one descriptor and field path within the current frame.
// Repeated submessages share it, while sparse or high field numbers retain the
// existing schema lookup. The cursor is filled lazily to preserve stream order.
using DirectFieldCache = std::array<DirectFieldCacheEntry, 16>;

bool writeDirectStructuredWire(const google::protobuf::Descriptor& descriptor,
        StructuredDecodedFrame& frame, uint32_t pathHash, std::string& wire,
        DirectFieldCache& fields)
{
    using Field = google::protobuf::FieldDescriptor;
    using WireFormat = google::protobuf::internal::WireFormatLite;
    uint32_t previousField = 0;
    std::string nested;
    for (;;) {
        const auto fieldType = readStructuredFieldType(frame);
        if (fieldType == openzl::protobuf::kStop) {
            return true;
        }
        uint32_t fieldId = 0;
        readLE(frame.fieldIds->data, fieldId);
        if (fieldId <= previousField) {
            // Reflection preserves canonical order and handles duplicates.
            return false;
        }
        previousField = fieldId;
        DirectFieldCacheEntry uncached;
        // The ordering check above excludes field number zero.
        auto& cached = fieldId <= fields.size() ? fields[fieldId - 1] : uncached;
        if (cached.descriptor == nullptr) {
            cached.descriptor = descriptor.FindFieldByNumber(static_cast<int>(fieldId));
        }
        const auto* field = cached.descriptor;
        if (field == nullptr || fieldType != static_cast<uint32_t>(field->cpp_type())) {
            return false;
        }
        if (field->type() == Field::TYPE_MESSAGE) {
            const auto childHash = structuredExtendPathHash(pathHash, fieldId);
            const auto count = field->is_repeated() ? readRepeatedMessageCount(frame) : 1;
            DirectFieldCache childFields{};
            for (uint32_t i = 0; i < count; ++i) {
                nested.clear();
                if (!writeDirectStructuredWire(*field->message_type(), frame, childHash, nested, childFields)
                        || nested.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
                    return false;
                }
                appendStructuredDelimited(wire, fieldId, nested);
            }
            continue;
        }
        if (cached.cursor == nullptr) {
            cached.cursor = &requireStructuredCursor(frame, structuredFieldTag(pathHash, fieldId));
        }
        auto& cursor = *cached.cursor;
        switch (field->type()) {
            case Field::TYPE_DOUBLE:
            case Field::TYPE_FIXED64:
            case Field::TYPE_SFIXED64:
                appendStructuredFixed<uint64_t>(wire, fieldId, 1, cursor);
                break;
            case Field::TYPE_FLOAT:
            case Field::TYPE_FIXED32:
            case Field::TYPE_SFIXED32:
                appendStructuredFixed<uint32_t>(wire, fieldId, 5, cursor);
                break;
            case Field::TYPE_STRING:
            case Field::TYPE_BYTES: {
                const auto length = readLengthControl(frame);
                if (!cursor.isString || cursor.stringIndex >= cursor.numStrings || cursor.stringLengths[cursor.stringIndex++] != length
                        || length > cursor.bytes.size() - cursor.stringOffset
                        || length > static_cast<uint32_t>(std::numeric_limits<int>::max())) {
                    return false;
                }
                const auto value = cursor.bytes.substr(cursor.stringOffset, length);
                cursor.stringOffset += length;
                if (field->type() == Field::TYPE_STRING && !WireFormat::VerifyUtf8String(
                        value.data(), static_cast<int>(length), WireFormat::SERIALIZE, field->full_name())) {
                    return false;
                }
                appendStructuredDelimited(wire, fieldId, value);
                break;
            }
            default:
                return false;
        }
    }
}

} // namespace

std::vector<openzl::Input> makeStructuredProtoInputs(const StructuredProtoBuffers& buffers)
{
    thread_local std::vector<uint32_t> fieldIdsScratch;
    thread_local std::vector<uint32_t> fieldTypesScratch;
    thread_local std::vector<uint32_t> fieldLengthsScratch;
    std::vector<openzl::Input> inputs;
    inputs.reserve(3 + buffers.valueStreams.size());

    auto addControl = [&inputs](const StructuredProtoBuffer& pinned,
                                int tag,
                                uint32_t controlKind,
                                std::vector<uint32_t>& scratch) {
        scratch.clear();
        scratch.reserve(pinned.size / 4 + 2);
        scratch.push_back(kStructuredControlMagic);
        scratch.push_back(controlKind);
        if (pinned.size != 0) {
            auto const* values = reinterpret_cast<const uint32_t*>(pinned.address);
            scratch.insert(scratch.end(), values, values + (pinned.size / 4));
        }
        auto input = openzl::Input::refNumeric(scratch.data(), 4, scratch.size());
        input.setIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID, tag);
        inputs.emplace_back(std::move(input));
    };
    addControl(buffers.fieldIds, kStructuredFieldIdTag, kStructuredControlFieldIds, fieldIdsScratch);
    addControl(buffers.fieldTypes, kStructuredFieldTypeTag, kStructuredControlFieldTypes, fieldTypesScratch);
    addControl(buffers.fieldLengths, kStructuredFieldLengthTag, kStructuredControlFieldLengths, fieldLengthsScratch);

    for (const auto& stream : buffers.valueStreams) {
        openzl::Input input = [&stream]() {
            switch (stream.kind) {
                case 1:
                case 3:
                case 6:
                case 8:
                    return openzl::Input::refNumeric(stream.data.address, 4, stream.data.size / 4);
                case 2:
                case 4:
                case 5:
                    return openzl::Input::refNumeric(stream.data.address, 8, stream.data.size / 8);
                case 7:
                    return openzl::Input::refNumeric(stream.data.address, 1, stream.data.size);
                case 9:
                    return openzl::Input::refString(
                            stream.data.address,
                            stream.data.size,
                            reinterpret_cast<const uint32_t*>(stream.lengths.address),
                            stream.lengths.size / 4);
                default:
                    throw std::runtime_error("Unsupported structured protobuf logical field kind");
            }
        }();
        input.setIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID, stream.tag);
        inputs.emplace_back(std::move(input));
    }
    return inputs;
}

StructuredProtoCompressor::StructuredProtoCompressor(
        const google::protobuf::Descriptor& descriptor)
        : compressor_(createStructuredCompressor(&descriptor))
{
    configure();
}

StructuredProtoCompressor::StructuredProtoCompressor(const std::string& serializedGraph)
{
    compressor_.deserialize(serializedGraph);
    configure();
}

void StructuredProtoCompressor::configure()
{
    cctx_.setParameter(CParam::StickyParameters, 1);
    cctx_.setParameter(CParam::CompressionLevel, 1);
    cctx_.setParameter(CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);
    cctx_.refCompressor(compressor_);
}

std::string StructuredProtoCompressor::compress(const std::vector<Input>& inputs)
{
    return cctx_.compress(inputs);
}

std::string StructuredProtoCompressor::compressSample(const std::string& sample)
{
    const auto storage = parseStructuredSample(sample);
    return compress(buildStructuredInputs(storage));
}

std::string decompressStructuredProto(
        const std::string& compressed,
        google::protobuf::Message& message)
{
    // The stream views are valid while the context and its outputs remain alive.
    DCtx dctx;
    const auto outputs = dctx.decompress(compressed);
    auto frame = indexStructuredOutputs(outputs);
    std::string proto;
    const auto& descriptor = *message.GetDescriptor();
    std::unordered_map<const google::protobuf::Descriptor*, unsigned> depths;
    if (directStructuredWireDepth(descriptor, 16, depths) != 0) {
        DirectFieldCache fields{};
        if (writeDirectStructuredWire(descriptor, frame, kStructuredRootPathHash, proto, fields)) {
            if (proto.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
                throw std::runtime_error("Failed to serialize structured protobuf message");
            }
            return proto;
        }
        frame = indexStructuredOutputs(outputs);
    }
    message.Clear();
    readStructuredMessage(message, frame, kStructuredRootPathHash);
    if (!message.SerializeToString(&proto)) {
        throw std::runtime_error("Failed to serialize structured protobuf message");
    }
    return proto;
}

std::vector<std::string> trainStructuredProto(
        const google::protobuf::Descriptor& descriptor,
        size_t sampleCount,
        const std::function<std::string(size_t)>& readSample,
        const StructuredProtoTrainingOptions& options)
{
    auto baseCompressor = createStructuredCompressor(&descriptor);
    std::vector<StructuredSampleStorage> storages;
    storages.reserve(sampleCount);
    std::vector<training::MultiInput> multiInputs;
    multiInputs.reserve(sampleCount);
    for (size_t idx = 0; idx < sampleCount; ++idx) {
        storages.emplace_back(parseStructuredSample(readSample(idx)));
        auto inputs = buildStructuredInputs(storages.back());
        training::MultiInput multi;
        for (auto& input : inputs) {
            multi.add(std::move(input));
        }
        multiInputs.emplace_back(std::move(multi));
    }

    openzl::training::TrainParams params;
    if (options.threads > 0) {
        params.threads = static_cast<uint32_t>(options.threads);
    }
    if (options.numSamples > 0) {
        params.numSamples = static_cast<size_t>(options.numSamples);
    }
    if (options.maxTimeSecs > 0) {
        params.maxTimeSecs = static_cast<size_t>(options.maxTimeSecs);
    }
    params.paretoFrontier = options.pareto;
    params.compressorGenFunc = [&descriptor](
            openzl::poly::string_view serialized,
            openzl::poly::string_view dictBundle) {
        auto up = std::make_unique<openzl::Compressor>(createStructuredCompressor(&descriptor));
        up->deserialize(serialized, dictBundle);
        return up;
    };

    baseCompressor.setParameter(openzl::CParam::FormatVersion, ZL_getDefaultEncodingVersion());
    auto trained = openzl::training::train(multiInputs, baseCompressor, params);

    std::vector<std::string> graphs;
    graphs.reserve(trained.size());
    for (auto& result : trained) {
        graphs.emplace_back(std::move(result.serializedCompressor));
    }
    return graphs;
}

} // namespace openzl::protobuf
