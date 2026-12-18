// Linux stress-test preload. Build with the same C++ ABI and OpenZL headers as
// the JNI library. This deliberately fails real upstream calls, without adding
// production hooks or relying on probabilistic memory exhaustion.
// Example, with the CMake FetchContent source and build directories:
// c++ -std=c++17 -shared -fPIC -I"$src" -I"$src/include" -I"$src/cpp/include" \
//     -I"$build/include" -I"$build/cpp/include" NativeExceptionFaults.cpp -o faults.so
// Run scripts/validate_native.py with --modes faults --fault-library faults.so.
#include "openzl/cpp/Compressor.hpp"
#include "openzl/zl_compress.h"
#include "custom_parsers/sddl/sddl_profile.h"

#include <new>
#include <stdexcept>

std::string openzl::Compressor::serializeToJson() const
{
    throw std::runtime_error("injected JSON serialization failure");
}

extern "C" ZL_Report ZL_CCtx_resetParameters(ZL_CCtx*)
{
    throw std::bad_alloc();
}

extern "C" ZL_RESULT_OF(ZL_GraphID) ZL_SDDL_setupProfile(
        ZL_Compressor*, const void*, size_t)
{
    throw 42; // Exercise the non-std::exception catch-all boundary.
}
