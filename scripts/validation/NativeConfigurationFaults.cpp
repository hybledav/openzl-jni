// Linux-only fault injection at the late stages of trained configuration.
// Build with matching OpenZL headers as for NativeExceptionFaults.cpp plus -ldl.
// NativeConfigurationFaults.java arms a one-shot failure via a marker file.
#include "openzl/zl_compress.h"

#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <link.h>
#include <new>
#include <stdexcept>
#include <unistd.h>

namespace {
using SetArena = decltype(&ZL_CCtx_setDataArena);

SetArena resolveArenaSetter()
{
    // The JNI library is loaded locally by the JVM. Acquire a temporary handle
    // to the already-loaded object rather than relying on RTLD_NEXT visibility.
    void* handle = nullptr;
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* data) -> int {
        if (!info->dlpi_name || !std::strstr(info->dlpi_name, "openzl_jni")) return 0;
        auto& handle = *static_cast<void**>(data);
        handle = dlopen(info->dlpi_name, RTLD_NOW | RTLD_NOLOAD);
        return handle != nullptr;
    }, &handle);
    if (!handle) throw std::runtime_error("JNI library not found by configuration fault probe");
    const auto setter = reinterpret_cast<SetArena>(dlsym(handle, "ZL_CCtx_setDataArena"));
    dlclose(handle);
    if (!setter || setter == &ZL_CCtx_setDataArena) {
        throw std::runtime_error("Native arena setter not found by configuration fault probe");
    }
    return setter;
}
} // namespace

extern "C" ZL_Report ZL_CCtx_setDataArena(ZL_CCtx* ctx, ZL_DataArenaType type)
{
    static const auto setter = resolveArenaSetter();
    const auto report = setter(ctx, type);
    const char* marker = std::getenv("OPENZL_TEST_ARENA_FAILURE_MARKER");
    if (!ZL_isError(report) && type == ZL_DataArenaType_stack && marker && unlink(marker) == 0) {
        // Fail after allocating the staged stack arena. Both contexts now borrow
        // the candidate's graph/dictionary, so cleanup must preserve those owners.
        throw std::bad_alloc();
    }
    return report;
}
