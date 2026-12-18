#pragma once

#include <stdexcept>

namespace openzl::protobuf::jni {

// The decoded stream layout does not match the requested protobuf codec.
// This category is distinct from a malformed frame or reconstruction failure.
class ProtobufLayoutMismatch : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

} // namespace openzl::protobuf::jni
