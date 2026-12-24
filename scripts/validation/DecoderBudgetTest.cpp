#include "OpenZLTypedFrame.h"
#include <cstdlib>
#include <thread>

extern "C" int growDecoderStorage(ZL_DCtx* ctx, int mode);

static void exerciseCache()
{
    using Frame = openzl::jni::TypedFrame;
    for (int i = 0; i < 30; ++i) {
        auto small = Frame::acquireDecoder();
        auto* original = small.get();
        Frame::releaseDecoder(std::move(small));
        if (!Frame::idleDecoder()) std::abort();
        auto leased = Frame::acquireDecoder();
        if (leased.get() != original || Frame::idleDecoder()) std::abort();
        if (!growDecoderStorage(leased.get(), i % 3)) std::abort();
        Frame::releaseDecoder(std::move(leased));
        if (Frame::idleDecoder()) std::abort();
    }
}

int main()
{
    std::thread workers[4];
    for (auto& worker : workers) worker = std::thread(exerciseCache);
    for (auto& worker : workers) worker.join();
}
