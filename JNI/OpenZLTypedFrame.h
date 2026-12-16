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

    TypedFrame(std::string compressed, size_t count)
            : input(std::move(compressed)), outputs(count)
    {
        decoder.decompress(outputs, input);
    }
};

} // namespace openzl::jni
