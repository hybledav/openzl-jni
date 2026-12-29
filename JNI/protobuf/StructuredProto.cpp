#include "StructuredProto.h"
#include "OpenZLTypedFrame.h"
#include "openzl/cpp/FrameInfo.hpp"
#include "CanonicalWireWriter.h"
#include "ReconstructionBudget.h"
#include "ProtobufLayoutMismatch.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <memory>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/wire_format_lite.h>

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

using jni::kStructuredFieldIdTag;
using jni::kStructuredFieldTypeTag;
using jni::kStructuredFieldLengthTag;
using jni::kStructuredControlMagic;
using jni::kStructuredControlFieldIds;
using jni::kStructuredControlFieldTypes;
using jni::kStructuredControlFieldLengths;
constexpr size_t kMaxRetainedControlWords = 256 * 1024 / sizeof(uint32_t);
constexpr uint32_t kStructuredRootPathHash = 0x811c9dc5u;
constexpr uint32_t kStructuredFnvPrime = 0x01000193u;
constexpr size_t kMaxStructuredSchemaDepth = 100;
constexpr size_t kMaxStructuredFieldPaths = 65536;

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

struct StructuredFieldPath {
    size_t parent;
    const google::protobuf::FieldDescriptor* field;
};

constexpr size_t kRootFieldPath = std::numeric_limits<size_t>::max();

std::string describeStructuredFieldPath(const std::vector<StructuredFieldPath>& paths, size_t index)
{
    // Only render diagnostic paths on collision. A bounded schema can contain
    // many shared subtrees, so retaining every dotted name amplifies memory use.
    std::vector<const google::protobuf::FieldDescriptor*> reversed;
    while (index != kRootFieldPath) {
        const auto& path = paths[index];
        reversed.push_back(path.field);
        index = path.parent;
    }
    std::string result(reversed.back()->containing_type()->full_name());
    for (auto it = reversed.rbegin(); it != reversed.rend(); ++it) {
        result += '.';
        result += (*it)->name();
    }
    return result;
}

void collectStructuredFieldClusters(
        const google::protobuf::Descriptor* descriptor,
        uint32_t pathHash,
        size_t parentPath,
        std::vector<StructuredFieldPath>& paths,
        std::unordered_map<int, size_t>& fieldPathsByTag,
        std::vector<std::pair<int, ZL_ClusteringConfig_TypeSuccessor>>& taggedClusters,
        std::array<const google::protobuf::Descriptor*, kMaxStructuredSchemaDepth>& ancestors,
        size_t depth,
        size_t& remainingPaths)
{
    if (depth == ancestors.size()) {
        throw std::length_error("Structured protobuf schema exceeds the message nesting limit");
    }
    const auto ancestorEnd = ancestors.begin() + depth;
    if (std::find(ancestors.begin(), ancestorEnd, descriptor) != ancestorEnd) {
        throw std::invalid_argument("Recursive protobuf schema is unsupported for structured graph creation: "
                + std::string(descriptor->full_name()));
    }
    // A shared child still needs clusters for each parent path.
    ancestors[depth] = descriptor;
    for (int i = 0; i < descriptor->field_count(); ++i) {
        // Include message edges in the budget, even when they lead to empty messages.
        if (remainingPaths == 0) {
            throw std::length_error("Structured protobuf schema exceeds the field path limit");
        }
        --remainingPaths;
        const auto* field = descriptor->field(i);
        const size_t fieldPath = paths.size();
        paths.push_back({parentPath, field});
        if (field->cpp_type() == google::protobuf::FieldDescriptor::CPPTYPE_MESSAGE) {
            collectStructuredFieldClusters(
                    field->message_type(),
                    structuredExtendPathHash(pathHash, static_cast<uint32_t>(field->number())),
                    fieldPath,
                    paths,
                    fieldPathsByTag,
                    taggedClusters,
                    ancestors,
                    depth + 1,
                    remainingPaths);
            continue;
        }
        const int tag = structuredFieldTag(pathHash, static_cast<uint32_t>(field->number()));
        const auto [existing, inserted] = fieldPathsByTag.emplace(tag, fieldPath);
        if (!inserted) {
            throw std::invalid_argument("Structured protobuf field tag collision " + std::to_string(tag)
                    + " between " + describeStructuredFieldPath(paths, existing->second)
                    + " and " + describeStructuredFieldPath(paths, fieldPath));
        }
        taggedClusters.emplace_back(tag, makeStructuredFieldSuccessor(field));
    }
}

std::vector<std::pair<int, ZL_ClusteringConfig_TypeSuccessor>> structuredFieldClusters(
        const google::protobuf::Descriptor* descriptor)
{
    std::vector<std::pair<int, ZL_ClusteringConfig_TypeSuccessor>> taggedClusters;
    taggedClusters.reserve(std::min(static_cast<size_t>(descriptor->field_count()), kMaxStructuredFieldPaths) + 3u);

    auto controlSuccessor = makeStructuredTypeSuccessor(ZL_Type_numeric, 4, kStructuredNumericCodecIdx);
    taggedClusters.emplace_back(kStructuredFieldIdTag, controlSuccessor);
    taggedClusters.emplace_back(kStructuredFieldTypeTag, controlSuccessor);
    taggedClusters.emplace_back(kStructuredFieldLengthTag, controlSuccessor);
    std::array<const google::protobuf::Descriptor*, kMaxStructuredSchemaDepth> ancestors{};
    size_t remainingPaths = kMaxStructuredFieldPaths;
    std::vector<StructuredFieldPath> paths;
    std::unordered_map<int, size_t> fieldPathsByTag;
    collectStructuredFieldClusters(descriptor, kStructuredRootPathHash, kRootFieldPath,
            paths, fieldPathsByTag, taggedClusters, ancestors, 0, remainingPaths);
    return taggedClusters;
}

