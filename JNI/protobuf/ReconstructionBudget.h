#pragma once

#include <cstddef>
#include <google/protobuf/arena.h>
#include <new>
#include <stdexcept>

namespace openzl::protobuf::jni {

// Protobuf arena allocators take no context. Bounded reconstruction stays on the calling thread.
class ReconstructionBudget {
public:
    static constexpr int maxDepth = 100;

    explicit ReconstructionBudget(size_t limit) : remaining_(limit), previous_(active_) { active_ = this; }
    ~ReconstructionBudget() { active_ = previous_; }
    ReconstructionBudget(const ReconstructionBudget&) = delete;
    ReconstructionBudget& operator=(const ReconstructionBudget&) = delete;

    google::protobuf::ArenaOptions arenaOptions() const
    {
        google::protobuf::ArenaOptions options;
        options.block_alloc = allocate;
        options.block_dealloc = deallocate;
        return options;
    }

    void chargeString(size_t size)
    {
        // String contents can be allocated outside the arena. Allow for both copies and
        // for the string blocks that protobuf can allocate through its own allocator.
        reserve(128);
        reserve(size);
        reserve(size);
    }

private:
    void reserve(size_t bytes)
    {
        if (bytes > remaining_) {
            throw std::length_error("Decoded protobuf exceeds the reconstruction budget");
        }
        remaining_ -= bytes;
    }

    static void* allocate(size_t size)
    {
        active_->reserve(size);
        return ::operator new(size);
    }

    static void deallocate(void* block, size_t) { ::operator delete(block); }

    inline static thread_local ReconstructionBudget* active_ = nullptr;
    size_t remaining_;
    ReconstructionBudget* previous_;
};

} // namespace openzl::protobuf::jni
