#include "generated/io_github_hybledav_OpenZLNative.h"
#include "openzl_build_identity.h"

extern "C" JNIEXPORT jstring JNICALL Java_io_github_hybledav_OpenZLNative_buildIdentityNative(
        JNIEnv* env, jclass)
{
    return env->NewStringUTF(OPENZL_JNI_BUILD_ID);
}
