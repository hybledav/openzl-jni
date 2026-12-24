#pragma once

#include "openzl/cpp/DCtx.hpp"
#include "openzl/cpp/Output.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace openzl::jni {

struct TypedFrame {
    std::string input;
    DCtx decoder;
    std::vector<Output> outputs;

    bool reusable = false;

    // Lease at most one idle context per native thread. An active frame
    // owns its context exclusively, including during nested visits.
    static std::optional<DCtx>& idleDecoder()
    {
        static thread_local std::optional<DCtx> idle;
        return idle;
    }

    static DCtx acquireDecoder()
    {
        auto& idle = idleDecoder();
        if (!idle) return DCtx{};
        DCtx result = std::move(*idle);
        idle.reset();
        return result;
    }

    TypedFrame(std::string compressed, size_t count)
            : input(std::move(compressed)), decoder(acquireDecoder()), outputs(count)
    {
        decoder.decompress(outputs, input);
    }

    ~TypedFrame()
    {
        if (!reusable) return;
        outputs.clear();
        auto& idle = idleDecoder();
        if (!idle) idle.emplace(std::move(decoder));
    }
};

} // namespace openzl::jni
