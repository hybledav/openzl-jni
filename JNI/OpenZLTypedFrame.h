#pragma once

#include "openzl/cpp/DCtx.hpp"
#include "openzl/cpp/Output.hpp"

#include <string>
#include <utility>
#include <vector>

namespace openzl::jni {

struct TypedFrame {
    std::string input;
    DCtx decoder;
    std::vector<Output> outputs;

    void decode(size_t count)
    {
        outputs.resize(count);
        decoder.decompress(outputs, input);
    }

};

} // namespace openzl::jni
