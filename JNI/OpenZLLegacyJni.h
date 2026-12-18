#pragma once

#include <jni.h>

#ifdef __cplusplus
extern "C" {
#endif

// Compatibility exports for Java releases that predate the current native declarations.
JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_decompress(
        JNIEnv*, jobject, jbyteArray);
JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressWithProfileNative(
        JNIEnv*, jclass, jstring, jbyteArray);
JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLCompressor_compressWithSerializedNative(
        JNIEnv*, jclass, jstring, jbyteArray, jbyteArray);
JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtobuf_trainStructuredNative(
        JNIEnv*, jclass, jobjectArray, jint, jint, jint, jboolean, jstring);
JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtoBridge_compressStructuredNative(
        JNIEnv*, jclass, jobject, jbyteArray, jstring);
JNIEXPORT jint JNICALL Java_io_github_hybledav_OpenZLStructuredProtoBridge_compressStructuredIntoNative(
        JNIEnv*, jclass, jobject, jbyteArray, jstring, jobject, jint, jint);
JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtoBridge_decompressStructuredNative(
        JNIEnv*, jclass, jbyteArray, jstring);
JNIEXPORT jobjectArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtoBridge_trainStructuredNative(
        JNIEnv*, jclass, jobjectArray, jint, jint, jint, jboolean, jstring);
JNIEXPORT jbyteArray JNICALL Java_io_github_hybledav_OpenZLStructuredProtoBridge_compressStructuredSampleNative(
        JNIEnv*, jclass, jbyteArray, jbyteArray, jstring);

#ifdef __cplusplus
}
#endif