openzl::Compressor createStructuredCompressor(const google::protobuf::Descriptor* descriptor)
{
    auto taggedClusters = structuredFieldClusters(descriptor);
    openzl::Compressor compressor;
    auto ace = ZL_Compressor_buildACEGraph(compressor.get());
    const ZL_GraphID successors[1] = { ace };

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

StructuredSampleStorage parseStructuredSample(const std::string& sample, size_t* remainingLanes = nullptr)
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
    // Every value needs at least four 32-bit header words. Check before reserve.
    if (fieldCount > static_cast<size_t>(end - cursor) / 16) {
        throw std::invalid_argument("Invalid structured field count");
    }
    if (remainingLanes != nullptr) {
        if (*remainingLanes < 3 || fieldCount > *remainingLanes - 3) {
            throw std::length_error("Too many structured validation inputs");
        }
        *remainingLanes -= 3 + fieldCount;
    }
    storage.valueStreams.reserve(fieldCount);

    for (uint32_t i = 0; i < fieldCount; ++i) {
        StructuredSampleFieldStorage field;
        field.tag = static_cast<int>(readStructuredSampleUInt32(cursor, end));
        field.kind = static_cast<int>(readStructuredSampleUInt32(cursor, end));
        uint32_t dataSize = readStructuredSampleUInt32(cursor, end);
        uint32_t lengthsSize = readStructuredSampleUInt32(cursor, end);
        requireStructuredSampleBytes(cursor, end, dataSize);
        if (lengthsSize > static_cast<size_t>(end - cursor) - dataSize) {
            throw std::invalid_argument("Truncated structured lengths");
        }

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
    size_t wireOffset = 0;
    size_t wireStringIndex = 0;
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

void stripStructuredControlHeader(StructuredValueCursor& cursor, uint32_t expectedKind)
{
    if (jni::structuredControlKind(cursor.bytes) != expectedKind) {
        throw std::runtime_error("Structured protobuf control header does not match its tag");
    }
    uint32_t ignored = 0;
    cursor.data.readLE(ignored);
    cursor.data.readLE(ignored);
}

void assignUntaggedStructuredControls(StructuredDecodedFrame& frame)
{
    // Do not consume a candidate until all three controls can be identified.
    // Legacy value streams can start with one or more valid-looking headers.
    std::array<std::unique_ptr<StructuredValueCursor>*, 3> controls{
            &frame.fieldIds, &frame.fieldTypes, &frame.fieldLengths};
    std::array<StructuredValueCursor*, 3> candidates{};
    std::array<bool, 3> duplicate{};
    for (const auto& cursor : frame.orderedValues) {
        const uint32_t kind = jni::structuredControlKind(cursor->bytes);
        if (kind == 0 || *controls[kind - 1]) continue;
        const auto index = kind - 1;
        if (candidates[index]) duplicate[index] = true;
        else candidates[index] = cursor.get();
    }
    for (size_t i = 0; i < controls.size(); ++i) {
        if (!*controls[i] && !candidates[i]) return;
    }
    if (std::any_of(duplicate.begin(), duplicate.end(), [](bool value) { return value; })) {
        throw std::runtime_error("Structured protobuf frame contains ambiguous untagged control streams");
    }
    for (auto& cursor : frame.orderedValues) {
        for (size_t i = 0; i < candidates.size(); ++i) {
            if (candidates[i] && cursor.get() == candidates[i]) {
                stripStructuredControlHeader(*cursor, static_cast<uint32_t>(i + 1));
                *controls[i] = std::move(cursor);
                break;
            }
        }
    }
    frame.orderedValues.erase(std::remove_if(frame.orderedValues.begin(), frame.orderedValues.end(),
            [](const auto& cursor) { return !cursor; }), frame.orderedValues.end());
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

uint32_t readStructuredFieldType(openzl::protobuf::StringReader& reader, size_t& remainingTypeWords)
{
    if (remainingTypeWords == 0) {
        throw std::runtime_error("Structured protobuf message missing STOP");
    }
    uint32_t type = 0;
    readLE(reader, type);
    --remainingTypeWords;
    return type;
}

void requireStructuredChildren(uint32_t count, size_t remainingTypeWords)
{
    // At minimum each child needs a STOP.
    if (count > remainingTypeWords) {
        throw std::runtime_error("Structured protobuf message count exceeds remaining records");
    }
}

std::string readStringValue(StructuredValueCursor& cursor, uint32_t expectedLength, jni::ReconstructionBudget* budget)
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
    if (budget != nullptr) budget->chargeString(actualLength);
    std::string value;
    cursor.data.read(value, actualLength);
    return value;
}

template <openzl::protobuf::InputType Type>
size_t readStructuredValue(
        typename openzl::protobuf::InputTraits<Type>::type& value,
        StructuredValueCursor& cursor,
        StructuredDecodedFrame& frame,
        jni::ReconstructionBudget* budget)
{
    using T = typename openzl::protobuf::InputTraits<Type>::type;
    if constexpr (std::is_same_v<T, std::string>) {
        uint32_t len = readLengthControl(frame);
        value = readStringValue(cursor, len, budget);
        return static_cast<size_t>(len) + sizeof(uint32_t);
    } else if constexpr (std::is_same_v<T, bool>) {
        uint8_t byte = 0;
        cursor.data.readLE(byte);
        value = byte != 0;
        return sizeof(byte);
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
            StructuredDecodedFrame& frame,
            jni::ReconstructionBudget* budget)
    {
        using T = typename openzl::protobuf::InputTraits<Type>::type;
        size_t total = 0;
        if (!field->is_repeated()) {
            T value{};
            total += readStructuredValue<Type>(value, cursor, frame, budget);
            (ref->*openzl::protobuf::InputTraits<Type>::Set)(&message, field, std::move(value));
        } else {
            uint32_t count = readLengthControl(frame);
            total += sizeof(uint32_t);
            auto repeated = ref->GetMutableRepeatedFieldRef<T>(&message, field);
            for (uint32_t i = 0; i < count; ++i) {
                T value{};
                total += readStructuredValue<Type>(value, cursor, frame, budget);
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
        uint32_t pathHash,
        bool root,
        jni::ReconstructionBudget* budget,
        int depth = 0)
{
    if (budget != nullptr && depth > jni::ReconstructionBudget::maxDepth) {
        throw std::length_error("Decoded protobuf exceeds the reconstruction depth limit");
    }
    const auto ref = message.GetReflection();
    const auto desc = message.GetDescriptor();
    size_t total = 0;
    while (frame.remainingTypeWords != 0) {
        const auto fieldType = readStructuredFieldType(frame.fieldTypes->data, frame.remainingTypeWords);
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
                total += readStructuredMessage(*nested, frame, childHash, false, budget, depth + 1);
            } else {
                const auto count = readLengthControl(frame);
                requireStructuredChildren(count, frame.remainingTypeWords);
                total += sizeof(uint32_t);
                for (uint32_t i = 0; i < count; ++i) {
                    auto* nested = ref->AddMessage(&message, field);
                    total += readStructuredMessage(*nested, frame, childHash, false, budget, depth + 1);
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
                frame,
                budget);
    }
    // Older producers could omit the final STOP of the outer message.
    if (!root || !frame.fieldIds->data.atEnd() || !frame.fieldLengths->data.atEnd()) {
        throw std::runtime_error("Structured protobuf message missing STOP");
    }
    return total;
}

StructuredDecodedFrame indexStructuredOutputs(const std::vector<openzl::Output>& outputs)
{
    StructuredDecodedFrame frame;
    const bool orderedControls = jni::hasOrderedStructuredControlHeaders(outputs);
    bool taggedControl = false;
    std::array<std::unique_ptr<StructuredValueCursor>*, 3> controls{
            &frame.fieldIds, &frame.fieldTypes, &frame.fieldLengths};
    for (size_t i = 0; i < outputs.size(); ++i) {
        const auto& output = outputs[i];
        auto cursor = std::make_unique<StructuredValueCursor>(output, output.contentSize());
        const auto metadata = output.getIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID);
        uint32_t kind = metadata ? jni::expectedStructuredControlKind(*metadata) : 0;
        if (kind != 0) taggedControl = true;
        if (orderedControls && i < controls.size()) {
            // The producer's ordered headers are authoritative. Later value
            // streams with identical leading bytes are ordinary values.
            const auto orderedKind = static_cast<uint32_t>(i + 1);
            if (metadata && kind != orderedKind) {
                throw std::runtime_error("Structured protobuf control header does not match its tag");
            }
            kind = orderedKind;
        }
        if (kind != 0) {
            stripStructuredControlHeader(*cursor, kind);
            if (*controls[kind - 1]) throw std::runtime_error("Structured protobuf frame contains duplicate control stream");
            *controls[kind - 1] = std::move(cursor);
        } else if (!metadata) {
            frame.orderedValues.emplace_back(std::move(cursor));
        } else {
            if (!frame.values.emplace(*metadata, std::move(cursor)).second) {
                throw std::runtime_error("Structured protobuf frame contains duplicate field tag " + std::to_string(*metadata));
            }
        }
    }
    if (!taggedControl && !orderedControls && jni::hasLegacyStreamLayout(outputs)) {
        throw jni::ProtobufLayoutMismatch("Structured frame missing control streams: legacy protobuf output layout");
    }
    if (!frame.fieldIds || !frame.fieldTypes || !frame.fieldLengths) {
        assignUntaggedStructuredControls(frame);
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
        if (taggedControl) throw std::runtime_error(details);
        throw jni::ProtobufLayoutMismatch(details);
    }
    constexpr size_t controlHeaderWords = 2;
    frame.remainingTypeWords = frame.fieldTypes->bytes.size() / sizeof(uint32_t) - controlHeaderWords;
    return frame;
}

// Keep the original cursors unchanged if the frame needs legacy reconstruction.
struct StructuredWireFrame {
    using Cursor = StructuredValueCursor;

    openzl::protobuf::StringReader fieldIds;
    openzl::protobuf::StringReader fieldTypes;
    openzl::protobuf::StringReader fieldLengths;
    const StructuredDecodedFrame& original;
    size_t remainingTypeWords;
    size_t nextOrderedValue = 0;
    std::unordered_map<int, StructuredValueCursor*> orderedMatches;

    explicit StructuredWireFrame(const StructuredDecodedFrame& frame)
            : fieldIds(frame.fieldIds->data), fieldTypes(frame.fieldTypes->data)
            , fieldLengths(frame.fieldLengths->data), original(frame)
            , remainingTypeWords(frame.remainingTypeWords)
    {
    }

    uint32_t readLength()
    {
        uint32_t length;
        fieldLengths.readLE(length);
        return length;
    }

    bool hasFields() const { return !fieldTypes.atEnd(); }

    uint32_t readFieldType()
    {
        return readStructuredFieldType(fieldTypes, remainingTypeWords);
    }

    uint32_t readFieldId()
    {
        uint32_t id;
        fieldIds.readLE(id);
        return id;
    }

    uint32_t childPath(uint32_t path, uint32_t id) const { return structuredExtendPathHash(path, id); }

    void expectChildren(uint32_t count) const { requireStructuredChildren(count, remainingTypeWords); }

    void expectChild() const
    {
        if (fieldTypes.atEnd()) reject("Structured protobuf nested message is truncated");
    }

    void finishMessage(bool terminated, bool root) const
    {
        if (!terminated && (!root || !fieldIds.atEnd() || !fieldLengths.atEnd())) {
            reject("Structured protobuf message missing STOP");
        }
    }

    [[noreturn]] void reject(const char* message) const { throw std::runtime_error(message); }

    std::string_view readBytes(StructuredValueCursor& cursor, size_t count) const
    {
        const auto bytes = cursor.bytes;
        if (count > bytes.size() - cursor.wireOffset) {
            reject("Structured protobuf value stream is truncated");
        }
        if (count == 0) return {};
        std::string_view view(bytes.data() + cursor.wireOffset, count);
        cursor.wireOffset += count;
        return view;
    }

    std::string_view readString(StructuredValueCursor& cursor, uint32_t length) const
    {
        const auto* lengths = cursor.stringLengths;
        if (!cursor.isString || cursor.wireStringIndex >= cursor.numStrings
            || lengths[cursor.wireStringIndex++] != length) {
            reject("Structured field stream length mismatch");
        }
        return readBytes(cursor, length);
    }

    StructuredValueCursor& value(const jni::wire::Field& field, uint32_t path)
    {
        const auto tag = structuredFieldTag(path, static_cast<uint32_t>(field.number()));
        auto tagged = original.values.find(tag);
        if (tagged != original.values.end()) {
            return *tagged->second;
        }
        auto guessed = orderedMatches.find(tag);
        if (guessed != orderedMatches.end()) {
            return *guessed->second;
        }
        if (nextOrderedValue == original.orderedValues.size()) {
            throw std::runtime_error("Missing structured field stream for tag " + std::to_string(tag));
        }
        auto* cursor = original.orderedValues[nextOrderedValue++].get();
        orderedMatches.emplace(tag, cursor);
        return *cursor;
    }
};


} // namespace

void validateStructuredProtoSchema(const google::protobuf::Descriptor& descriptor)
{
    (void)structuredFieldClusters(&descriptor);
}

std::vector<openzl::Input> makeStructuredProtoInputs(StructuredProtoBuffers& buffers)
{
    thread_local std::array<std::vector<uint32_t>, 3> cachedControls;
    std::vector<openzl::Input> inputs;
    inputs.reserve(3 + buffers.valueStreams.size());

    auto addControl = [&inputs, &buffers](const StructuredProtoBuffer& pinned, int tag, uint32_t controlKind) {
        const size_t words = pinned.size / sizeof(uint32_t) + 2;
        const size_t index = controlKind - 1;
        auto& scratch = words <= kMaxRetainedControlWords
                ? cachedControls[index]
                : buffers.temporaryControls[index];
        scratch.clear();
        scratch.reserve(words);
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
    addControl(buffers.fieldIds, kStructuredFieldIdTag, kStructuredControlFieldIds);
    addControl(buffers.fieldTypes, kStructuredFieldTypeTag, kStructuredControlFieldTypes);
    addControl(buffers.fieldLengths, kStructuredFieldLengthTag, kStructuredControlFieldLengths);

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
    // Older serialized graphs can leave the version unspecified.
    if (compressor_.getParameter(CParam::FormatVersion) == 0) {
        cctx_.setParameter(CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);
    }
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
        google::protobuf::Message& message,
        size_t maxWireBytes,
        std::optional<size_t> maxReconstructionBytes)
{
    std::string proto;
    decompressStructuredProtoTo(compressed, message, proto, maxWireBytes, maxReconstructionBytes);
    return proto;
}

void decompressStructuredProtoTo(
        const std::string& compressed,
        google::protobuf::Message& message,
        std::string& proto,
        size_t maxWireBytes,
        std::optional<size_t> maxReconstructionBytes)
{
    // The indexed byte and string-length views are owned by this decompression context.
    DCtx dctx;
    const auto outputs = dctx.decompress(compressed);
    reconstructStructuredProtoTo(outputs, message, proto, maxWireBytes, maxReconstructionBytes);
}

void reconstructStructuredProtoTo(
        const std::vector<openzl::Output>& outputs,
        google::protobuf::Message& message,
        std::string& proto,
        size_t maxWireBytes,
        std::optional<size_t> maxReconstructionBytes)
{
    auto frame = indexStructuredOutputs(outputs);
    const auto* descriptor = message.GetDescriptor();
    if (jni::wire::supportsCanonicalEmission(*descriptor)) {
        proto.clear();
        StructuredWireFrame projection(frame);
        try {
            if (jni::wire::writeMessage(*descriptor, projection, kStructuredRootPathHash, proto, maxWireBytes)) {
                return;
            }
        } catch (const jni::wire::ProvisionalWireOverflow&) {
            if (!maxReconstructionBytes) throw;
        }
    }
    const auto serialize = [&](google::protobuf::Message& result, jni::ReconstructionBudget* budget) {
        readStructuredMessage(result, frame, kStructuredRootPathHash, true, budget);
        jni::wire::checkSerializedSize(result.ByteSizeLong(), maxWireBytes);
        if (!result.SerializeToString(&proto)) {
            throw std::runtime_error("Failed to serialize structured protobuf message");
        }
    };
    if (maxReconstructionBytes) {
        jni::ReconstructionBudget budget(*maxReconstructionBytes);
        google::protobuf::Arena arena(budget.arenaOptions());
        serialize(*message.New(&arena), &budget);
    } else {
        message.Clear();
        serialize(message, nullptr);
    }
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
    if (options.maxNumCandidates > 0) {
        // Pareto pruning needs two points for each of its three objectives.
        params.maxNumCandidates = static_cast<size_t>(std::max(6, options.maxNumCandidates));
    }
    params.paretoFrontier = options.pareto;
    params.compressorGenFunc = [&descriptor](
            openzl::poly::string_view serialized,
            openzl::poly::string_view dictBundle) {
        auto up = std::make_unique<openzl::Compressor>(createStructuredCompressor(&descriptor));
        up->deserialize(serialized, dictBundle);
        return up;
    };

    baseCompressor.setParameter(openzl::CParam::FormatVersion,
            options.formatVersion == 0 ? ZL_getDefaultEncodingVersion() : options.formatVersion);
    auto trained = openzl::training::train(multiInputs, baseCompressor, params);
    if (options.maxNumCandidates > 0 && trained.size() > static_cast<size_t>(options.maxNumCandidates)) {
        trained.resize(static_cast<size_t>(options.maxNumCandidates));
    }

    std::vector<std::string> graphs;
    graphs.reserve(trained.size());
    for (auto& result : trained) {
        graphs.emplace_back(std::move(result.serializedCompressor));
    }
    return graphs;
}

namespace {
using validation::kMaxGraphBytes;
using validation::kMaxLanes;
using validation::kMaxSnapshotBytes;
using validation::Probe;
using validation::Stats;
using validation::Status;
constexpr int64_t kRawPrefixBytes = 4;
constexpr size_t kPackedEntryBytes = 7 * sizeof(uint32_t);

struct UnsupportedNativeRoute : std::runtime_error {
    using runtime_error::runtime_error;
};
struct EvaluationBudgetExceeded : std::length_error {
    using length_error::length_error;
};
struct EvaluationInvariant : std::runtime_error {
    using runtime_error::runtime_error;
};
struct EvaluationTimerFailure : std::runtime_error {
    using runtime_error::runtime_error;
};

// Validate the current snapshot grammar before invoking a fitted graph. Legacy
// frame decoding may accept an omitted outer STOP. The generated encoder always
// writes it, and measured inputs must exhaust all three controls and all lanes.
class SnapshotShape {
    struct Lane {
        const StructuredSampleFieldStorage& field;
        size_t remaining;
        size_t nextString = 0;
    };
    const StructuredSampleStorage& sample_;
    std::unordered_map<int, Lane> lanes_;
    // Parsed controls include a magic word and a control-kind word.
    size_t id_ = 2, type_ = 2, length_ = 2;

    void message(const google::protobuf::Descriptor& descriptor, uint32_t path, size_t depth)
    {
        if (depth >= kMaxStructuredSchemaDepth) throw EvaluationInvariant("Snapshot nesting limit");
        for (;;) {
            auto kind = sample_.fieldTypes.at(type_++);
            if (kind == kStop) return;
            const uint32_t id = sample_.fieldIds.at(id_++);
            const auto* field = descriptor.FindFieldByNumber(static_cast<int>(id));
            if (!field || static_cast<uint32_t>(field->cpp_type()) != kind)
                throw EvaluationInvariant("Unknown snapshot field or type");
            const auto count = field->is_repeated() ? sample_.fieldLengths.at(length_++) : 1u;
            if (kind == google::protobuf::FieldDescriptor::CPPTYPE_MESSAGE) {
                if (count > sample_.fieldTypes.size() - type_)
                    throw EvaluationInvariant("Invalid snapshot child count");
                auto child = structuredExtendPathHash(path, id);
                for (uint32_t i = 0; i < count; ++i) message(*field->message_type(), child, depth + 1);
                continue;
            }
            auto& lane = lanes_.at(structuredFieldTag(path, id));
            if (kind != static_cast<uint32_t>(lane.field.kind))
                throw EvaluationInvariant("Wrong snapshot field tag");
            if (kind == google::protobuf::FieldDescriptor::CPPTYPE_STRING) {
                for (uint32_t i = 0; i < count; ++i) {
                    auto n = sample_.fieldLengths.at(length_++);
                    if (n > lane.remaining || n != lane.field.lengths.at(lane.nextString++))
                        throw EvaluationInvariant("Invalid snapshot string extent");
                    lane.remaining -= n;
                }
            } else {
                if (count > lane.remaining) throw EvaluationInvariant("Invalid snapshot field count");
                lane.remaining -= count;
            }
        }
    }

 public:
    SnapshotShape(const StructuredSampleStorage& sample, const google::protobuf::Descriptor& descriptor)
        : sample_(sample)
    {
        for (const auto& field : sample.valueStreams) {
            // A lane stores either numeric elements, bool bytes, or concatenated string bytes.
            size_t remaining = field.values32.size() + field.values64.size() + field.bytes.size();
            if (field.tag <= 0 || !lanes_.emplace(field.tag, Lane{field, remaining}).second)
                throw EvaluationInvariant("Invalid snapshot field tag");
        }
        message(descriptor, kStructuredRootPathHash, 0);
        if (id_ != sample.fieldIds.size() || type_ != sample.fieldTypes.size() ||
            length_ != sample.fieldLengths.size())
            throw EvaluationInvariant("Trailing snapshot controls");
        for (const auto& entry : lanes_) {
            auto& lane = entry.second;
            if (lane.remaining || lane.nextString != lane.field.lengths.size())
                throw EvaluationInvariant("Unconsumed snapshot values");
        }
    }
};

struct PreparedValidationSample {
    StructuredSampleStorage storage;
    std::vector<Input> inputs;  // exclusively borrows its immovable storage
    size_t wireBytes = 0;
    std::string expectedWire;  // default graph canonical reference, untimed
};
struct ValidationLimits {
    size_t maxWireBytes, maxPackedBytes, maxWorkingBytes;
};

size_t requirePackedBudget(const std::string& frame, size_t inputs, ValidationLimits limits)
{
    auto exact = ZL_getCompressedSize(frame.data(), frame.size());
    if (ZL_isError(exact) || ZL_validResult(exact) != frame.size())
        throw EvaluationInvariant("validation frame extent");
    FrameInfo info(frame);
    // These are final stream limits. Codec intermediate allocations are separate.
    size_t capacity = std::min({limits.maxPackedBytes, limits.maxWorkingBytes, limits.maxWireBytes / 4});
    const auto available = capacity;
    auto count = info.numOutputs();
    if (count != inputs) throw EvaluationInvariant("validation typed arity");
    if (capacity < sizeof(uint32_t) || count > (capacity - sizeof(uint32_t)) / kPackedEntryBytes)
        throw UnsupportedNativeRoute("validation typed output directory");
    capacity -= sizeof(uint32_t) + count * kPackedEntryBytes;
    for (size_t i = 0; i < count; i++) {
        auto n = info.outputContentSize(i);
        if (n > capacity) throw UnsupportedNativeRoute("validation typed payload budget");
        capacity -= n;
        if (info.outputType(i) == Type::String) {
            auto el = ZL_FrameInfo_getNumElts(info.get(), static_cast<int>(i));
            if (ZL_isError(el) || ZL_validResult(el) > capacity / sizeof(uint32_t))
                throw UnsupportedNativeRoute("validation typed string length budget");
            capacity -= ZL_validResult(el) * sizeof(uint32_t);
        } else if (info.outputType(i) != Type::Numeric) {
            throw EvaluationInvariant("validation typed structured output kind");
        }
    }
    return available - capacity;
}

using DecodedValidationFrame = ::openzl::jni::TypedFrame;
std::unique_ptr<DecodedValidationFrame> inflateValidation(std::string frame, size_t inputs,
                                                          ValidationLimits limits)
{
    // Same packed directory budget, decoder and idle lease thresholds as openTypedFrame.
    const size_t packed = requirePackedBudget(frame, inputs, limits);
    auto decoded = std::make_unique<DecodedValidationFrame>(std::move(frame), inputs);
    decoded->reusable = packed <= 256 * 1024 && decoded->input.size() <= 64 * 1024 && inputs <= 64;
    return decoded;
}
void requireTypedIdentity(const PreparedValidationSample& sample, const DecodedValidationFrame& decoded)
{
    auto& out = decoded.outputs;
    if (out.size() != sample.inputs.size()) throw EvaluationInvariant("validation typed arity");
    for (size_t i = 0; i < out.size(); i++) {
        auto& a = sample.inputs[i];
        auto& b = out[i];
        if (a.type() != b.type() || a.contentSize() != b.contentSize() || a.numElts() != b.numElts())
            throw EvaluationInvariant("validation typed output shape");
        if (a.type() != Type::String && a.eltWidth() != b.eltWidth())
            throw EvaluationInvariant("validation typed width");
        if (a.contentSize() && std::memcmp(a.ptr(), b.ptr(), a.contentSize()) != 0)
            throw EvaluationInvariant("validation typed output order or content");
        if (a.type() == Type::String && a.numElts() &&
            std::memcmp(a.stringLens(), b.stringLens(), a.numElts() * sizeof(uint32_t)) != 0)
            throw EvaluationInvariant("validation typed length content/order");
        // Metadata can be omitted by a graph. If present, require the original tag.
        auto in = a.getIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID);
        auto got = b.getIntMetadata(ZL_CLUSTERING_TAG_METADATA_ID);
        if (got.has_value() && (!in.has_value() || got.value() != in.value()))
            throw EvaluationInvariant("validation typed tag identity");
    }
}

#if defined(__linux__)
int64_t validationThreadCpuNanos()
{
    struct timespec t{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) != 0 || t.tv_sec < 0 || t.tv_nsec < 0 ||
        t.tv_nsec >= 1000000000L ||
        uint64_t(t.tv_sec) > uint64_t(std::numeric_limits<int64_t>::max() - t.tv_nsec) / 1000000000ULL)
        throw EvaluationTimerFailure("validation thread CPU clock");
    return int64_t(t.tv_sec) * 1000000000LL + t.tv_nsec;
}
template <class F>
auto measureValidation(F&& f, int64_t& cpu, int64_t& wall)
{
    // The end points deliberately exclude typed-result checks and clearing
    // the caller's output owner. No Java calls or JNI array access occur here.
    auto wallStart = std::chrono::steady_clock::now();
    auto cpuStart = validationThreadCpuNanos();
    auto value = f();
    auto cpuEnd = validationThreadCpuNanos();
    auto wallEnd = std::chrono::steady_clock::now();
    auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(wallEnd - wallStart).count();
    if (cpuEnd <= cpuStart || elapsed <= 0 || cpuEnd - cpuStart > elapsed)
        throw EvaluationTimerFailure("validation clock interval");
    cpu = validation::add(cpu, cpuEnd - cpuStart);
    wall = validation::add(wall, elapsed);
    return value;
}
#endif

class StructuredValidationBackend {
 public:
    StructuredValidationBackend(google::protobuf::Message& prototype, std::vector<std::string> raw,
                                const std::vector<size_t>& sizes,
                                const std::vector<std::optional<std::string>>& graphs,
                                ValidationLimits limits)
        : prototype_(prototype), graphs_(graphs), limits_(limits), frameSizes_(graphs.size())
    {
        if (raw.size() != sizes.size()) throw EvaluationInvariant("validation sample/wire arity");
        size_t bytes = 0, wire = 0, lanes = kMaxLanes;
        samples_.reserve(raw.size());
        for (size_t i = 0; i < raw.size(); i++) {
            if (raw[i].size() > kMaxSnapshotBytes - bytes || sizes[i] > kMaxSnapshotBytes - wire ||
                sizes[i] > limits.maxWireBytes)
                throw EvaluationInvariant("validation retained budget");
            bytes += raw[i].size();
            wire += sizes[i];

            // Reserve whole sample vector first; no subsequent movement of borrowed owners.
            samples_.emplace_back();
            auto& dst = samples_.back();
            try {
                dst.storage = parseStructuredSample(raw[i], &lanes);
            } catch (const std::length_error&) {
                throw EvaluationBudgetExceeded("Snapshot lane budget");
            } catch (const std::runtime_error&) {
                throw EvaluationInvariant("Invalid structured snapshot");
            } catch (const std::invalid_argument&) {
                throw EvaluationInvariant("Invalid structured snapshot header");
            }
            SnapshotShape shape(dst.storage, *prototype_.GetDescriptor());
            dst.inputs = buildStructuredInputs(dst.storage);
            dst.wireBytes = sizes[i];
            std::string().swap(raw[i]);
        }
    }
    StructuredValidationBackend(const StructuredValidationBackend&) = delete;
    StructuredValidationBackend& operator=(const StructuredValidationBackend&) = delete;
    Probe probe(int index)
    {
        bool encodeStage = true;
        try {
            auto cc = makeCompressor(index);
            int64_t bytes = 0, raw = 0;
            std::vector<std::string> frames;
            frames.reserve(samples_.size());
            auto& sizes = frameSizes_.at(size_t(index));
            sizes.clear();
            sizes.reserve(samples_.size());
            for (auto& sample : samples_) {
                auto frame = cc->compress(sample.inputs);
                sizes.push_back(frame.size());
                bool fallback = frame.size() >= sample.wireBytes;
                raw += fallback;
                bytes = validation::add(
                        bytes, int64_t(fallback ? sample.wireBytes + kRawPrefixBytes : frame.size()));
                // No retained raw candidate frame; existing reference's zero-raw
                // guard means a raw challenger cannot be adopted in this scope.
                frames.push_back(fallback ? std::string{} : std::move(frame));
            }
            if (raw) return {Status::RawFallback, bytes, raw};
            encodeStage = false;
            for (size_t i = 0; i < samples_.size(); i++) {
                auto& sample = samples_[i];
                auto decoded = inflateValidation(std::move(frames[i]), sample.inputs.size(), limits_);
                requireTypedIdentity(sample, *decoded);
                std::string wire;
                reconstructStructuredProtoTo(decoded->outputs, prototype_, wire, limits_.maxWireBytes,
                                             limits_.maxWorkingBytes);
                if (index == 0) {
                    // A canonical encoding may differ in size from the producer's original wire.
                    if (wire.size() != sample.wireBytes)
                        throw UnsupportedNativeRoute("validation canonical wire extent differs");
                    sample.expectedWire = std::move(wire);
                } else if (wire != sample.expectedWire) {
                    // Both messages were reconstructed by the same canonical operation.
                    throw EvaluationInvariant("validation message mismatch");
                }
            }
            return {Status::Valid, bytes, 0};
        } catch (const UnsupportedNativeRoute&) {
            return {Status::UnsupportedRoute, -1, -1};
        } catch (const EvaluationInvariant&) {
            return {Status::InvariantFailure, -1, -1};
        } catch (const openzl::Exception& e) {
            // Allocation failures, unknown errors and any decode failure invalidate the whole round.
            if (!encodeStage || !e.code().has_value() || e.code().value() == ZL_ErrorCode_allocation)
                return {Status::BackendFailure, -1, -1};
            return {Status::GraphRejected, -1, -1};
        } catch (const std::exception&) {
            return {Status::BackendFailure, -1, -1};
        }
    }
    Stats run(int index, int passes)
    {
#if defined(__linux__)
        try {
            auto cc = makeCompressor(index);
            auto& sizes = frameSizes_.at(size_t(index));
            // New compressor per pair side, with its own fixed unmeasured warmup.
            for (size_t i = 0; i < samples_.size(); i++) {
                auto frame = cc->compress(samples_[i].inputs);
                if (frame.size() != sizes.at(i))
                    throw EvaluationInvariant("validation warm frame size changed");
                auto decoded = inflateValidation(std::move(frame), samples_[i].inputs.size(), limits_);
                requireTypedIdentity(samples_[i], *decoded);
            }
            Stats result{Status::Valid, 0, 0, 0, 0, 0, 0, 0};
            for (int p = 0; p < passes; p++) {
                int64_t cohortBytes = 0;
                for (size_t i = 0; i < samples_.size(); i++) {
                    const auto& sample = samples_[i];
                    auto frame = measureValidation([&] { return cc->compress(sample.inputs); },
                                                   result.encodeCpu, result.encodeWall);
                    if (frame.size() != sizes.at(i) || frame.size() >= sample.wireBytes)
                        throw EvaluationInvariant("validation measured frame changed");
                    const auto compressedBytes = frame.size();
                    auto decoded = measureValidation(
                            [&] {
                                return inflateValidation(std::move(frame), sample.inputs.size(), limits_);
                            },
                            result.decodeCpu, result.decodeWall);
                    requireTypedIdentity(sample, *decoded);  // outside both clocks
                    result.ops = validation::add(result.ops, 1);
                    cohortBytes = validation::add(cohortBytes, int64_t(compressedBytes));
                }
                if (p == 0)
                    result.bytes = cohortBytes;
                else if (cohortBytes != result.bytes)
                    throw EvaluationInvariant("validation repeated byte instability");
            }
            return result;
        } catch (const EvaluationTimerFailure&) {
            Stats x;
            x.status = Status::TimerFailure;
            return x;
        } catch (const UnsupportedNativeRoute&) {
            Stats x;
            x.status = Status::UnsupportedRoute;
            return x;
        } catch (const EvaluationInvariant&) {
            Stats x;
            x.status = Status::InvariantFailure;
            return x;
        } catch (const std::exception&) {
            Stats x;
            x.status = Status::BackendFailure;
            return x;
        }
#else
        (void)index;
        (void)passes;
        Stats x;
        x.status = Status::UnsupportedPlatform;
        return x;
#endif
    }

 private:
    std::unique_ptr<StructuredProtoCompressor> makeCompressor(int index) const
    {
        const auto& graph = graphs_.at(size_t(index));
        if (graph.has_value()) return std::make_unique<StructuredProtoCompressor>(*graph);
        return std::make_unique<StructuredProtoCompressor>(*prototype_.GetDescriptor());
    }
    google::protobuf::Message& prototype_;
    const std::vector<std::optional<std::string>>& graphs_;
    ValidationLimits limits_;
    std::vector<PreparedValidationSample> samples_;
    std::vector<std::vector<size_t>> frameSizes_;
};
}  // namespace

std::vector<int64_t> evaluateStructuredNativeValidation(
        google::protobuf::Message& prototype,
        std::vector<std::string> snapshots,
        const std::vector<size_t>& wireSizes,
        const std::vector<std::optional<std::string>>& graphs,
        const validation::Plan& plan,
        size_t maxWire,
        size_t maxWorking,
        size_t maxPacked)
{
    if (snapshots.size() > size_t(validation::kMaxSamples) ||
        graphs.size() > size_t(validation::kMaxGraphs)) {
        validation::Batch rejected;
        rejected.samples = plan.samples;
        rejected.status = Status::BudgetExceeded;
        return validation::flatten(rejected);
    }

    validation::Batch rejected;
    rejected.samples = plan.samples;
    rejected.status = validation::planStatus(plan, rejected.passes);
    if (rejected.status != Status::Valid) return validation::flatten(rejected);
#if !defined(__linux__)
    rejected.status = Status::UnsupportedPlatform;
    return validation::flatten(rejected);
#else
    try {
        if (snapshots.size() != size_t(plan.samples) || graphs.size() != size_t(plan.graphs) ||
            graphs.empty() || graphs[0].has_value() || maxPacked < 4 || maxPacked > maxWorking)
            throw EvaluationInvariant("validation graph/default/limits");
        size_t total = 0;
        std::unordered_set<std::string_view> unique;
        for (size_t i = 1; i < graphs.size(); i++) {
            const auto& g = graphs[i];
            if (!g || g->empty() || g->size() > kMaxGraphBytes - total || !unique.insert(*g).second)
                throw EvaluationInvariant("validation graph identity/budget");
            total += g->size();
        }
        StructuredValidationBackend backend(prototype, std::move(snapshots), wireSizes, graphs,
                                            {maxWire, maxPacked, maxWorking});
        return validation::flatten(validation::runBatch(plan, backend));
    } catch (const EvaluationBudgetExceeded&) {
        rejected.status = Status::BudgetExceeded;
    } catch (const EvaluationInvariant&) {
        rejected.status = Status::InvalidInput;
    } catch (const std::out_of_range&) {
        rejected.status = Status::InvalidInput;
    } catch (const std::exception&) {
        rejected.status = Status::BackendFailure;
    }
    return validation::flatten(rejected);
#endif
}

} // namespace openzl::protobuf
